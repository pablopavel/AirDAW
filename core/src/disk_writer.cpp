#include "airdaw/disk_writer.h"
#include <algorithm>
#include <chrono>
#include <cstdio>

namespace airdaw {

DiskWriter::DiskWriter(int numTracks, int sampleRate) : sr_(sampleRate) {
  for (int i = 0; i < numTracks; ++i) recs_.push_back(std::make_unique<Rec>());
  names_.assign(numTracks, "track");
  th_ = std::thread([this] { loop(); });
}
DiskWriter::~DiskWriter() { run_ = false; th_.join(); for (int t = 0; t < (int)recs_.size(); ++t) if (recs_[t]->wav.isOpen()) recs_[t]->wav.close(); }

void DiskWriter::setFolder(const std::string& dir, const std::vector<std::string>& names) {
  std::lock_guard<std::mutex> l(mu_);
  dir_ = dir; for (size_t i = 0; i < names.size() && i < names_.size(); ++i) names_[i] = names[i];
}

void DiskWriter::prepare(int t) {
  if (t < 0 || t >= (int)recs_.size() || ready(t)) return;
  std::lock_guard<std::mutex> l(prepMu_);
  Rec& rc = *recs_[t];
  if (!rc.ringOwn) { rc.ringOwn = std::make_unique<FloatRing>(1u << 21); rc.ring.store(rc.ringOwn.get(), std::memory_order_release); }
}

void DiskWriter::beginTake(int t, int64_t startPos, int ch) {
  if (auto* ring = recs_[t]->ring.load(std::memory_order_acquire)) recs_[t]->markers.push({ring->written(), startPos, ch});
}
void DiskWriter::endTake(int t) {
  if (auto* ring = recs_[t]->ring.load(std::memory_order_acquire)) recs_[t]->markers.push({ring->written(), -1, 0});
}

void DiskWriter::push(int t, const float* l, const float* r, int n, int ch) {
  Rec& rc = *recs_[t];
  FloatRing* ring = rc.ring.load(std::memory_order_acquire);
  const size_t need = (size_t)n * ch;
  if (!ring || ring->freeSpace() < need) { dropped_ += n; rc.droppedTake += n; return; }
  if (ch == 1) { ring->write(l, n); return; }
  float tmp[512];
  for (int i = 0; i < n; i += 256) {
    int m = std::min(256, n - i);
    for (int k = 0; k < m; ++k) { tmp[2 * k] = l[i + k]; tmp[2 * k + 1] = r[i + k]; }
    ring->write(tmp, (size_t)m * 2);
  }
}

// Track name -> file name: spaces become '_', characters Windows forbids in file names become '_'.
// Only the name is changed; the folder (which may contain spaces, e.g. "My Song 1") is used as is.
static std::string fileSafe(std::string name) {
  for (char& c : name)
    if (c == ' ' || c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|' ||
        (unsigned char)c < 32)
      c = '_';
  while (!name.empty() && (name.back() == '.' || name.back() == '_')) name.pop_back();
  return name.empty() ? std::string("track") : name;
}

std::string DiskWriter::nextPath(int t) {
  std::string base;
  { std::lock_guard<std::mutex> l(mu_); base = dir_ + "/" + fileSafe(names_[t]); }
  Rec& rc = *recs_[t];
  for (;;) {
    char suffix[32]; std::snprintf(suffix, sizeof suffix, "_take%03d.wav", ++rc.takeNo);
    std::string p = base + suffix;
    if (std::FILE* f = openFile(p, "rb")) { std::fclose(f); continue; }  // never overwrite
    return p;
  }
}

std::vector<std::string> DiskWriter::pollErrors() {
  std::lock_guard<std::mutex> l(mu_);
  auto out = std::move(errors_); errors_.clear(); return out;
}

void DiskWriter::sweep(int t, std::vector<float>& tmp) {
  Rec& rc = *recs_[t];
  if (rc.want.exchange(false, std::memory_order_relaxed)) prepare(t);
  FloatRing* ring = rc.ring.load(std::memory_order_acquire);
  if (!ring) return;  // never armed: no buffer, nothing to write
  for (;;) {
    if (!rc.hasPending && rc.markers.pop(rc.pending)) rc.hasPending = true;
    uint64_t popped = ring->written() - ring->readable();
    uint64_t limit = rc.hasPending ? rc.pending.atCount : ring->written();
    size_t avail = (size_t)std::min<uint64_t>(limit - popped, ring->readable());
    size_t frameSize = (size_t)std::max(1, rc.channels);
    if (avail >= frameSize) {
      size_t take = std::min(avail, tmp.size()); take -= take % frameSize;
      ring->read(tmp.data(), take);
      if (rc.wav.isOpen()) rc.wav.write(tmp.data(), take / frameSize);
      continue;
    }
    if (rc.hasPending && popped >= rc.pending.atCount) {
      if (rc.wav.isOpen()) {
        FinishedTake ft{t, rc.path, rc.start, (int64_t)rc.wav.framesWritten(), rc.droppedTake.exchange(0)};
        rc.wav.close();
        std::lock_guard<std::mutex> l(mu_); finished_.push_back(ft);
      }
      if (rc.pending.start >= 0) {
        rc.channels = rc.pending.channels; rc.start = rc.pending.start;
        rc.path = nextPath(t); rc.droppedTake = 0;
        if (!rc.wav.open(rc.path, rc.channels, sr_)) {  // reported to the UI: this take is lost
          std::lock_guard<std::mutex> l(mu_); errors_.push_back("cannot create " + rc.path);
        }
      }
      rc.hasPending = false;
      continue;
    }
    break;
  }
}

void DiskWriter::loop() {
  std::vector<float> tmp(1 << 16);
  while (run_) {
    for (int t = 0; t < (int)recs_.size(); ++t) sweep(t, tmp);
    std::this_thread::sleep_for(std::chrono::milliseconds(4));
  }
  for (int t = 0; t < (int)recs_.size(); ++t) sweep(t, tmp);
}

std::vector<FinishedTake> DiskWriter::pollFinished() {
  std::lock_guard<std::mutex> l(mu_);
  auto out = std::move(finished_); finished_.clear(); return out;
}

void DiskWriter::flushAndWait() {
  for (int i = 0; i < 500; ++i) {  // up to ~2 s
    bool idle = true;
    for (auto& r : recs_) { auto* ring = r->ring.load(); idle &= ((!ring || ring->readable() == 0) && r->markers.empty()); }
    if (idle) { std::this_thread::sleep_for(std::chrono::milliseconds(15)); return; }
    std::this_thread::sleep_for(std::chrono::milliseconds(4));
  }
}
}  // namespace airdaw

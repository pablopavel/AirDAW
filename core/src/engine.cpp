#include "airdaw/engine.h"
#include "airdaw/resample.h"
#include "airdaw/wav_io.h"
#include "airdaw/mapped_file.h"
#include <thread>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <new>
#if defined(__SSE__) || defined(_M_X64) || defined(_M_IX86)
#include <xmmintrin.h>
#define AIRDAW_X86 1
#endif

namespace airdaw {

static inline float dbToLin(float db) { return db <= -100.f ? 0.f : std::pow(10.f, db * 0.05f); }

Engine::Engine(double sampleRate, int maxBlock) : sr_(sampleRate), maxBlock_(std::clamp(maxBlock, 16, kMaxBlock)) {
  // Work buffers hold one block: process() never runs more than maxBlock_ samples at a time.
  const size_t mb = (size_t)maxBlock_;
  for (auto& b : busBuf_) for (auto& c : b) c.assign(mb, 0.f);
  for (auto& c : masterBuf_) c.assign(mb, 0.f);
  for (auto& c : refBuf_) c.assign(mb, 0.f);
  for (auto& c : work_) c.assign(mb, 0.f);
  for (auto& t : trackBuf_) for (auto& c : t) c.assign(mb, 0.f);
  for (auto& b : chainBuf_) for (auto& c : b) c.assign(mb, 0.f);
  for (int m = 0; m < kMidiTracks; ++m) {
    midi_[(size_t)m] = std::make_unique<MidiTrackState>();
    auto& t = *midi_[(size_t)m];
    for (auto& c : t.buf) c.assign(mb, 0.f);
    t.ch.name = "MIDI " + std::to_string(m + 1); t.ch.stereo = true;
    t.seqUi = std::make_unique<DrumSequence>();
  }
  for (auto& d : delays_) { d.l.assign(kMaxDelay, 0.f); d.r.assign(kMaxDelay, 0.f); }
  for (int i = 0; i < kMaxTracks; ++i) tracks_[i].name = "TRACK " + std::to_string(i + 1);
  for (int i = 0; i < kNumBuses; ++i) { buses_[i].name = "BUS " + std::to_string(i + 1); buses_[i].stereo = true; }
  master_.name = "MASTER"; master_.stereo = true;
  dry_.name = "DRY"; dry_.stereo = true; dry_.gainDb = -200.f; dry_.smoothGain = 0.f;  // starts turned down
  dryDelay_.l.assign(kMaxDelay, 0.f); dryDelay_.r.assign(kMaxDelay, 0.f);
  for (auto& c : dryBuf_) c.assign(mb, 0.f);
  writer_ = std::make_unique<DiskWriter>(kMaxTracks, (int)sampleRate);
}

Engine::~Engine() {
  readRun_ = false;
  if (readTh_.joinable()) readTh_.join();
}

// Memory used by takes held in memory, across every engine (the live one, an export's copy, one being rebuilt).
static std::atomic<int64_t> g_takeRam{0};
static std::atomic<int64_t> g_takeBudget{INT64_MAX};
void Engine::setTakeMemoryBudget(int64_t bytes) { g_takeBudget = std::max<int64_t>(0, bytes); }
int64_t Engine::takeMemoryInUse() { return g_takeRam.load(); }
Take::~Take() { if (ramBytes) g_takeRam -= ramBytes; }

void Engine::readAheadLoop() {
  std::vector<std::pair<std::shared_ptr<MappedFile>, MappedRef>> live;
  while (readRun_.load()) {
    live.clear();
    {
      std::lock_guard<std::mutex> lk(readMu_);
      readList_.erase(std::remove_if(readList_.begin(), readList_.end(), [](const MappedRef& r) { return r.file.expired(); }), readList_.end());
      for (auto& r : readList_) if (auto f = r.file.lock()) live.emplace_back(std::move(f), r);
    }
    const int64_t pos = transport_.pos.load(std::memory_order_relaxed);
    const int64_t ahead = (int64_t)(sr_ * 4.0), behind = (int64_t)(sr_ * 0.25);
    const bool loop = transport_.loopOn.load() && transport_.loopOut.load() > transport_.loopIn.load();
    const int64_t loopIn = transport_.loopIn.load();
    for (auto& [f, r] : live) {
      auto span = [&](int64_t a, int64_t z) {
        a = std::max<int64_t>(0, a - r.start); z = std::min<int64_t>((int64_t)r.frames, z - r.start);
        if (z > a) f->touch(r.offset + (size_t)a * r.frameBytes, (size_t)(z - a) * r.frameBytes);
      };
      span(pos - behind, pos + ahead);
      if (loop) span(loopIn, loopIn + ahead);
    }
    live.clear();  // a take removed meanwhile is unmapped here, not on the audio thread
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
  }
}

// ---------------------------------------------------------------- automation
void Engine::setAutomation(Automation a) {
  auto fresh = std::make_unique<Automation>(std::move(a));
  auto_.store(fresh.get());
  autoRetired_.push_back(std::move(autoUi_));
  autoUi_ = std::move(fresh);
  const Automation* busy = autoHazard_.load();
  autoRetired_.erase(std::remove_if(autoRetired_.begin(), autoRetired_.end(), [busy](const auto& p) { return p.get() != busy; }),
                     autoRetired_.end());
}

void Engine::dropInsertLanes(const InsertProcessor* fx) {
  if (!fx) return;
  bool any = false; for (auto& l : autoUi_->lanes) any |= l.what == AutoParam::Insert && l.fx == fx;
  if (!any) return;
  Automation a = *autoUi_;
  a.lanes.erase(std::remove_if(a.lanes.begin(), a.lanes.end(), [fx](const AutoLane& l) { return l.what == AutoParam::Insert && l.fx == fx; }),
                a.lanes.end());
  setAutomation(std::move(a));
}

bool Engine::applyAutomation(int64_t pos) {
  const Automation* a;
  do { a = auto_.load(); autoHazard_.store(a); } while (a != auto_.load());
  if (!a || a->lanes.empty()) return false;
  for (auto& l : a->lanes) {
    if (!l.on || l.writing || l.points.empty()) continue;
    Channel* ch = resolve(l.channelId); if (!ch) continue;
    const float v = l.valueAt(pos);
    switch (l.what) {
      case AutoParam::Gain: ch->gainDb.store(v, std::memory_order_relaxed); break;
      case AutoParam::Trim: ch->trimDb.store(v, std::memory_order_relaxed); break;
      case AutoParam::Pan: ch->pan.store(std::clamp(v, -1.f, 1.f), std::memory_order_relaxed); break;
      case AutoParam::ChainMix: ch->chainMix.store(std::clamp(v, 0.f, 1.f), std::memory_order_relaxed); break;
      case AutoParam::Insert:
        for (auto* f : ch->insert)
          if (f && f == l.fx) { if (std::abs(f->getParam(l.param) - v) > 1e-6f) f->setParam(l.param, std::clamp(v, 0.f, 1.f)); break; }
        break;
    }
  }
  return true;
}

void Engine::startRecording(const std::string& folder) {
  std::vector<std::string> names;
  for (auto& t : tracks_) names.push_back(t.name);
  for (int i = 0; i < kMaxTracks; ++i) if (tracks_[i].armed.load()) writer_->prepare(i);
  writer_->setFolder(folder, names);
  const int bars = std::clamp(metro_.countInBars.load(), 0, 4);
  int64_t ci = 0;
  if (bars > 0 && !transport_.playing.load())  // no count-in when punching in on a running transport
    ci = (int64_t)std::llround(bars * std::clamp(metro_.beatsPerBar.load(), 1, 16) * beatSamples());
  transport_.countInTotal = ci;
  transport_.countInLeft = ci;  // set before record(): the audio thread checks it once playing is true
  transport_.record();
}

double Engine::beatSamples() const { return sr_ * 60.0 / std::clamp((double)metro_.bpm.load(), 20.0, 400.0); }

// ---------------- tempo map ----------------
int tempoSections(const TempoMap* m, double bpm0, int bpb0, double sr, TempoSection* out) {
  out[0] = {0.0, sr * 60.0 / std::clamp(bpm0, 20.0, 400.0), std::clamp(bpb0, 1, 16), 0};
  int n = 1;
  if (m)
    for (auto& c : m->changes) {
      if (n > kMaxTempoChanges) break;
      const auto& p = out[n - 1];
      const int bar = c.bar - 1;  // 0-based
      if (bar <= p.bar) continue;
      out[n++] = {p.start + (double)(bar - p.bar) * p.bpb * p.beat, sr * 60.0 / std::clamp((double)c.bpm, 20.0, 400.0),
                  std::clamp(c.beatsPerBar, 1, 16), bar};
    }
  return n;
}
double barAtSample(const TempoSection* s, int n, double sample) {
  int k = 0; while (k + 1 < n && sample >= s[k + 1].start) ++k;
  return s[k].bar + (sample - s[k].start) / (s[k].beat * s[k].bpb);
}
// Beats are counted section by section (a 3/4 bar has 3 of them).
double beatAtBar(const TempoSection* s, int n, double bar) {
  double beats = 0.0;
  for (int k = 0; k < n; ++k) {
    const double end = k + 1 < n ? (double)s[k + 1].bar : 1e18;
    if (bar <= end) return beats + (bar - s[k].bar) * s[k].bpb;
    beats += (end - s[k].bar) * s[k].bpb;
  }
  return beats;
}
double beatAtSample(const TempoSection* s, int n, double sample) {
  int k = 0; while (k + 1 < n && sample >= s[k + 1].start) ++k;
  return beatAtBar(s, n, s[k].bar) + (sample - s[k].start) / s[k].beat;
}
double sampleAtBeat(const TempoSection* s, int n, double beat) {
  double beats = 0.0; int k = 0;
  for (; k + 1 < n; ++k) {
    const double next = beats + (double)(s[k + 1].bar - s[k].bar) * s[k].bpb;
    if (beat < next) break;
    beats = next;
  }
  return s[k].start + (beat - beats) * s[k].beat;
}
double sampleAtBar(const TempoSection* s, int n, double bar) {
  int k = 0; while (k + 1 < n && bar >= s[k + 1].bar) ++k;
  return s[k].start + (bar - s[k].bar) * s[k].bpb * s[k].beat;
}

void Engine::setTempoMap(std::vector<TempoChange> changes) {
  std::sort(changes.begin(), changes.end(), [](const TempoChange& a, const TempoChange& b) { return a.bar < b.bar; });
  std::vector<TempoChange> clean;
  for (auto c : changes) {
    if (c.bar < 2 || (!clean.empty() && clean.back().bar == c.bar)) continue;
    c.bpm = std::clamp(c.bpm, 20.f, 400.f); c.beatsPerBar = std::clamp(c.beatsPerBar, 1, 16);
    clean.push_back(c);
    if ((int)clean.size() == kMaxTempoChanges) break;
  }
  if (clean.empty()) tempo_.store(nullptr);
  else {
    auto m = std::make_unique<TempoMap>(); m->changes = std::move(clean);
    tempo_.store(m.get());
    tempoMaps_.push_back(std::move(m));
  }
  republishDrums();  // patterns are placed by bar
}

// ---------------- click ----------------
const char* clickSoundName(int s) {
  static const char* names[kNumClickSounds] = {"Beep", "Woodblock", "Clave", "Cowbell", "Stick", "Hi-hat", "Soft"};
  return s >= 0 && s < kNumClickSounds ? names[s] : names[0];
}

// One sample of a click, `t` seconds after its start (0..0.12 s). Pure functions of t (and the beat for the noise),
// so the click stays stateless. Beat 1 of a bar is accented (higher, a little brighter).
static float clickSample(int sound, bool accent, double t, uint64_t beat) {
  constexpr double kTau = 6.283185307179586;
  auto noise = [&](double tt) {  // repeatable white noise from the time and the beat
    uint64_t x = (uint64_t)(tt * 192000.0) * 0x9E3779B97F4A7C15ull ^ (beat + 1) * 0xBF58476D1CE4E5B9ull;
    x ^= x >> 31; x *= 0x94D049BB133111EBull; x ^= x >> 29;
    return (double)(x >> 11) * (1.0 / 4503599627370496.0) - 1.0;
  };
  switch (sound) {
    case kClickWoodblock: { const double f = accent ? 1850.0 : 1300.0;
      return (float)(std::exp(-t / 0.011) * (std::sin(kTau * f * t) + 0.45 * std::exp(-t / 0.004) * std::sin(kTau * 2.63 * f * t)) * 0.9); }
    case kClickClave: { const double f = accent ? 2700.0 : 2250.0;
      return (float)(std::exp(-t / 0.018) * std::sin(kTau * f * t) * 0.85); }
    case kClickCowbell: { const double k = accent ? 1.26 : 1.0;
      const double a = std::tanh(3.0 * std::sin(kTau * 587.0 * k * t)) + 0.8 * std::tanh(3.0 * std::sin(kTau * 845.0 * k * t));
      return (float)(std::exp(-t / (accent ? 0.06 : 0.045)) * a * 0.42); }
    case kClickStick: { const double f = accent ? 2100.0 : 1700.0;
      return (float)(std::exp(-t / 0.0025) * noise(t) * 0.9 + std::exp(-t / 0.008) * std::sin(kTau * f * t) * 0.5); }
    case kClickHat: {
      const double hp = noise(t) - noise(t - 1.0 / 192000.0);  // bright: a first difference of the noise
      return (float)(std::exp(-t / (accent ? 0.04 : 0.022)) * hp * 0.5); }
    case kClickSoft: { const double f = accent ? 880.0 : 660.0;
      return (float)(std::min(1.0, t / 0.002) * std::exp(-t / 0.022) * std::sin(kTau * f * t) * 0.9); }
    default: { const double f = accent ? 1500.0 : 1000.0;  // Beep: the original click
      return (float)(std::exp(-t / 0.006) * std::sin(kTau * f * t)); }
  }
}

// Adds clicks for samples [pos, pos+n) of the beat grid that starts at sample 0, following the tempo map. Stateless,
// so seeks, loop wraps and block sizes cannot shift it.
void Engine::addClick(float* l, float* r, int n, int64_t pos) {
  const float amp = dbToLin(std::min(metro_.levelDb.load(), 6.f));
  if (amp <= 0.f) return;
  TempoSection sec[kMaxTempoChanges + 1];
  const int ns = tempoSections(tempo_.load(), metro_.bpm.load(), metro_.beatsPerBar.load(), sr_, sec);
  const int sound = metro_.sound.load(std::memory_order_relaxed);
  const double clickLen = sr_ * (sound == kClickBeep ? 0.03 : 0.12);
  int k = 0;
  for (int i = 0; i < n; ++i) {
    const double p = (double)(pos + i);
    while (k + 1 < ns && p >= sec[k + 1].start) ++k;
    while (k > 0 && p < sec[k].start) --k;
    const auto& s = sec[k];
    const double b = std::floor((p - s.start) / s.beat), off = p - s.start - b * s.beat;
    // (beats are at least 0.15 s apart and a click lasts at most 0.12 s, so one click never runs into the next)
    if (off >= clickLen) continue;
    const int64_t beatNo = (int64_t)b;
    const float v = amp * clickSample(sound, beatNo % s.bpb == 0, off / sr_, (uint64_t)(beatNo + 1000 * k));
    l[i] += v; r[i] += v;
  }
}

int Engine::addTake(int track, const std::string& path, int64_t start) {
  takeError_.clear();
  if (track < 0 || track >= kMaxTracks) return -1;
  try {
    auto t = std::make_unique<Take>();
    t->start = start; t->path = path;
    std::error_code ec;
    const auto fileBytes = (int64_t)std::filesystem::file_size(std::filesystem::u8path(path), ec);
    // In memory while it fits the budget (16-bit files take twice their size as floats); past it, from the file.
    bool inRam = ec || g_takeRam.load() + 2 * fileBytes <= g_takeBudget.load();
    auto mapIt = [&] {
      MappedWav mw;
      if (!mapWav(path, mw)) return false;
      t->file = mw.file; t->fileOffset = mw.dataOffset;
      t->l = {mw.samples, mw.frames, (size_t)mw.channels};
      if (mw.channels == 2) t->r = {mw.samples + 1, mw.frames, 2};
      return true;
    };
    if (!inRam && !mapIt()) inRam = true;  // not a float file: it can only be played from memory
    if (inRam) {
      try {
        WavData w;
        if (!readWav(path, w)) return -1;
        t->ownL = std::move(w.left); t->ownR = std::move(w.right);
        t->l = {t->ownL.data(), t->ownL.size(), 1};
        if (!t->ownR.empty()) t->r = {t->ownR.data(), t->ownR.size(), 1};
        t->ramBytes = (int64_t)(t->ownL.size() + t->ownR.size()) * (int64_t)sizeof(float);
        g_takeRam += t->ramBytes;
      } catch (const std::bad_alloc&) {
        t->ownL = {}; t->ownR = {};
        if (!mapIt()) { takeError_ = "not enough memory"; return -1; }
      }
    }
    if (t->mapped()) {
      { std::lock_guard<std::mutex> lk(readMu_); readList_.push_back({t->file, start, t->fileOffset, t->l.size(), 4 * t->l.stride}); }
      if (!readRun_.exchange(true)) readTh_ = std::thread([this] { readAheadLoop(); });
    }
    takes_[track].push_back(std::move(t));
  } catch (const std::bad_alloc&) {
    takeError_ = "not enough memory"; return -1;
  }
  return numTakes(track) - 1;
}

void Engine::setActiveTake(int track, int i) {
  if (track < 0 || track >= kMaxTracks) return;
  tracks_[track].take.store(i >= 0 && i < numTakes(track) ? takeAt(track, i) : nullptr);
}

void Engine::removeTake(int track, int i) {
  if (track < 0 || track >= kMaxTracks || i < 0 || i >= numTakes(track)) return;
  auto& list = takes_[track];
  const size_t at = (size_t)(takeBase_[track] + i);
  if (tracks_[track].take.load() == list[at].get()) tracks_[track].take.store(nullptr);
  if (const Comp* cp = tracks_[track].comp.load(); cp && takeInComp(track, list[at].get())) {  // its sections go too
    std::vector<CompSection> keep;
    for (auto& s : cp->sections) if (s.take != list[at].get()) keep.push_back(s);
    publishComp(track, std::move(keep), cp->silenceOutside);
  }
  removedTakes_.push_back(std::move(list[at]));
  list.erase(list.begin() + (std::ptrdiff_t)at);
}

size_t Engine::readMasterTap(float* dst, size_t maxFrames) {
  const size_t frames = std::min(maxFrames, tap_.readable() / 2);
  if (frames) tap_.read(dst, frames * 2);
  return frames;
}
size_t Engine::readHeardTap(float* dst, size_t maxFrames) {
  const size_t frames = std::min(maxFrames, heardTap_.readable() / 2);
  if (frames) heardTap_.read(dst, frames * 2);
  return frames;
}

size_t Engine::readRefTap(float* dst, size_t maxFrames) {
  const size_t frames = std::min(maxFrames, refTap_.readable() / 2);
  if (frames) refTap_.read(dst, frames * 2);
  return frames;
}

// Lock-free copy into a tap ring; drops (and counts) if the reader falls behind.
void Engine::writeTap(FloatRing& ring, const float* l, const float* r, int n) {
  if (!tapOn_.load(std::memory_order_relaxed)) return;
  if (ring.freeSpace() < (size_t)n * 2) { tapDropped_.fetch_add((uint64_t)n, std::memory_order_relaxed); return; }
  float tmp[512];
  for (int i = 0; i < n; i += 256) {
    const int m = std::min(256, n - i);
    for (int k = 0; k < m; ++k) { tmp[2 * k] = l[i + k]; tmp[2 * k + 1] = r[i + k]; }
    ring.write(tmp, (size_t)m * 2);
  }
}

void Engine::setReference(std::unique_ptr<Reference> r) {
  const Reference* raw = r.get();
  if (r) refs_.push_back(std::move(r));
  mon_.refPlaying = false;
  mon_.refSeek = 0;
  ref_.store(raw, std::memory_order_release);
}

// Monitor section (what reaches the speakers only).
void Engine::applyMonitor(float* l, float* r, int n, int64_t) {
  const int solo = mon_.solo.load(std::memory_order_relaxed);
  const bool mono = mon_.mono.load(std::memory_order_relaxed), pol = mon_.polarity.load(std::memory_order_relaxed);
  const float g = mon_.dim.load(std::memory_order_relaxed) ? dbToLin(mon_.dimDb.load(std::memory_order_relaxed)) : 1.f;
  if (solo == Monitor::Stereo && !mono && !pol && g == 1.f) return;
  for (int i = 0; i < n; ++i) {
    float a = l[i], b = pol ? -r[i] : r[i];
    switch (solo) {
      case Monitor::Left: b = a; break;
      case Monitor::Right: a = b; break;
      case Monitor::Mid: a = b = 0.5f * (a + b); break;
      case Monitor::Side: a = b = 0.5f * (a - b); break;  // side signal on both speakers, in phase (as monitor controllers do)
      default: break;
    }
    if (mono) a = b = 0.5f * (a + b);
    l[i] = a * g; r[i] = b * g;
  }
}

void Engine::clearTakeList(int track) {
  if (track < 0 || track >= kMaxTracks) return;
  tracks_[track].take.store(nullptr);
  tracks_[track].comp.store(nullptr);
  takeBase_[track] = (int)takes_[track].size();
}

// ---------------------------------------------------------------- comping
void Engine::publishComp(int track, std::vector<CompSection> s, bool silence) {
  if (track < 0 || track >= kMaxTracks) return;
  s.erase(std::remove_if(s.begin(), s.end(), [](const CompSection& x) { return !x.take || x.to <= x.from; }), s.end());
  std::sort(s.begin(), s.end(), [](const CompSection& a, const CompSection& b) { return a.from < b.from; });
  if (s.empty() && !silence) { tracks_[track].comp.store(nullptr, std::memory_order_release); return; }
  auto c = std::make_unique<Comp>();
  c->sections = std::move(s); c->silenceOutside = silence;
  tracks_[track].comp.store(c.get(), std::memory_order_release);
  comps_.push_back(std::move(c));
}

void Engine::setCompSection(int track, int64_t from, int64_t to, const Take* take) {
  if (track < 0 || track >= kMaxTracks || to <= from) return;
  const Comp* cur = tracks_[track].comp.load();
  std::vector<CompSection> out;
  if (cur)
    for (auto s : cur->sections) {  // keep what lies outside [from, to), trimming sections that straddle it
      if (s.to <= from || s.from >= to) { out.push_back(s); continue; }
      if (s.from < from) out.push_back({s.take, s.from, from});
      if (s.to > to) out.push_back({s.take, to, s.to});
    }
  if (take) out.push_back({take, from, to});
  publishComp(track, std::move(out), cur && cur->silenceOutside);
}

void Engine::setCompSilenceOutside(int track, bool silence) {
  if (track < 0 || track >= kMaxTracks) return;
  const Comp* cur = tracks_[track].comp.load();
  publishComp(track, cur ? cur->sections : std::vector<CompSection>{}, silence);
}

void Engine::clearComp(int track) { if (track >= 0 && track < kMaxTracks) tracks_[track].comp.store(nullptr); }

bool Engine::takeInComp(int track, const Take* t) const {
  const Comp* cp = tracks_[track].comp.load();
  if (!cp) return false;
  for (auto& s : cp->sections) if (s.take == t) return true;
  return false;
}

static inline void takeFrame(const Take* tk, int64_t p, float& l, float& r) {
  if (tk) {
    const int64_t i = p - tk->start;
    if (i >= 0 && i < (int64_t)tk->l.size()) { l = tk->l[(size_t)i]; r = tk->r.empty() ? l : tk->r[(size_t)i]; return; }
  }
  l = r = 0.f;
}

// The take playing at p (no crossfade): the section containing p, else the active take (or silence).
static const Take* compSource(const Comp& cp, const Take* base, int64_t p) {
  const auto& s = cp.sections;
  auto it = std::upper_bound(s.begin(), s.end(), p, [](int64_t v, const CompSection& x) { return v < x.from; });
  if (it != s.begin() && p < (it - 1)->to) return (it - 1)->take;
  return cp.silenceOutside ? nullptr : base;
}

bool Engine::trackFrameAt(int track, int64_t p, float& l, float& r) const {
  const Take* base = tracks_[track].take.load();
  const Comp* cp = tracks_[track].comp.load();
  takeFrame(cp ? compSource(*cp, base, p) : base, p, l, r);
  return l != 0.f || r != 0.f;
}

int64_t Engine::trackEnd(int track) const {
  const Take* base = tracks_[track].take.load();
  const Comp* cp = tracks_[track].comp.load();
  int64_t end = 0;
  if (base && !(cp && cp->silenceOutside)) end = base->start + (int64_t)base->l.size();
  if (cp) for (auto& s : cp->sections) end = std::max(end, std::min(s.to, s.take->start + (int64_t)s.take->l.size()));
  return end;
}

// Does the take have audio over [a, z)? Silence (no take) fades fine anywhere.
static bool covers(const Take* tk, int64_t a, int64_t z) { return !tk || (a >= tk->start && z <= tk->start + (int64_t)tk->l.size()); }

// Audio thread. Each boundary b between two sources gets an equal-power crossfade, placed where both takes have
// audio: centred on b if they can, else just after b (the new take starts at b, e.g. a loop pass), else just before
// b (the old take ends at b). If neither fits, a hard cut (never a fade into missing audio, which would click).
void Engine::renderComp(const Comp& cp, const Take* base, int64_t pos, int n, float* wl, float* wr) const {
  const auto& s = cp.sections;
  const int64_t fade = (int64_t)std::llround(std::clamp(compCrossfadeMs.load(std::memory_order_relaxed), 0.f, 50.f) * 0.001 * sr_);
  for (int i = 0; i < n; ++i) {
    const int64_t p = pos + i;
    float l, r;
    const Take *a = nullptr, *c = nullptr;
    int64_t ws = 0, we = 0;
    bool fading = false;
    if (fade > 1) {  // section edges close enough for p to be inside their fade window
      auto it = std::upper_bound(s.begin(), s.end(), p, [](int64_t v, const CompSection& x) { return v < x.from; });
      int64_t edges[3]; int ne = 0;
      if (it != s.end()) edges[ne++] = it->from;
      if (it != s.begin()) { edges[ne++] = (it - 1)->from; edges[ne++] = (it - 1)->to; }
      for (int k = 0; k < ne && !fading; ++k) {
        const int64_t b = edges[k];
        if (std::llabs(p - b) > fade) continue;
        const Take *s1 = compSource(cp, base, b - 1), *s2 = compSource(cp, base, b);
        if (s1 == s2) continue;
        const int64_t h = fade / 2;
        const int64_t starts[3] = {b - h, b, b - fade};
        for (int64_t st : starts)
          if (covers(s1, st, st + fade) && covers(s2, st, st + fade)) {
            if (p >= st && p < st + fade) { a = s1; c = s2; ws = st; we = st + fade; fading = true; }
            break;  // the first window that fits is this edge's window
          }
      }
    }
    if (fading) {
      float l1, r1, l2, r2;
      takeFrame(a, p, l1, r1); takeFrame(c, p, l2, r2);
      const float t = ((float)(p - ws) + 0.5f) / (float)(we - ws);
      const float gIn = std::sin(t * 1.5707963f), gOut = std::cos(t * 1.5707963f);
      l = l1 * gOut + l2 * gIn; r = r1 * gOut + r2 * gIn;
    } else takeFrame(compSource(cp, base, p), p, l, r);
    wl[i] = l; wr[i] = r;
  }
}

Channel* Engine::resolve(int id) {
  if (id >= 0 && id < kMaxTracks) return &tracks_[id];
  if (id >= 100 && id < 100 + kNumBuses) return &buses_[id - 100];
  if (id == 200) return &master_;
  if (isMidiId(id)) return &midi_[(size_t)(id - kMidiBase)]->ch;
  return nullptr;
}

static int ownedIndex(int id) {
  if (id >= 0 && id < kMaxTracks) return id;
  if (id >= 100 && id < 104) return kMaxTracks + (id - 100);
  if (isMidiId(id)) return kMaxTracks + kNumBuses + 1 + (id - kMidiBase);
  return kMaxTracks + kNumBuses;  // master
}

bool Engine::setInsertProcessor(int channelId, int slot, std::unique_ptr<InsertProcessor> fresh) {
  if (!resolve(channelId) || slot < 0 || slot >= kMaxInserts) return false;
  auto& own = owned_[ownedIndex(channelId)][slot];
  InsertProcessor* raw = fresh.get();
  if (!toAudio_.push({channelId, slot, raw})) return false;  // queue full: nothing changed
  if (own) { dropInsertLanes(own.get()); retiring_.push_back(std::move(own)); }
  own = std::move(fresh);
  return true;
}

bool Engine::setInsert(int channelId, int slot, const std::string& effect) {
  if (!resolve(channelId) || slot < 0 || slot >= kMaxInserts) return false;
  std::unique_ptr<InsertProcessor> fresh;
  if (!effect.empty()) {
    fresh = FxInstance::create(effect, sr_);
    if (!fresh) return false;
  }
  return setInsertProcessor(channelId, slot, std::move(fresh));
}

bool Engine::moveInsert(int channelId, int from, int to) {
  if (!resolve(channelId) || from < 0 || to < 0 || from >= kMaxInserts || to >= kMaxInserts) return false;
  auto& own = owned_[ownedIndex(channelId)];
  if (!own[from]) return false;
  if (from == to) return true;
  std::array<int, kMaxInserts> order{};  // new slot -> old slot
  { std::vector<int> v; for (int s = 0; s < kMaxInserts; ++s) if (s != from) v.push_back(s);
    v.insert(v.begin() + to, from);
    for (int s = 0; s < kMaxInserts; ++s) order[(size_t)s] = v[(size_t)s]; }
  if (!toAudio_.push({channelId, kChainCmd, nullptr, from, to})) return false;  // queue full: nothing changed
  std::array<std::unique_ptr<InsertProcessor>, kMaxInserts> next;
  for (int s = 0; s < kMaxInserts; ++s) next[(size_t)s] = std::move(own[(size_t)order[(size_t)s]]);
  own = std::move(next);
  return true;
}

InsertProcessor* Engine::insertAt(int channelId, int slot) {
  if (!resolve(channelId) || slot < 0 || slot >= kMaxInserts) return nullptr;
  return owned_[ownedIndex(channelId)][slot].get();
}

void Engine::collectGarbage() {
  InsertProcessor* p;
  while (fromAudio_.pop(p)) {
    retiring_.erase(std::remove_if(retiring_.begin(), retiring_.end(),
                                   [p](const auto& u) { return u.get() == p; }),
                    retiring_.end());
  }
}

void Engine::applyCommands() {
  Cmd c;
  while (toAudio_.pop(c)) {
    Channel* ch = resolve(c.channelId);
    if (!ch) continue;
    if (c.slot == kInstCmd) {  // a MIDI track's instrument
      auto& t = *midi_[(size_t)(c.channelId - kMidiBase)];
      InsertProcessor* old = t.inst;
      t.inst = c.fx;
      if (old) fromAudio_.push(old);
      continue;
    }
    if (c.slot == kChainCmd) {  // reorder: move from -> to, shifting the slots between (in place, no allocation)
      auto& a = ch->insert;
      InsertProcessor* moved = a[(size_t)c.from];
      if (c.from < c.to) std::move(a.begin() + c.from + 1, a.begin() + c.to + 1, a.begin() + c.from);
      else std::move_backward(a.begin() + c.to, a.begin() + c.from, a.begin() + c.from + 1);
      a[(size_t)c.to] = moved;
      continue;
    }
    InsertProcessor* old = ch->insert[c.slot];
    ch->insert[c.slot] = c.fx;
    if (old) fromAudio_.push(old);
  }
}

void Engine::runChain(Channel& c, int buf, float* l, float* r, int n, const InsertProcessor* skip) {
  // the active inserts in order (bypassed ones are left out, so they also leave a parallel group)
  InsertProcessor* act[kMaxInserts]; int na = 0;
  for (auto* fx : c.insert) if (fx && fx != skip && !fx->bypassed()) act[na++] = fx;
  const float mix = std::clamp(c.chainMix.load(std::memory_order_relaxed), 0.f, 1.f);
  if (na == 0) { c.smoothMix = mix; return; }
  auto& B = chainBuf_[(size_t)buf];
  float *dl = B[0].data(), *dr = B[1].data(), *il = B[2].data(), *ir = B[3].data(), *sl = B[4].data(), *sr = B[5].data();
  const bool blend = mix < 1.f || c.smoothMix < 1.f;
  if (blend) { std::memcpy(dl, l, n * sizeof(float)); std::memcpy(dr, r, n * sizeof(float)); }
  for (int i = 0; i < na;) {
    int j = i + 1;
    while (j < na && act[j]->parallel()) ++j;  // the group [i, j)
    if (j - i == 1) { act[i]->process(l, r, n); i = j; continue; }
    std::memcpy(il, l, n * sizeof(float)); std::memcpy(ir, r, n * sizeof(float));
    std::memcpy(sl, l, n * sizeof(float)); std::memcpy(sr, r, n * sizeof(float));
    act[i]->process(sl, sr, n);
    for (int m = i + 1; m < j; ++m) {
      std::memcpy(l, il, n * sizeof(float)); std::memcpy(r, ir, n * sizeof(float));
      act[m]->process(l, r, n);
      for (int k = 0; k < n; ++k) { sl[k] += l[k]; sr[k] += r[k]; }
    }
    const float g = 1.f / (float)(j - i);  // equal blend of the branches (unity gain when they pass the signal)
    for (int k = 0; k < n; ++k) { l[k] = sl[k] * g; r[k] = sr[k] * g; }
    i = j;
  }
  if (blend) {  // wet / dry, ramped over the block so moving the knob never clicks
    float m = c.smoothMix; const float step = (mix - m) / (float)n;
    for (int k = 0; k < n; ++k) { m += step; l[k] = dl[k] + (l[k] - dl[k]) * m; r[k] = dr[k] + (r[k] - dr[k]) * m; }
  }
  c.smoothMix = mix;
}

void Engine::updateMeter(Meter& m, const float* l, const float* r, int n) {
  float pl = 0, pr = 0; double sl = 0, sr = 0;
  for (int i = 0; i < n; ++i) {
    float a = std::fabs(l[i]), b = std::fabs(r[i]);
    pl = std::max(pl, a); pr = std::max(pr, b);
    sl += double(l[i]) * l[i]; sr += double(r[i]) * r[i];
  }
  m.peakL.store(pl, std::memory_order_relaxed);
  m.peakR.store(pr, std::memory_order_relaxed);
  m.rmsL.store(float(std::sqrt(sl / n)), std::memory_order_relaxed);
  m.rmsR.store(float(std::sqrt(sr / n)), std::memory_order_relaxed);
}

// Linear gain ramp from the previous block's value to the new target (click-free faders).
static void applyGain(float* l, float* r, int n, float& state, float target) {
  if (state == target) {
    if (target == 1.f) return;
    for (int i = 0; i < n; ++i) { l[i] *= target; r[i] *= target; }
    return;
  }
  float step = (target - state) / n, g = state;
  for (int i = 0; i < n; ++i) { g += step; l[i] *= g; r[i] *= g; }
  state = target;
}

// Everything one track needs for the current segment (read-only while workers run).
struct Engine::SegCtx {
  const float* const* in; int nIn; int done; int n;
  bool playing, recordingOn, punchOn, inRange, anySolo;
  int64_t pos;
};

void Engine::processTrack(int ti, const SegCtx& c) {
  Channel& t = tracks_[ti];
  float* wl = trackBuf_[ti][0].data();
  float* wr = trackBuf_[ti][1].data();
  const int n = c.n;
  trackLive_[ti] = 0;

  const int il = t.inputL.load(std::memory_order_relaxed);
  const bool hasInput = il >= 0 && il < c.nIn;
  const bool stereo = t.stereo.load(std::memory_order_relaxed);
  const bool armed = t.armed.load(std::memory_order_relaxed);
  const Take* tk = t.take.load(std::memory_order_acquire);
  const Comp* cp = t.comp.load(std::memory_order_acquire);
  bool rec = c.playing && c.recordingOn && armed && c.inRange;
  // Armed during recording: the track's recording buffer is made off the audio thread first (startRecording makes
  // them for the tracks armed when recording starts); the take starts once it exists, a few ms later.
  if (rec && !t.recActive && !writer_->ready(ti)) { writer_->request(ti); rec = false; }
  const bool useTake = c.playing && (tk || cp) && !(armed && (!c.recordingOn || c.inRange));

  // The player heard the mix late by the plugin delay, so what comes in now belongs that much earlier.
  if (rec && !t.recActive) { writer_->beginTake(ti, c.pos - delayTotal_.load(std::memory_order_relaxed), stereo ? 2 : 1); t.recActive = true; }
  else if (!rec && t.recActive) { writer_->endTake(ti); t.recActive = false; }

  // Live input is heard only on armed tracks with monitoring on (or while auditioning). Armed tracks always
  // read their input (to record it, and to show its level on the meter even when not monitoring).
  const bool audible = hasInput && ((armed && t.monitor.load(std::memory_order_relaxed)) || t.audition.load(std::memory_order_relaxed));
  const bool readInput = hasInput && (audible || armed);
  bool meterDone = false;

  if (!readInput && !useTake && !rec) {
    t.meter.peakL = t.meter.peakR = t.meter.rmsL = t.meter.rmsR = 0.f;
    bool hasFx = false; for (auto* f : t.insert) hasFx |= (f != nullptr);
    if (!hasFx) return;  // idle track, nothing to ring out
  }
  if (useTake && cp) {
    renderComp(*cp, tk, c.pos, n, wl, wr);
  } else if (useTake) {
    const bool tStereo = !tk->r.empty();
    const int64_t base = c.pos - tk->start, len = (int64_t)tk->l.size();
    for (int i = 0; i < n; ++i) {
      int64_t p = base + i; bool ok = p >= 0 && p < len;
      wl[i] = ok ? tk->l[(size_t)p] : 0.f;
      wr[i] = ok ? (tStereo ? tk->r[(size_t)p] : wl[i]) : 0.f;
    }
  } else {
    int ir = t.inputR.load(std::memory_order_relaxed);
    const bool mix = readInput && !stereo && ir >= 0 && ir < c.nIn && t.inputMix.load(std::memory_order_relaxed);
    if (mix) {  // mono from two inputs: their average
      const float* a = c.in[il] + c.done; const float* b = c.in[ir] + c.done;
      for (int i = 0; i < n; ++i) wl[i] = 0.5f * (a[i] + b[i]);
    } else if (readInput) std::memcpy(wl, c.in[il] + c.done, n * sizeof(float)); else std::fill_n(wl, n, 0.f);
    if (readInput && stereo && ir >= 0 && ir < c.nIn) std::memcpy(wr, c.in[ir] + c.done, n * sizeof(float));
    else std::memcpy(wr, wl, n * sizeof(float));
    if (rec) writer_->push(ti, wl, wr, n, stereo ? 2 : 1);
    if (!audible) {  // armed but not monitoring: meter shows the input level, nothing reaches the mix
      if (readInput) { updateMeter(t.meter, wl, wr, n); meterDone = true; }
      std::fill_n(wl, n, 0.f); std::fill_n(wr, n, 0.f);
    }
  }

  applyGain(wl, wr, n, t.smoothTrim, dbToLin(t.trimDb.load(std::memory_order_relaxed)) * (t.polarity.load(std::memory_order_relaxed) ? -1.f : 1.f));
  runChain(t, ti, wl, wr, n);

  bool muted = t.mute.load(std::memory_order_relaxed) || (c.anySolo && !t.solo.load(std::memory_order_relaxed));
  float target = muted ? 0.f : dbToLin(t.gainDb.load(std::memory_order_relaxed));
  float pan = std::clamp(t.pan.load(std::memory_order_relaxed), -1.f, 1.f);
  float gl, gr;
  if (stereo) { gl = std::min(1.f, 1.f - pan); gr = std::min(1.f, 1.f + pan); }
  else { float a = (pan + 1.f) * 0.7853981634f; gl = std::cos(a); gr = std::sin(a); }  // -3 dB pan law
  float sg = t.smoothGain, step = (target - sg) / n;
  for (int i = 0; i < n; ++i) { sg += step; wl[i] *= sg * gl; wr[i] *= sg * gr; }
  t.smoothGain = target;

  if (!meterDone) updateMeter(t.meter, wl, wr, n);
  trackLive_[ti] = 1;
}

void Engine::processBus(int bi, int n, bool anyBusSolo) {
  Channel& b = buses_[bi];
  float* bl = busBuf_[bi][0].data(); float* br = busBuf_[bi][1].data();
  applyGain(bl, br, n, b.smoothTrim, dbToLin(b.trimDb.load(std::memory_order_relaxed)) * (b.polarity.load(std::memory_order_relaxed) ? -1.f : 1.f));
  runChain(b, kMaxTracks + bi, bl, br, n);
  bool muted = b.mute.load(std::memory_order_relaxed) || (anyBusSolo && !b.solo.load(std::memory_order_relaxed));
  applyGain(bl, br, n, b.smoothGain, muted ? 0.f : dbToLin(b.gainDb.load(std::memory_order_relaxed)));
  updateMeter(b.meter, bl, br, n);
}

// ---------------------------------------------------------------- MIDI tracks
const DrumSample* Engine::drumSample(const std::string& source) {
  for (auto& [k, s] : drumSamples_) if (k == source) return s.get();
  auto s = std::make_unique<DrumSample>();
  if (source.rfind("synth:", 0) == 0) {
    const std::string rest = source.substr(6); const size_t slash = rest.find('/');
    if (slash == std::string::npos || !synthDrum(rest.substr(0, slash), rest.substr(slash + 1), sr_, *s)) return nullptr;
  } else {
    WavData w;
    if (!readWav(source, w) || w.left.empty()) return nullptr;
    if (w.sampleRate > 0 && std::abs(w.sampleRate - sr_) > 0.5) {  // to this rate
      const int ch = w.right.empty() ? 1 : 2;
      std::vector<float> inter(w.left.size() * (size_t)ch), out;
      for (size_t i = 0; i < w.left.size(); ++i) { inter[i * ch] = w.left[i]; if (ch == 2) inter[i * 2 + 1] = w.right[i]; }
      Resampler rs(w.sampleRate, sr_, ch);
      rs.process(inter.data(), w.left.size(), out); rs.finish(out);
      const size_t frames = out.size() / (size_t)ch;
      s->l.resize(frames); if (ch == 2) s->r.resize(frames);
      for (size_t i = 0; i < frames; ++i) { s->l[i] = out[i * ch]; if (ch == 2) s->r[i] = out[i * 2 + 1]; }
    } else { s->l = std::move(w.left); s->r = std::move(w.right); }
    s->source = source;
  }
  drumSamples_.emplace_back(source, std::move(s));
  return drumSamples_.back().second.get();
}

bool Engine::setPadSound(int m, int pad, const std::string& source, const std::string& name) {
  if (m < 0 || m >= kMidiTracks || pad < 0 || pad >= kDrumPads) return false;
  auto& p = midi_[(size_t)m]->pads[(size_t)pad];
  if (source.empty()) { p.sample.store(nullptr); p.source.clear(); p.name = name; return true; }
  const DrumSample* s = drumSample(source);
  if (!s) return false;
  p.sample.store(s); p.source = source; p.name = name;
  return true;
}

void Engine::setMidiKind(int m, int kind) {
  if (m < 0 || m >= kMidiTracks) return;
  midi_[(size_t)m]->kind.store(kind == kMidiInstrument ? kMidiInstrument : kMidiDrums);
}

bool Engine::midiUsed(int m) const {
  if (m < 0 || m >= kMidiTracks) return false;
  const auto& t = *midi_[(size_t)m];
  if (!t.song.timeline.empty() || !t.song.placements.empty() || t.instOwned) return true;
  for (auto& p : t.song.patterns) if (!p.notes.empty()) return true;
  for (auto& p : t.pads) if (!p.source.empty()) return true;
  return false;
}

void Engine::resetMidiTrack(int m) {
  if (m < 0 || m >= kMidiTracks) return;
  auto& t = *midi_[(size_t)m];
  t.kind.store(kMidiDrums);
  for (int i = 0; i < kDrumPads; ++i) {
    setPadSound(m, i, "", "");
    auto& p = t.pads[(size_t)i];
    p.gainDb = 0.f; p.pan = 0.f; p.tune = 0.f; p.choke = 0; p.mute = false; p.midiNote = -1;
  }
  setDrumSong(m, {});
  if (t.instOwned) setInstrument(m, nullptr);
  const int id = kMidiBase + m;
  for (int s = 0; s < kMaxInserts; ++s) if (insertAt(id, s)) setInsert(id, s, "");
  auto& c = t.ch;
  c.name = "MIDI " + std::to_string(m + 1);
  c.gainDb = 0.f; c.trimDb = 0.f; c.pan = 0.f; c.mute = false; c.solo = false; c.polarity = false; c.armed = false;
  c.route = 0; c.chainMix = 1.f;
}

bool Engine::setInstrument(int m, std::unique_ptr<InsertProcessor> inst) {
  if (m < 0 || m >= kMidiTracks) return false;
  if (inst && !inst->isInstrument()) return false;
  auto& t = *midi_[(size_t)m];
  if (!toAudio_.push({kMidiBase + m, kInstCmd, inst.get()})) return false;
  if (t.instOwned) retiring_.push_back(std::move(t.instOwned));
  t.instOwned = std::move(inst);
  return true;
}

void Engine::setDrumSong(int m, DrumSong s) {
  if (m < 0 || m >= kMidiTracks) return;
  auto& t = *midi_[(size_t)m];
  t.song = std::move(s); ++t.version; publishDrums(m);
}
void Engine::republishDrums() { for (int m = 0; m < kMidiTracks; ++m) publishDrums(m); }

void Engine::publishDrums(int m) {
  auto& t = *midi_[(size_t)m];
  // where each bar starts, in beats (as far as the placements reach)
  TempoSection sec[kMaxTempoChanges + 1];
  const int ns = tempoSections(tempo_.load(), metro_.bpm.load(), metro_.beatsPerBar.load(), sr_, sec);
  int lastBar = 0;
  for (auto& pl : t.song.placements)
    if (pl.pattern >= 0 && pl.pattern < (int)t.song.patterns.size()) lastBar = std::max(lastBar, pl.bar + t.song.patterns[(size_t)pl.pattern].bars + 1);
  std::vector<double> beats; std::vector<int> bpb;
  for (int b = 0; b <= lastBar; ++b) {
    beats.push_back(airdaw::beatAtBar(sec, ns, b));
    int k = 0; while (k + 1 < ns && b >= sec[k + 1].bar) ++k;
    bpb.push_back(sec[k].bpb);
  }
  auto fresh = std::make_unique<DrumSequence>();
  fresh->notes = t.song.flatten(beats, bpb);
  fresh->ends = fresh->notes;
  std::stable_sort(fresh->ends.begin(), fresh->ends.end(), [](const DrumNote& a, const DrumNote& b) { return a.beat + a.len < b.beat + b.len; });
  for (auto& n : fresh->notes) fresh->endBeat = std::max(fresh->endBeat, n.beat + n.len);
  t.seq.store(fresh.get());
  t.retired.push_back(std::move(t.seqUi));
  t.seqUi = std::move(fresh);
  const DrumSequence* busy = t.hazard.load();
  t.retired.erase(std::remove_if(t.retired.begin(), t.retired.end(), [busy](const auto& p) { return p.get() != busy; }), t.retired.end());
}

void Engine::hitPad(int m, int note, float vel) {
  if (m < 0 || m >= kMidiTracks || note < 0 || note > 127) return;
  midi_[(size_t)m]->uiHits.push({note, std::clamp(vel, 0.f, 1.f)});
}

// MIDI thread: the note goes to every target track; a drum machine plays the pads mapped to it (note-offs ignored).
void Engine::midiInput(int note, float vel) {
  const uint32_t mask = midiTargets_.load();
  for (int m = 0; m < kMidiTracks; ++m) {
    if (!(mask & (1u << m))) continue;
    auto& t = *midi_[(size_t)m];
    if (t.kind.load() == kMidiInstrument) { t.midiHits.push({note, std::clamp(vel, 0.f, 1.f)}); continue; }
    if (vel <= 0.f) continue;
    for (int p = 0; p < kDrumPads; ++p) if (t.pads[(size_t)p].midiNote.load() == note) t.midiHits.push({p, std::clamp(vel, 0.f, 1.f)});
  }
}

double Engine::beatAtSample(double sample) const {
  TempoSection sec[kMaxTempoChanges + 1];
  const int ns = tempoSections(tempo_.load(), metro_.bpm.load(), metro_.beatsPerBar.load(), sr_, sec);
  return airdaw::beatAtSample(sec, ns, sample);
}
double Engine::sampleAtBeat(double beat) const {
  TempoSection sec[kMaxTempoChanges + 1];
  const int ns = tempoSections(tempo_.load(), metro_.bpm.load(), metro_.beatsPerBar.load(), sr_, sec);
  return airdaw::sampleAtBeat(sec, ns, beat);
}
double Engine::beatAtBar(int bar) const {
  TempoSection sec[kMaxTempoChanges + 1];
  const int ns = tempoSections(tempo_.load(), metro_.bpm.load(), metro_.beatsPerBar.load(), sr_, sec);
  return airdaw::beatAtBar(sec, ns, bar);
}
int Engine::beatsPerBarAt(int bar) const {
  TempoSection sec[kMaxTempoChanges + 1];
  const int ns = tempoSections(tempo_.load(), metro_.bpm.load(), metro_.beatsPerBar.load(), sr_, sec);
  int k = 0; while (k + 1 < ns && bar >= sec[k + 1].bar) ++k;
  return sec[k].bpb;
}

int64_t Engine::drumEnd() {
  int64_t end = 0;
  for (int m = 0; m < kMidiTracks; ++m) {
    auto& t = *midi_[(size_t)m];
    for (auto& n : t.seqUi->notes) {
      double len;
      if (t.kind.load() == kMidiInstrument) len = sampleAtBeat(n.beat + n.len) - sampleAtBeat(n.beat) + sr_ * 0.5;  // a release
      else {
        const auto* s = n.pad < kDrumPads ? t.pads[(size_t)n.pad].sample.load() : nullptr;
        len = s ? (double)s->l.size() / std::pow(2.0, t.pads[(size_t)n.pad].tune.load() / 12.0) : 0.0;
      }
      end = std::max(end, (int64_t)std::llround(sampleAtBeat(n.beat) + len));
    }
  }
  return end;
}

size_t Engine::readSamplerTap(float* dst, size_t maxFrames) {
  const size_t frames = std::min(maxFrames, samplerTap_.readable() / 2);
  if (frames) samplerTap_.read(dst, frames * 2);
  return frames;
}

void Engine::startVoice(MidiTrackState& t, int pad, float vel, int offset) {
  if (pad < 0 || pad >= kDrumPads) return;
  auto& p = t.pads[(size_t)pad];
  const DrumSample* s = p.sample.load(std::memory_order_acquire);
  if (!s || s->l.empty() || p.mute.load(std::memory_order_relaxed) || vel <= 0.f) return;
  const int choke = p.choke.load(std::memory_order_relaxed);
  if (choke > 0)  // the same group stops (quick fade from this note on)
    for (auto& v : t.voices)
      if (v.s && t.pads[(size_t)v.pad].choke.load(std::memory_order_relaxed) == choke && v.fadeAt < 0) v.fadeAt = std::max(offset, v.delay);
  Voice* slot = nullptr;
  for (auto& v : t.voices) if (!v.s) { slot = &v; break; }
  if (!slot) { slot = &t.voices[0]; for (auto& v : t.voices) if (v.age < slot->age) slot = &v; }  // all busy: the oldest goes
  const float g = vel * vel * dbToLin(p.gainDb.load(std::memory_order_relaxed));  // velocity curve: squared
  const float pan = std::clamp(p.pan.load(std::memory_order_relaxed), -1.f, 1.f);
  float gl, gr;
  if (s->r.empty()) { const float a = (pan + 1.f) * 0.7853981634f; gl = std::cos(a) * 1.41421356f; gr = std::sin(a) * 1.41421356f; }
  else { gl = std::min(1.f, 1.f - pan); gr = std::min(1.f, 1.f + pan); }
  *slot = Voice{s, 0.0, std::pow(2.0, std::clamp(p.tune.load(std::memory_order_relaxed), -24.f, 24.f) / 12.0), g * gl, g * gr, pad, offset, -1, 1.f, ++t.voiceAge};
  p.hits.fetch_add(1, std::memory_order_relaxed);
}

// One MIDI track for the segment: its sound (drum voices or the instrument), then its channel. Returns whether it
// produced anything (its channel's output is in its buffer).
bool Engine::processMidi(int m, const SegCtx& c, bool anySolo) {
  auto& t = *midi_[(size_t)m];
  const int n = c.n;
  float* dl = t.buf[0].data(); float* dr = t.buf[1].data();
  std::fill_n(dl, n, 0.f); std::fill_n(dr, n, 0.f);
  const bool drums = t.kind.load(std::memory_order_relaxed) == kMidiDrums;
  InsertProcessor* inst = drums ? nullptr : t.inst;
  Hit h;
  for (auto* q : {&t.uiHits, &t.midiHits})
    while (q->pop(h)) {
      if (drums) { if (h.vel > 0.f) startVoice(t, h.pad, h.vel, 0); }
      else if (inst) { if (h.vel > 0.f) inst->noteOn(h.pad, h.vel, 0); else inst->noteOff(h.pad, 0); }
    }
  // The arrangement's held notes stop when the song stops or jumps (seek, loop round).
  const bool jumped = c.playing && t.wasPlaying && c.pos != t.nextPos;
  if (inst && ((t.wasPlaying && !c.playing) || jumped))
    for (int k = 0; k < 128; ++k) if (t.seqHeld[(size_t)k]) { inst->noteOff(k, 0); t.seqHeld[(size_t)k] = 0; }
  t.wasPlaying = c.playing; t.nextPos = c.pos + n;
  if (c.playing && (drums || inst)) {  // the notes that start (and end) in this segment, on their exact sample
    const DrumSequence* seq;
    do { seq = t.seq.load(); t.hazard.store(seq); } while (seq != t.seq.load());
    if (seq && !seq->notes.empty()) {
      TempoSection sec[kMaxTempoChanges + 1];
      const int ns = tempoSections(tempo_.load(std::memory_order_acquire), metro_.bpm.load(std::memory_order_relaxed),
                                   metro_.beatsPerBar.load(std::memory_order_relaxed), sr_, sec);
      const double b0 = airdaw::beatAtSample(sec, ns, (double)c.pos), b1 = airdaw::beatAtSample(sec, ns, (double)(c.pos + n));
      auto offsetOf = [&](double beat) {
        return (int)std::clamp<double>(std::floor(airdaw::sampleAtBeat(sec, ns, beat) - (double)c.pos + 0.5), 0.0, (double)(n - 1));
      };
      if (inst) {  // note-offs first, so a note that ends where the next one starts plays again
        auto e = std::lower_bound(seq->ends.begin(), seq->ends.end(), b0, [](const DrumNote& x, double b) { return x.beat + x.len < b; });
        for (; e != seq->ends.end() && e->beat + e->len < b1; ++e)
          if (seq->ends.size() && t.seqHeld[(size_t)e->pad]) { inst->noteOff(e->pad, offsetOf(e->beat + e->len)); --t.seqHeld[(size_t)e->pad]; }
      }
      auto it = std::lower_bound(seq->notes.begin(), seq->notes.end(), b0, [](const DrumNote& x, double b) { return x.beat < b; });
      for (; it != seq->notes.end() && it->beat < b1; ++it) {
        if (drums) startVoice(t, it->pad, it->vel, offsetOf(it->beat));
        else { inst->noteOn(it->pad, it->vel, offsetOf(it->beat)); ++t.seqHeld[(size_t)it->pad]; }
      }
    }
  }
  bool any = inst != nullptr;
  if (drums)
    for (auto& v : t.voices) {
      if (!v.s) continue;
      any = true;
      const auto& s = *v.s; const bool st = !s.r.empty();
      const double len = (double)s.l.size() - 1.0;
      for (int i = v.delay; i < n; ++i) {
        if (v.fadeAt >= 0 && i >= v.fadeAt) { v.fade -= 1.f / (0.004f * (float)sr_); if (v.fade <= 0.f) { v.s = nullptr; break; } }
        if (v.pos >= len) { v.s = nullptr; break; }
        const size_t k = (size_t)v.pos; const float f = (float)(v.pos - (double)k);
        const float a = s.l[k] + (s.l[k + 1] - s.l[k]) * f;
        const float b = st ? s.r[k] + (s.r[k + 1] - s.r[k]) * f : a;
        dl[i] += a * v.gl * v.fade; dr[i] += b * v.gr * v.fade;
        v.pos += v.inc;
      }
      v.delay = 0; if (v.fadeAt >= 0) v.fadeAt = 0;
    }
  else if (inst) inst->process(dl, dr, n);
  Channel& ch = t.ch;
  bool hasFx = false; for (auto* f : ch.insert) hasFx |= (f != nullptr);
  if (!any && !hasFx) { ch.meter.peakL = ch.meter.peakR = ch.meter.rmsL = ch.meter.rmsR = 0.f; return false; }
  applyGain(dl, dr, n, ch.smoothTrim, dbToLin(ch.trimDb.load(std::memory_order_relaxed)) * (ch.polarity.load(std::memory_order_relaxed) ? -1.f : 1.f));
  runChain(ch, kMaxTracks + kNumBuses + 1 + m, dl, dr, n);
  const bool muted = ch.mute.load(std::memory_order_relaxed) || (anySolo && !ch.solo.load(std::memory_order_relaxed));
  const float target = muted ? 0.f : dbToLin(ch.gainDb.load(std::memory_order_relaxed));
  const float pan = std::clamp(ch.pan.load(std::memory_order_relaxed), -1.f, 1.f);
  const float gl = std::min(1.f, 1.f - pan), gr = std::min(1.f, 1.f + pan);
  float sg = ch.smoothGain; const float step = (target - sg) / (float)n;
  for (int i = 0; i < n; ++i) { sg += step; dl[i] *= sg * gl; dr[i] *= sg * gr; }
  ch.smoothGain = target;
  updateMeter(ch.meter, dl, dr, n);
  return true;
}

// ---------------------------------------------------------------- plugin delay compensation
// A chain's delay: its active plugins in series, a parallel group as slow as its slowest branch.
int Engine::chainLatency(const Channel& c, const InsertProcessor* skip) const {
  const InsertProcessor* act[kMaxInserts]; int na = 0;
  for (auto* fx : c.insert) if (fx && fx != skip && !fx->bypassed()) act[na++] = fx;
  int total = 0;
  for (int i = 0; i < na;) {
    int j = i + 1, g = std::max(0, act[i]->latencySamples());
    while (j < na && act[j]->parallel()) { g = std::max(g, act[j]->latencySamples()); ++j; }
    total += g; i = j;
  }
  return total;
}

// Adds a source into its destination through its delay line (`live` false: silence goes in).
void Engine::delayInto(DelayLine& d, int delay, const float* l, const float* r, bool live, float* dl, float* dr, int n) {
  delay = std::clamp(delay, 0, kMaxDelay - 1);
  if (delay != d.delay) { std::fill(d.l.begin(), d.l.end(), 0.f); std::fill(d.r.begin(), d.r.end(), 0.f); d.delay = delay; }
  if (delay == 0) { if (live) for (int i = 0; i < n; ++i) { dl[i] += l[i]; dr[i] += r[i]; } return; }
  constexpr int mask = kMaxDelay - 1;
  for (int i = 0; i < n; ++i) {
    const int w = (d.pos + i) & mask, rd = (w - delay) & mask;
    dl[i] += d.l[(size_t)rd]; dr[i] += d.r[(size_t)rd];
    d.l[(size_t)w] = live ? l[i] : 0.f; d.r[(size_t)w] = live ? r[i] : 0.f;
  }
  d.pos = (d.pos + n) & mask;
}

void Engine::setWorkerThreads(int n) {
  if (n < 0) { unsigned hc = std::thread::hardware_concurrency(); n = hc > 1 ? (int)std::min(7u, hc - 1) : 0; }
  pool_.start(n, workerInit);
}

void Engine::process(const float* const* in, int nIn, float* const* out, int nOut, int total) {
#ifdef AIRDAW_X86
  unsigned oldCsr = _mm_getcsr();
  _mm_setcsr(oldCsr | 0x8040);  // flush-to-zero + denormals-are-zero: no CPU spikes in reverb tails
#endif
  applyCommands();

  // Plugin delay compensation for this block: every path into a bus is delayed to that bus's slowest input, every
  // path into the master (tracks routed there, buses) to the master's slowest input.
  int lt[kMaxTracks], lm[kMidiTracks], lb[kNumBuses];
  for (int i = 0; i < kMaxTracks; ++i) lt[i] = chainLatency(tracks_[i]);
  for (int m = 0; m < kMidiTracks; ++m) lm[m] = chainLatency(midi_[(size_t)m]->ch) + (midi_[(size_t)m]->inst ? std::max(0, midi_[(size_t)m]->inst->latencySamples()) : 0);
  for (int b = 0; b < kNumBuses; ++b) lb[b] = chainLatency(buses_[b]);
  int maxIn[kNumBuses] = {}, toMaster = 0;
  auto routeOf = [](const Channel& ch) { const int r = ch.route.load(std::memory_order_relaxed); return r >= 1 && r <= kNumBuses ? r : 0; };
  for (int i = 0; i < kMaxTracks; ++i) { const int r = routeOf(tracks_[i]); if (r) maxIn[r - 1] = std::max(maxIn[r - 1], lt[i]); else toMaster = std::max(toMaster, lt[i]); }
  for (int m = 0; m < kMidiTracks; ++m) { const int r = routeOf(midi_[(size_t)m]->ch); if (r) maxIn[r - 1] = std::max(maxIn[r - 1], lm[m]); else toMaster = std::max(toMaster, lm[m]); }
  int busOut[kNumBuses];
  for (int b = 0; b < kNumBuses; ++b) { busOut[b] = maxIn[b] + lb[b]; toMaster = std::max(toMaster, busOut[b]); }
  int pathDelay[kMaxTracks + kMidiTracks + kNumBuses];
  for (int i = 0; i < kMaxTracks; ++i) { const int r = routeOf(tracks_[i]); pathDelay[i] = (r ? maxIn[r - 1] : toMaster) - lt[i]; }
  for (int m = 0; m < kMidiTracks; ++m) { const int r = routeOf(midi_[(size_t)m]->ch); pathDelay[kMaxTracks + m] = (r ? maxIn[r - 1] : toMaster) - lm[m]; }
  for (int b = 0; b < kNumBuses; ++b) pathDelay[kMaxTracks + kMidiTracks + b] = toMaster - busOut[b];
  const int ls = mon_.listenSlot.load(std::memory_order_relaxed);  // the meter on the master measures, it isn't in the path
  delayTotal_.store(std::min<int64_t>(toMaster + chainLatency(master_, ls >= 0 && ls < kMaxInserts ? master_.insert[(size_t)ls] : nullptr), (int64_t)kMaxDelay),
                    std::memory_order_relaxed);

  Transport& tr = transport_;
  int done = 0;
  while (done < total) {
    { int64_t sk = tr.seekReq.exchange(-1); if (sk >= 0) tr.pos.store(sk); }
    SegCtx c{in, nIn, done, 0, tr.playing.load(), tr.recording.load(), tr.punchOn.load(), true, false, tr.pos.load()};
    const int64_t loopIn = tr.loopIn.load(), loopOut = tr.loopOut.load();
    const bool loopActive = tr.loopOn.load() && loopOut > loopIn;
    const int64_t pIn = tr.punchIn.load(), pOut = tr.punchOut.load();
    int n = std::min(maxBlock_, total - done);  // never more than the inserts were prepared for
    if (c.playing && applyAutomation(c.pos)) n = std::min(n, 256);  // automation: re-applied every 256 samples at most
    // Count-in: tracks only monitor live input, nothing records, the position is held. The segment is
    // cut where the count-in ends so recording starts on the exact sample.
    int64_t ciLeft = c.playing ? tr.countInLeft.load() : 0;
    const bool countIn = ciLeft > 0;
    if (countIn) { n = (int)std::min<int64_t>(n, ciLeft); c.playing = false; }
    if (c.playing) {  // split blocks at loop end and punch points so they land on the exact sample
      auto lim = [&](int64_t b) { if (b > c.pos) n = (int)std::min<int64_t>(n, b - c.pos); };
      if (loopActive && c.pos < loopOut) lim(loopOut);
      if (c.punchOn) { lim(pIn); lim(pOut); }
    }
    c.n = n;
    c.inRange = !c.punchOn || (c.pos >= pIn && c.pos < pOut);
    for (auto& b : busBuf_) { std::fill_n(b[0].data(), n, 0.f); std::fill_n(b[1].data(), n, 0.f); }
    std::fill_n(masterBuf_[0].data(), n, 0.f);
    std::fill_n(masterBuf_[1].data(), n, 0.f);
    for (auto& t : tracks_) c.anySolo |= t.solo.load(std::memory_order_relaxed);
    for (auto& m : midi_) c.anySolo |= m->ch.solo.load(std::memory_order_relaxed);
    {  // pad sampling: the chosen inputs, as they come in
      const int sl = samplerL_.load(std::memory_order_relaxed);
      if (sl >= 0 && sl < nIn) {
        const int sr2 = samplerR_.load(std::memory_order_relaxed);
        const float* a = in[sl] + done; const float* b = (sr2 >= 0 && sr2 < nIn) ? in[sr2] + done : a;
        if (samplerTap_.freeSpace() >= (size_t)n * 2) {
          float tmp[512];
          for (int i = 0; i < n; i += 256) {
            const int m = std::min(256, n - i);
            for (int k = 0; k < m; ++k) { tmp[2 * k] = a[i + k]; tmp[2 * k + 1] = b[i + k]; }
            samplerTap_.write(tmp, (size_t)m * 2);
          }
        }
      }
    }

    // Phase 1: tracks in parallel (each touches only its own state and buffers).
    int busy = 0;
    for (auto& t : tracks_) {
      bool hasFx = false; for (auto* f : t.insert) hasFx |= (f != nullptr);
      busy += (hasFx || t.take.load(std::memory_order_relaxed) || t.comp.load(std::memory_order_relaxed) ||
               t.inputL.load(std::memory_order_relaxed) >= 0 || t.recActive);
    }
    struct Job { Engine* e; const SegCtx* c; } job{this, &c};
    auto trackFn = [](void* p, int i) { auto* j = (Job*)p; j->e->processTrack(i, *j->c); };
    if (busy >= 4) pool_.run(kMaxTracks, trackFn, &job);
    else for (int i = 0; i < kMaxTracks; ++i) processTrack(i, c);

    // Sum in fixed track order on this thread, so the result is bit-identical for any thread count. Each path goes
    // through its delay line (plugin delay compensation).
    auto dest = [&](const Channel& ch, float*& dl, float*& dr) {
      const int rt = routeOf(ch);
      if (rt) { dl = busBuf_[rt - 1][0].data(); dr = busBuf_[rt - 1][1].data(); } else { dl = masterBuf_[0].data(); dr = masterBuf_[1].data(); }
    };
    for (int ti = 0; ti < kMaxTracks; ++ti) {
      float *dl, *dr; dest(tracks_[ti], dl, dr);
      delayInto(delays_[(size_t)ti], pathDelay[ti], trackBuf_[ti][0].data(), trackBuf_[ti][1].data(), trackLive_[ti] != 0, dl, dr, n);
    }
    for (int m = 0; m < kMidiTracks; ++m) {  // MIDI tracks (on this thread: they are few)
      const bool live = processMidi(m, c, c.anySolo);
      float *dl, *dr; dest(midi_[(size_t)m]->ch, dl, dr);
      delayInto(delays_[(size_t)(kMaxTracks + m)], pathDelay[kMaxTracks + m], midi_[(size_t)m]->buf[0].data(), midi_[(size_t)m]->buf[1].data(), live, dl, dr, n);
    }

    // Phase 2: buses in parallel, then summed into master in bus order.
    bool anyBusSolo = false;
    for (auto& b : buses_) anyBusSolo |= b.solo.load(std::memory_order_relaxed);
    struct BJob { Engine* e; int n; bool solo; } bjob{this, n, anyBusSolo};
    auto busFn = [](void* p, int i) { auto* j = (BJob*)p; j->e->processBus(i, j->n, j->solo); };
    if (busy >= 4) pool_.run(kNumBuses, busFn, &bjob);
    else for (int i = 0; i < kNumBuses; ++i) processBus(i, n, anyBusSolo);
    float* ml = masterBuf_[0].data(); float* mr = masterBuf_[1].data();
    for (int bi = 0; bi < kNumBuses; ++bi)
      delayInto(delays_[(size_t)(kMaxTracks + kMidiTracks + bi)], pathDelay[kMaxTracks + kMidiTracks + bi], busBuf_[bi][0].data(), busBuf_[bi][1].data(), true, ml, mr, n);

    // Phase 3: master. The listening slot (the Hit Record Meter) is not part of the chain: it measures after the master
    // fader, like every other meter and the export (on B it measures the reference instead, below).
    const Reference* ref = ref_.load(std::memory_order_acquire);
    const bool onB = ref && mon_.listenB.load(std::memory_order_relaxed);
    const int ls = mon_.listenSlot.load(std::memory_order_relaxed);
    InsertProcessor* listenFx = (ls >= 0 && ls < kMaxInserts) ? master_.insert[(size_t)ls] : nullptr;
    // The dry master: the bus before the master chain, delayed by the chain's latency, through its own fader.
    float* xl = dryBuf_[0].data(); float* xr = dryBuf_[1].data();
    std::fill_n(xl, n, 0.f); std::fill_n(xr, n, 0.f);
    delayInto(dryDelay_, chainLatency(master_, listenFx), ml, mr, true, xl, xr, n);
    applyGain(xl, xr, n, dry_.smoothGain,
              dry_.mute.load(std::memory_order_relaxed) ? 0.f
                  : dbToLin(dry_.gainDb.load(std::memory_order_relaxed)) * (dry_.polarity.load(std::memory_order_relaxed) ? -1.f : 1.f));
    updateMeter(dry_.meter, xl, xr, n);
    runChain(master_, kMaxTracks + kNumBuses, ml, mr, n, listenFx);
    applyGain(ml, mr, n, master_.smoothGain,
              master_.mute.load(std::memory_order_relaxed) ? 0.f
                  : dbToLin(master_.gainDb.load(std::memory_order_relaxed)));
    updateMeter(master_.meter, ml, mr, n);
    {  // what leaves the master: wet, dry or both (ramped over the block when it changes)
      const int mo = masterOut.load(std::memory_order_relaxed);
      const float wt = mo == OutDry ? 0.f : 1.f, dt = mo == OutWet ? 0.f : 1.f;
      if (wt != wetSm_ || dt != drySm_ || dt != 0.f) {
        const float ws = (wt - wetSm_) / (float)n, ds = (dt - drySm_) / (float)n;
        float w = wetSm_, d = drySm_;
        for (int i = 0; i < n; ++i) { w += ws; d += ds; ml[i] = ml[i] * w + xl[i] * d; mr[i] = mr[i] * w + xr[i] * d; }
        wetSm_ = wt; drySm_ = dt;
      }
    }
    updateMeter(outMeter, ml, mr, n);
    if (listenFx && !onB) listenFx->process(ml, mr, n);  // the meter: after the master fader

    // Master tap for analysis: the mix (before the reference, monitor section and click).
    writeTap(tap_, ml, mr, n);

    // Reference A/B. The reference runs on its own transport (or follows the song with sync). Its raw samples go
    // to the reference tap whenever it plays; on B they replace the mix (with the level-match gain).
    if (ref) {
      const int64_t len = (int64_t)ref->l.size();
      const bool sync = mon_.refSync.load(std::memory_order_relaxed);
      { const int64_t sk = mon_.refSeek.exchange(-1); if (sk >= 0 && !sync) mon_.refPos.store(std::min(sk, len)); }
      const int64_t rp = sync ? std::max<int64_t>(0, c.pos - delayTotal_.load(std::memory_order_relaxed)) : mon_.refPos.load(std::memory_order_relaxed);  // synced: with the (delayed) mix
      const bool playing = sync ? c.playing : mon_.refPlaying.load(std::memory_order_relaxed);
      float* rl = refBuf_[0].data(); float* rr = refBuf_[1].data();
      if (playing || onB) {
        const bool st = !ref->r.empty();
        for (int i = 0; i < n; ++i) {
          const int64_t p = rp + i;
          const bool in = playing && p >= 0 && p < len;
          rl[i] = in ? ref->l[(size_t)p] : 0.f;
          rr[i] = in ? (st ? ref->r[(size_t)p] : rl[i]) : 0.f;
        }
      }
      if (playing) writeTap(refTap_, rl, rr, n);
      if (onB) {
        const float target = dbToLin(mon_.refGainDb.load(std::memory_order_relaxed));
        const float step = (target - refGain_) / (float)n;
        for (int i = 0; i < n; ++i) { refGain_ += step; ml[i] = rl[i] * refGain_; mr[i] = rr[i] * refGain_; }
        refGain_ = target;
        if (listenFx) listenFx->process(ml, mr, n);  // the meter measures what is heard
      }
      if (sync) {
        mon_.refPlaying.store(playing, std::memory_order_relaxed);
        mon_.refPos.store(std::clamp<int64_t>(playing ? rp + n : rp, 0, len), std::memory_order_relaxed);
      } else if (playing) {
        const int64_t np = std::min(len, rp + n);
        mon_.refPos.store(np);
        if (np >= len) mon_.refPlaying.store(false);  // stops at the end
      }
    }
    writeTap(heardTap_, ml, mr, n);  // what is heard (mix or reference), for the listening tools

    applyMonitor(ml, mr, n, 0);

    // Click goes to the output only (after master inserts and meter, so it is never recorded or metered).
    if (countIn) {
      addClick(ml, mr, n, tr.countInTotal.load() - ciLeft);
      tr.countInLeft.compare_exchange_strong(ciLeft, ciLeft - n);  // a stop() in between wins
    } else if (c.playing && metro_.enabled.load(std::memory_order_relaxed)) {
      if (const int64_t d = delayTotal_.load(std::memory_order_relaxed); c.pos >= d) addClick(ml, mr, n, c.pos - d);  // in time with the delayed mix
    }

    for (int o = 0; o < nOut; ++o) {
      if (o == 0) std::memcpy(out[0] + done, ml, n * sizeof(float));
      else if (o == 1) std::memcpy(out[1] + done, mr, n * sizeof(float));
      else std::fill_n(out[o] + done, n, 0.f);
    }

    if (c.playing) {
      int64_t np = c.pos + n;
      if (loopActive && np >= loopOut) {  // loop wrap: every recording pass becomes its own take
        for (int ti = 0; ti < kMaxTracks; ++ti)
          if (tracks_[ti].recActive) { writer_->endTake(ti); tracks_[ti].recActive = false; }
        np = loopIn;
      }
      tr.pos.store(np);
    }
    done += n;
  }
#ifdef AIRDAW_X86
  _mm_setcsr(oldCsr);
#endif
}

}  // namespace airdaw

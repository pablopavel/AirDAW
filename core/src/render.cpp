#include "airdaw/render.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <vector>
#include "airdaw/wav_io.h"

namespace airdaw {

int64_t songEnd(Engine& e) {
  int64_t end = 0;
  for (int t = 0; t < kMaxTracks; ++t)
    end = std::max(end, e.trackEnd(t));  // the active take and any comp sections
  return std::max(end, e.drumEnd());     // and the drum machine's last note, rung out
}

RenderResult renderMix(Engine& e, const std::string& path, const RenderOptions& o, const std::function<bool(double)>& progress) {
  RenderResult r;
  if (o.end <= o.start) { r.error = "nothing to render (the range is empty)"; return r; }
  // An export is the mix of the recorded takes only: no live input, no click, no recording, no looping.
  for (int t = 0; t < kMaxTracks; ++t) { e.track(t).armed = false; e.track(t).audition = false; }
  for (int m = 0; m < kMidiTracks; ++m) e.midiChannel(m).armed = false;
  auto& m = e.metronome(); m.enabled = false; m.countInBars = 0;
  auto& mon = e.monitor();  // the monitor section and the reference are for listening only
  mon.mono = false; mon.dim = false; mon.polarity = false; mon.solo = Monitor::Stereo; mon.listenB = false; mon.refPlaying = false; mon.refSync = false;
  auto& tr = e.transport(); tr.stop(); tr.loopOn = false; tr.punchOn = false;
  tr.seek(o.start);

  WavWriter wav;
  if (!wav.open(path, 2, (int)std::lround(e.sampleRate()), o.bits)) { r.error = "cannot create " + path; return r; }
  const int64_t total = (o.end - o.start) + (int64_t)std::llround(std::max(0.0, o.tailSeconds) * e.sampleRate());
  const int bs = std::clamp(o.blockSize, 16, e.maxBlock());  // what the plugins were prepared for
  std::vector<float> l((size_t)bs), rr((size_t)bs), inter((size_t)bs * 2);
  float* out[2] = {l.data(), rr.data()};

  auto discard = [&](const char* why) {  // stop, and remove the incomplete file
    tr.stop(); wav.close();
    std::error_code ec; std::filesystem::remove(std::filesystem::u8path(path), ec);
    r.error = why; return r;
  };
  tr.play();  // the first block applies the seek, then plays from there
  // Plugin delay compensation makes the mix come out late by e.latencySamples() (known once the first block ran):
  // that much is rendered extra and the first that-many frames are left out, so the file starts exactly at `start`.
  int64_t done = 0, skip = -1, rendered = 0;
  while (done < total) {
    const int n = (int)std::min<int64_t>(bs, total - done + std::max<int64_t>(0, skip < 0 ? 0 : skip - rendered));
    e.process(nullptr, 0, out, 2, n);
    if (skip < 0) skip = e.latencySamples();
    int first = 0;  // frames of this block still inside the delay
    if (rendered < skip) first = (int)std::min<int64_t>(n, skip - rendered);
    rendered += n;
    const int keep = (int)std::min<int64_t>(n - first, total - done);
    for (int i = 0; i < keep; ++i) {
      const size_t k = (size_t)(first + i);
      inter[(size_t)(2 * i)] = l[k]; inter[(size_t)(2 * i + 1)] = rr[k];
      r.peak = std::max(r.peak, std::max(std::fabs(l[k]), std::fabs(rr[k])));
    }
    if (keep > 0 && !wav.write(inter.data(), (size_t)keep)) return discard("disk full or write error");
    done += std::max(0, keep);
    if (progress && !progress((double)done / (double)total)) return discard("cancelled");
  }
  tr.stop();
  wav.close();
  r.ok = true; r.frames = done;
  return r;
}

}  // namespace airdaw

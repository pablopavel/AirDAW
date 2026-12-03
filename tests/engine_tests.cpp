#define _USE_MATH_DEFINES
// Headless engine tests + real-time load benchmark. No audio hardware needed.
#include <algorithm>
#include <chrono>
#include <thread>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>
#include <cstdlib>
#include <cstring>
#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dlfcn.h>
#endif
#include "airdaw/engine.h"
#include "airdaw/fx_library.h"
#include "airdaw/session.h"
#include "airdaw/render.h"
#include "airdaw/analysis.h"
#include "airdaw/resample.h"
#include "airdaw/work_pool.h"
#include <filesystem>
#include <fstream>

using namespace airdaw;
static int failures = 0;
#define CHECK(c, ...) do { if (!(c)) { ++failures; std::printf("FAIL %s:%d  ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

static const double SR = 96000.0;
static const int N = 64;

struct Rig {
  Engine e{SR};
  std::vector<std::vector<float>> in, out;
  Rig() : in(8, std::vector<float>(N)), out(2, std::vector<float>(N)) {}
  void sine(int ch, float amp, int offset = 0) {
    for (int i = 0; i < N; ++i) in[ch][i] = amp * std::sin(2 * M_PI * 1000.0 * (offset + i) / SR);
  }
  // run `blocks` blocks of sine on input 0 and return last block peak L,R
  void run(int blocks, float amp, float& pl, float& pr) {
    // Live input is only heard on armed (monitoring) tracks, so arm every track that has an input.
    for (int t = 0; t < kMaxTracks; ++t) if (e.track(t).inputL.load() >= 0) e.track(t).armed = true;
    const float* ip[8]; float* op[2] = {out[0].data(), out[1].data()};
    for (int c = 0; c < 8; ++c) ip[c] = in[c].data();
    for (int b = 0; b < blocks; ++b) { sine(0, amp, b * N); e.process(ip, 8, op, 2, N); }
    pl = pr = 0;
    for (int i = 0; i < N; ++i) { pl = std::max(pl, std::fabs(out[0][i])); pr = std::max(pr, std::fabs(out[1][i])); }
  }
};

// ---- recording helpers ----
static float sigAt(long k) { return 0.5f * std::sin(2 * M_PI * 1000.0 * k / SR); }
// Feeds sigAt(k) on input 0 for `frames` frames in odd-sized blocks; returns left output.
static std::vector<float> stream(Engine& e, long& k, int frames, int blk = 100) {
  std::vector<float> outL; std::vector<float> in(blk), l(blk), r(blk);
  for (int done = 0; done < frames; done += blk) {
    int n = std::min(blk, frames - done);
    for (int i = 0; i < n; ++i) in[i] = sigAt(k + i);
    const float* ip[1] = {in.data()}; float* op[2] = {l.data(), r.data()};
    e.process(ip, 1, op, 2, n); k += n;
    outL.insert(outL.end(), l.begin(), l.begin() + n);
  }
  return outL;
}
static std::vector<std::string> g_tmpDirs;
static std::string tmpDir() {
  static int n = 0;
  auto p = std::filesystem::temp_directory_path() /
           ("airdaw_test_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "_" + std::to_string(n++));
  std::filesystem::create_directories(p); g_tmpDirs.push_back(p.string()); return p.string();
}
static const bool kQuick = std::getenv("AIRDAW_QUICK") != nullptr;  // short runs (for sanitizers)
static float db(float x) { return 20 * std::log10(std::max(x, 1e-9f)); }

// Metronome: clicks on the beat grid, accent on beat 1, output only (never recorded), count-in.
static void testMetronome() {
  { const int beat = 48000;  // 120 BPM at 96 kHz
    const int clickLen = (int)(SR * 0.03);
    auto peakIn = [](const std::vector<float>& v, size_t a, size_t b) { float p = 0; for (size_t i = a; i < b && i < v.size(); ++i) p = std::max(p, std::fabs(v[i])); return p; };
    auto zeroCross = [](const std::vector<float>& v, size_t a, size_t b) { int z = 0; for (size_t i = a + 1; i < b; ++i) z += (v[i - 1] < 0) != (v[i] < 0); return z; };
    { Engine e(SR); auto& m = e.metronome(); m.enabled = true; m.bpm = 120; m.beatsPerBar = 4; m.levelDb = 0;
      e.transport().play(); long k = 0; auto out = stream(e, k, 5 * beat, 64);
      bool grid = true;
      for (int b = 0; b < 5; ++b) {
        grid &= peakIn(out, (size_t)b * beat, (size_t)b * beat + clickLen) > 0.3f;               // click present
        grid &= peakIn(out, (size_t)b * beat + clickLen, (size_t)(b + 1) * beat) == 0.f;         // silence between
      }
      CHECK(grid, "metronome clicks not on the beat grid");
      const int zAccent = zeroCross(out, 0, clickLen), zBeat = zeroCross(out, beat, beat + clickLen), zBar = zeroCross(out, 4 * beat, 4 * beat + clickLen);
      CHECK(zAccent > zBeat && zBar == zAccent, "accent on beat 1 (zero crossings %d vs %d, next bar %d)", zAccent, zBeat, zBar);
      e.transport().stop(); auto silent = stream(e, k, 2000, 64);
      CHECK(peakIn(silent, 0, silent.size()) == 0.f, "metronome must be silent when stopped"); }
    { Engine e(SR); auto dir = tmpDir(); e.track(0).inputL = 0; e.track(0).armed = true;  // click is not in the take
      e.metronome().enabled = true; e.metronome().levelDb = 0;
      long k = 0; e.startRecording(dir); stream(e, k, 20000); e.stopRecording(); stream(e, k, 200); e.flushRecording();
      auto f = e.pollFinishedTakes(); bool exact = f.size() == 1;
      if (exact) { WavData w; readWav(f[0].path, w); exact = w.left.size() == 20000; for (size_t i = 0; exact && i < w.left.size(); ++i) exact = w.left[i] == sigAt((long)i); }
      CHECK(exact, "take recorded with metronome on must be bit-exact (no click)"); }
    { Engine e(SR); auto dir = tmpDir(); e.track(0).inputL = 0; e.track(0).armed = true;  // 1-bar count-in
      e.track(0).mute = true;  // keep live monitoring off the output so only the click is measured (recording is pre-fader)
      auto& m = e.metronome(); m.countInBars = 1; m.beatsPerBar = 4; m.bpm = 120; m.levelDb = 0;  // enabled stays off
      long k = 0; e.startRecording(dir);
      CHECK(e.transport().countingIn(), "count-in should be active");
      auto ci = stream(e, k, 4 * beat + 20000, 77);  // 77-sample blocks: the count-in ends mid-block
      CHECK(!e.transport().countingIn(), "count-in should be over");
      bool clicks = true; for (int b = 0; b < 4; ++b) clicks &= peakIn(ci, (size_t)b * beat, (size_t)b * beat + clickLen) > 0.3f;
      CHECK(clicks, "count-in clicks missing");
      CHECK(peakIn(ci, 4 * beat, ci.size()) == 0.f, "no click after count-in when the metronome is off");
      CHECK(e.transport().pos.load() == 20000, "pos after count-in=%lld", (long long)e.transport().pos.load());
      e.stopRecording(); stream(e, k, 200); e.flushRecording(); e.transport().stop();
      auto f = e.pollFinishedTakes(); bool ok = f.size() == 1;
      if (ok) { WavData w; readWav(f[0].path, w); ok = f[0].start == 0 && w.left.size() == 20000;
        for (size_t i = 0; ok && i < w.left.size(); ++i) ok = w.left[i] == sigAt(4L * beat + (long)i); }
      CHECK(ok, "count-in take must start exactly when the count-in ends");
      // Stop during a count-in: nothing recorded, nothing moves.
      e.metronome().countInBars = 2; e.startRecording(dir); stream(e, k, beat); e.transport().stop(); stream(e, k, 2000); e.flushRecording();
      CHECK(e.pollFinishedTakes().empty() && e.transport().pos.load() == 20200 && !e.transport().countingIn(), "stop during count-in");
      std::printf("metronome: clicks on grid, accent on beat 1, not recorded, 1-bar count-in starts the take sample-exact\n"); }
    { Engine a(SR); auto& m = a.metronome(); m.enabled = true; m.bpm = 93.5f; m.beatsPerBar = 7; m.levelDb = -12; m.countInBars = 2;
      auto p = tmpDir() + "/metro.airdaw"; CHECK(saveSession(a, p).ok, "metro save");
      Engine b(SR); CHECK(loadSession(b, p).ok, "metro load"); auto& n = b.metronome();
      CHECK(n.enabled && n.bpm == 93.5f && n.beatsPerBar == 7 && n.levelDb == -12.f && n.countInBars == 2, "metronome settings round trip"); }
  // Tempo map: 120 BPM 4/4 for bars 1-2, then 60 BPM 3/4 from bar 3. Clicks follow it, accent on each bar's first beat.
  { const int beat = 48000, bar3 = 8 * beat, slow = 96000, clickLen = (int)(SR * 0.03);
    auto peakIn = [](const std::vector<float>& v, size_t a, size_t b) { float p = 0; for (size_t i = a; i < b && i < v.size(); ++i) p = std::max(p, std::fabs(v[i])); return p; };
    auto zeroCross = [](const std::vector<float>& v, size_t a, size_t b) { int z = 0; for (size_t i = a + 1; i < b; ++i) z += (v[i - 1] < 0) != (v[i] < 0); return z; };
    Engine e(SR); auto& m = e.metronome(); m.enabled = true; m.bpm = 120; m.beatsPerBar = 4; m.levelDb = 0;
    e.setTempoMap({{3, 60.f, 3}, {1, 200.f, 4}, {3, 90.f, 4}});  // bar 1 is ignored (the metronome's own), the duplicate bar 3 too
    CHECK(e.tempoMap() && e.tempoMap()->changes.size() == 1 && e.tempoMap()->changes[0].bpm == 60.f, "tempo map cleaned up");
    TempoSection sec[kMaxTempoChanges + 1];
    const int ns = tempoSections(e.tempoMap(), 120.0, 4, SR, sec);
    CHECK(ns == 2 && sec[1].start == bar3 && std::fabs(sampleAtBar(sec, ns, 2.0) - bar3) < 1e-6 && std::fabs(barAtSample(sec, ns, bar3 + slow) - (2.0 + 1.0 / 3.0)) < 1e-9,
          "tempo sections / bar <-> sample");
    e.transport().play(); long k = 0; auto out = stream(e, k, bar3 + 4 * slow, 64);
    bool ok = true;
    for (int b = 0; b < 8; ++b) ok &= peakIn(out, (size_t)b * beat, (size_t)b * beat + clickLen) > 0.3f;
    for (int b = 0; b < 4; ++b) ok &= peakIn(out, (size_t)(bar3 + b * slow), (size_t)(bar3 + b * slow + clickLen)) > 0.3f;
    ok &= peakIn(out, (size_t)(bar3 + beat), (size_t)(bar3 + beat + clickLen)) == 0.f;  // where 120 BPM would have clicked
    CHECK(ok, "clicks follow the tempo map");
    const int zA = zeroCross(out, bar3, bar3 + clickLen), zB = zeroCross(out, bar3 + slow, bar3 + slow + clickLen), zC = zeroCross(out, bar3 + 3 * slow, bar3 + 3 * slow + clickLen);
    CHECK(zA > zB && zC == zA, "3/4 after the change: accent every 3 beats (%d %d %d)", zA, zB, zC);
    // click sounds: each one sounds, and differs from the beep
    std::vector<std::vector<float>> clicks;
    for (int sd = 0; sd < kNumClickSounds; ++sd) {
      Engine f(SR); auto& mm = f.metronome(); mm.enabled = true; mm.bpm = 120; mm.levelDb = 0; mm.sound = sd;
      f.transport().play(); long kk = 0; clicks.push_back(stream(f, kk, beat, 64));
      CHECK(peakIn(clicks.back(), 0, (size_t)(SR * 0.12)) > 0.2f && peakIn(clicks.back(), (size_t)(SR * 0.12), clicks.back().size()) == 0.f,
            "click sound %s sounds, and stops in time", clickSoundName(sd));
      if (sd > 0) { double d = 0; for (size_t i = 0; i < clicks[0].size(); ++i) d += std::fabs(clicks.back()[i] - clicks[0][i]); CHECK(d > 50.0, "%s differs from the beep", clickSoundName(sd)); }
    }
    // the sound and the map are saved with the session
    m.sound = kClickCowbell; auto p = tmpDir() + "/tm.airdaw"; CHECK(saveSession(e, p).ok, "tempo save");
    Engine g(SR); CHECK(loadSession(g, p).ok, "tempo load");
    CHECK(g.metronome().sound == kClickCowbell && g.tempoMap() && g.tempoMap()->changes.size() == 1 && g.tempoMap()->changes[0].bar == 3 &&
          g.tempoMap()->changes[0].bpm == 60.f && g.tempoMap()->changes[0].beatsPerBar == 3, "click sound and tempo map round trip");
    e.setTempoMap({}); CHECK(e.tempoMap() == nullptr, "an empty map clears it");
    std::printf("tempo map: clicks follow tempo and time-signature changes, %d click sounds, saved with the session\n", (int)kNumClickSounds); } }
}

// Two inputs: input 0 = sigAt(k), input 1 = a 300 Hz tone. Returns left/right output.
static float sig2At(long k) { return 0.3f * std::sin(2 * M_PI * 300.0 * k / SR); }
static void stream2(Engine& e, long& k, int frames, std::vector<float>& L, std::vector<float>& R, int blk = 64) {
  std::vector<float> a(blk), b(blk), l(blk), r(blk);
  for (int done = 0; done < frames; done += blk) {
    const int n = std::min(blk, frames - done);
    for (int i = 0; i < n; ++i) { a[i] = sigAt(k + i); b[i] = sig2At(k + i); }
    const float* ip[2] = {a.data(), b.data()}; float* op[2] = {l.data(), r.data()};
    e.process(ip, 2, op, 2, n); k += n;
    L.insert(L.end(), l.begin(), l.begin() + n); R.insert(R.end(), r.begin(), r.begin() + n);
  }
}
static float peakOf(const std::vector<float>& v, size_t from = 0) { float p = 0; for (size_t i = from; i < v.size(); ++i) p = std::max(p, std::fabs(v[i])); return p; }

// Live input is heard only when armed + monitoring (or auditioning); recording does not depend on monitoring.
// Layering: a second track records while the first plays its take back.
static void testMonitoringAndLayering() {
  { Engine e(SR); auto& t = e.track(0); t.inputL = 0; t.pan = -1.f;
    long k = 0; std::vector<float> L, R;
    stream2(e, k, 2000, L, R);
    CHECK(peakOf(L) == 0.f && t.meter.peakL.load() == 0.f, "unarmed track must not pass live input (peak %f)", peakOf(L));
    t.armed = true; L.clear(); R.clear(); stream2(e, k, 2000, L, R);
    CHECK(std::fabs(peakOf(L, 500) - 0.5f) < 0.01f, "armed + monitoring must pass input (peak %f)", peakOf(L, 500));
    t.monitor = false; L.clear(); R.clear(); stream2(e, k, 2000, L, R);
    CHECK(peakOf(L, 500) == 0.f, "monitoring off must silence the input (peak %f)", peakOf(L, 500));
    CHECK(t.meter.peakL.load() > 0.4f, "armed track meter must show the input level even when not monitoring");
    t.armed = false; t.audition = true; L.clear(); R.clear(); stream2(e, k, 2000, L, R);
    CHECK(peakOf(L, 500) > 0.4f, "audition must pass input on an unarmed track"); }
  { Engine e(SR); auto dir = tmpDir(); auto& t = e.track(0); t.inputL = 0; t.armed = true; t.monitor = false;
    long k = 0; std::vector<float> L, R;
    e.startRecording(dir); stream2(e, k, 5000, L, R); e.transport().stop(); stream2(e, k, 64, L, R); e.flushRecording();
    auto f = e.pollFinishedTakes(); bool ok = f.size() == 1;
    if (ok) { WavData w; readWav(f[0].path, w); ok = w.left.size() == 5000; for (size_t i = 0; ok && i < 5000; ++i) ok = w.left[i] == sigAt((long)i); }
    CHECK(ok && peakOf(L) == 0.f, "monitoring off: take must still be bit-exact and nothing audible"); }
  { Engine e(SR); auto dir = tmpDir();
    auto& a = e.track(0); a.inputL = 0; a.armed = true; a.pan = -1.f;
    long k = 0; std::vector<float> L, R;
    e.startRecording(dir); stream2(e, k, 20000, L, R); e.transport().stop(); stream2(e, k, 64, L, R); e.flushRecording();
    auto f1 = e.pollFinishedTakes();
    CHECK(f1.size() == 1, "layering: first take"); if (f1.size() != 1) return;
    e.setActiveTake(0, e.addTake(0, f1[0].path, f1[0].start));
    a.armed = false;
    auto& b = e.track(1); b.inputL = 1; b.armed = true; b.pan = 1.f;  // second take from input 2, hard right
    e.transport().seek(0); long k2 = 0; std::vector<float> L2, R2;
    e.startRecording(dir); stream2(e, k2, 20000, L2, R2); e.transport().stop(); stream2(e, k2, 64, L2, R2); e.flushRecording();
    auto f2 = e.pollFinishedTakes();
    bool ok = f2.size() == 1 && f2[0].track == 1;
    if (ok) { WavData w; readWav(f2[0].path, w); ok = w.left.size() == 20000; for (size_t i = 0; ok && i < 20000; ++i) ok = w.left[i] == sig2At((long)i); }
    CHECK(ok, "layering: track 2 take must hold input 2, bit-exact");
    bool pb = true; for (size_t i = 0; pb && i < 20000; ++i) pb = std::fabs(L2[i] - sigAt((long)i)) < 1e-6f;
    CHECK(pb, "layering: track 1 must play its take back while track 2 records");
    std::printf("monitoring: heard only when armed + monitoring; layering: track 2 overdubs while track 1 plays back\n"); }
}

// Takes bar: loop passes as takes, keep one, remove the others (also the one playing), keep survives save/load.
static void testKeepAndRemoveTakes() {
  Engine e(SR); auto dir = tmpDir(); auto& tk = e.track(0); tk.inputL = 0; tk.armed = true; tk.pan = -1.f;
  auto& t = e.transport(); t.loopOn = true; t.loopIn = 1000; t.loopOut = 3000; t.seek(1000);
  long k = 0; stream(e, k, 0);
  e.startRecording(dir); stream(e, k, 6000); e.transport().stop(); stream(e, k, 100); e.flushRecording();
  auto f = e.pollFinishedTakes(); std::sort(f.begin(), f.end(), [](auto& a, auto& b) { return a.path < b.path; });
  CHECK(f.size() == 3, "3 loop passes, got %zu", f.size()); if (f.size() != 3) return;
  for (auto& x : f) e.setActiveTake(0, e.addTake(0, x.path, x.start));  // like the app: the newest pass is active
  const Take* playing = e.takeAt(0, 2);
  e.setTakeKeep(0, 1, true);
  for (int i = e.numTakes(0) - 1; i >= 0; --i) if (!e.takeAt(0, i)->keep) e.removeTake(0, i);
  CHECK(e.numTakes(0) == 1 && e.takeAt(0, 0)->keep && e.takeAt(0, 0)->path == f[1].path, "only the kept take remains");
  CHECK(e.track(0).take.load() == nullptr, "removing the playing take must deactivate it");
  CHECK(playing->l.size() == 2000, "a removed take's audio stays valid in memory");
  e.setActiveTake(0, 0); tk.armed = false;
  CHECK(saveSession(e, dir + "/k.airdaw").ok, "save kept");
  Engine b(SR); auto r = loadSession(b, dir + "/k.airdaw");
  CHECK(r.ok && b.numTakes(0) == 1 && b.takeAt(0, 0)->keep && b.track(0).take.load() == b.takeAt(0, 0), "keep flag and active take survive save/load");
  std::printf("takes: keep / remove unkept / save and reload OK\n");
}

// Comping: sections of a track played from other takes, sample-exact edges, outside = active take or silence,
// equal-power crossfades, overlapping picks, removal, save/load, export.
static void testComping() {
  auto dir = tmpDir();
  auto wav = [&](const char* name, float v, int frames) {
    WavWriter w; w.open(dir + "/" + name, 1, (int)SR); std::vector<float> x((size_t)frames, v); w.write(x.data(), x.size()); w.close();
    return dir + "/" + name;
  };
  Engine e(SR); auto& t = e.track(0); t.pan = -1.f;
  const int A = e.addTake(0, wav("a.wav", 0.25f, 20000), 0);      // full-length pass
  const int B = e.addTake(0, wav("b.wav", 0.75f, 5000), 5000);    // a loop pass over [5000, 10000)
  const int C = e.addTake(0, wav("c.wav", 0.5f, 20000), 0);
  e.setActiveTake(0, A);
  auto play = [&](std::vector<float>& L) { std::vector<float> R; L.clear(); long k = 0; e.transport().seek(0); e.transport().play(); stream2(e, k, 20000, L, R, 333); e.transport().stop(); };
  std::vector<float> L;
  e.compCrossfadeMs = 0.f;
  e.setCompSection(0, 5000, 10000, e.takeAt(0, B));
  play(L);
  CHECK(L[4999] == 0.25f && L[5000] == 0.75f && L[9999] == 0.75f && L[10000] == 0.25f && L[19999] == 0.25f,
        "comp: B plays exactly in [5000, 10000), the active take elsewhere (%f %f %f %f)", L[4999], L[5000], L[9999], L[10000]);
  CHECK(e.trackEnd(0) == 20000, "track end with the active take outside: %lld", (long long)e.trackEnd(0));
  e.setCompSilenceOutside(0, true); play(L);
  CHECK(L[4999] == 0.f && L[5000] == 0.75f && L[10000] == 0.f && e.trackEnd(0) == 10000, "comp: silence outside the sections");
  e.setCompSilenceOutside(0, false);
  e.setCompSection(0, 7000, 8000, e.takeAt(0, C)); play(L);  // a pick inside B's section splits it
  CHECK(L[6999] == 0.75f && L[7000] == 0.5f && L[7999] == 0.5f && L[8000] == 0.75f && e.comp(0)->sections.size() == 3, "comp: overlapping pick splits a section");
  e.compCrossfadeMs = 10.f; play(L);  // 10 ms fades, placed where both takes have audio
  const int fade = (int)std::llround(0.010 * SR), half = fade / 2;
  const float eq = 0.70710678f;
  // 5000: B (a loop pass) starts there, so the fade runs just after the edge.
  CHECK(L[4999] == 0.25f && std::fabs(L[5000 + fade] - 0.75f) < 1e-6f && std::fabs(L[5000 + half] - eq * (0.25f + 0.75f)) < 0.01f,
        "crossfade into a loop pass: after the edge (%f %f)", L[4999], L[5000 + half]);
  // 7000: B and C both have audio around the edge, so the fade is centred on it.
  CHECK(std::fabs(L[7000] - eq * (0.75f + 0.5f)) < 0.01f && L[7000 - half - 1] == 0.75f, "crossfade between full takes: centred (%f)", L[7000]);
  // 10000: B ends there, so the fade back to the active take runs just before the edge.
  CHECK(L[10000] == 0.25f && L[10000 - fade - 1] == 0.75f && std::fabs(L[10000 - half] - eq * (0.25f + 0.75f)) < 0.01f,
        "crossfade out of a loop pass: before the edge (%f)", L[10000 - half]);
  bool smooth = true;  // no jumps anywhere (equal-power may peak a little above the louder take between edges)
  for (int i = 4000; i < 11000; ++i) smooth = smooth && std::fabs(L[(size_t)i + 1] - L[(size_t)i]) < 0.01f;
  CHECK(smooth, "crossfades: no jumps across the whole comp");
  if (!smooth) for (int i = 4000; i < 11000; ++i) if (std::fabs(L[(size_t)i + 1] - L[(size_t)i]) >= 0.01f) std::printf("  jump at %d: %f -> %f\n", i, L[(size_t)i], L[(size_t)i + 1]);
  e.compCrossfadeMs = 0.f; play(L);
  { auto st = saveSession(e, dir + "/comp.airdaw");
    Engine b(SR); auto r = loadSession(b, dir + "/comp.airdaw");
    const Comp* cp = b.comp(0);
    bool same = st.ok && r.ok && cp && cp->sections.size() == 3 && !cp->silenceOutside && b.compCrossfadeMs.load() == 0.f;
    for (size_t i = 0; same && i < 3; ++i) same = cp->sections[i].from == e.comp(0)->sections[i].from && cp->sections[i].to == e.comp(0)->sections[i].to &&
                                                 std::filesystem::path(cp->sections[i].take->path).filename() == std::filesystem::path(e.comp(0)->sections[i].take->path).filename();
    CHECK(same, "comp survives save/load");
    b.track(0).pan = -1.f;
    RenderOptions o; o.end = songEnd(b); o.tailSeconds = 0; o.bits = 32;
    WavData w; bool ok = renderMix(b, dir + "/mix.wav", o).ok && readWav(dir + "/mix.wav", w) && w.left.size() == 20000;
    for (size_t i = 0; ok && i < w.left.size(); ++i) ok = w.left[i] == L[i];
    CHECK(ok, "export plays the comp sample for sample"); }
  e.removeTake(0, C);
  CHECK(e.comp(0)->sections.size() == 2 && e.comp(0)->sections[0].to == 7000 && e.comp(0)->sections[1].from == 8000 &&
        e.comp(0)->sections[1].take == e.takeAt(0, B), "removing a take drops its sections (B's pieces remain)");
  e.setCompSection(0, 0, 20000, nullptr);
  CHECK(e.comp(0) == nullptr, "clearing every section ends the comp");
  std::printf("comping: sample-exact sections, active take or silence outside, equal-power crossfades, splits, save/load, export\n");
}

// Mix export: sample-exact against the take, 24-bit within rounding, ranges, no click/live input, cancel.
static void testRenderMix() {
  auto dir = tmpDir();
  { WavWriter w; w.open(dir + "/src.wav", 1, (int)SR); std::vector<float> s(20000); for (size_t i = 0; i < s.size(); ++i) s[i] = sigAt((long)i);
    w.write(s.data(), s.size()); w.close(); }
  Engine e(SR); auto& t = e.track(0); t.pan = -1.f;
  e.setActiveTake(0, e.addTake(0, dir + "/src.wav", 1000));
  t.inputL = 0; t.armed = true; e.metronome().enabled = true; e.metronome().levelDb = 0;  // must not end up in the export
  CHECK(songEnd(e) == 21000, "song end %lld", (long long)songEnd(e));
  RenderOptions o; o.start = 0; o.end = songEnd(e); o.tailSeconds = 0.01; o.bits = 32; o.blockSize = 333;
  auto r = renderMix(e, dir + "/mix32.wav", o);
  WavData w; bool ok = r.ok && readWav(dir + "/mix32.wav", w) && w.channels == 2 && (int64_t)w.left.size() == 21000 + 960;
  for (size_t i = 0; ok && i < w.left.size(); ++i) {
    const float want = (i >= 1000 && i < 21000) ? sigAt((long)i - 1000) : 0.f;
    ok = w.left[i] == want && w.right[i] == 0.f;
  }
  CHECK(ok, "32-bit export must equal the take sample for sample (ok=%d frames=%zu err=%s)", (int)r.ok, w.left.size(), r.error.c_str());
  CHECK(std::fabs(r.peak - 0.5f) < 0.001f, "export peak %f", r.peak);
  o.bits = 24; r = renderMix(e, dir + "/mix24.wav", o);
  WavData w24; ok = r.ok && readWav(dir + "/mix24.wav", w24) && w24.left.size() == w.left.size();
  for (size_t i = 0; ok && i < w24.left.size(); ++i) ok = std::fabs(w24.left[i] - w.left[i]) <= 1.0f / 8388608.f;
  CHECK(ok, "24-bit export within one LSB");
  o.start = 5000; o.end = 8000; o.tailSeconds = 0; o.bits = 32; r = renderMix(e, dir + "/part.wav", o);
  WavData wp; ok = r.ok && readWav(dir + "/part.wav", wp) && wp.left.size() == 3000;
  for (size_t i = 0; ok && i < 3000; ++i) ok = wp.left[i] == sigAt(4000 + (long)i);
  CHECK(ok, "range export");
  int calls = 0; o.start = 0; o.end = songEnd(e);
  r = renderMix(e, dir + "/cancel.wav", o, [&](double) { return ++calls < 3; });
  CHECK(!r.ok && r.error == "cancelled" && !std::filesystem::exists(dir + "/cancel.wav"), "cancel removes the partial file");
  std::printf("export: 32-bit sample-exact, 24-bit within 1 LSB, ranges, no click/live input, cancel cleans up\n");
}

// Loudness (EBU Tech 3341/3342 reference cases), true peak, correlation, and the engine's master tap.
static void testLoudness() {
  auto feed = [](LoudnessMeter& m, double seconds, auto gen) {  // gen(i) -> {l, r}
    const size_t n = (size_t)(seconds * m.sampleRate()); std::vector<float> buf(2 * 4096);
    for (size_t done = 0; done < n;) {
      const size_t k = std::min<size_t>(4096, n - done);
      for (size_t i = 0; i < k; ++i) { auto [l, r] = gen(done + i); buf[2 * i] = l; buf[2 * i + 1] = r; }
      m.process(buf.data(), k); done += k;
    }
  };
  auto sine = [](double sr, double dbfs, double f = 997.0) {
    const double a = std::pow(10.0, dbfs / 20.0);
    return [=](size_t i) { const float v = (float)(a * std::sin(2 * M_PI * f * (double)i / sr)); return std::pair<float, float>{v, v}; };
  };
  { LoudnessMeter m(48000); feed(m, 20, sine(48000, -23)); auto r = m.read();  // EBU 3341 case 1
    CHECK(std::fabs(r.momentary + 23) < 0.1f && std::fabs(r.shortTerm + 23) < 0.1f && std::fabs(r.integrated + 23) < 0.1f,
          "-23 dBFS stereo 997 Hz: M %.2f S %.2f I %.2f (want -23.0)", r.momentary, r.shortTerm, r.integrated);
    CHECK(r.lra < 0.5f, "steady tone LRA %.2f", r.lra); }
  { LoudnessMeter m(96000); auto a = sine(96000, -36), b = sine(96000, -23);  // gating: -36/-23/-36 -> -23
    feed(m, 10, a); feed(m, 20, b); feed(m, 10, a); auto r = m.read();
    CHECK(std::fabs(r.integrated + 23) < 0.1f, "gated integrated %.2f (want -23.0)", r.integrated); }
  { LoudnessMeter m(48000); feed(m, 5, [](size_t i) { return std::pair<float, float>{(float)std::sin(2 * M_PI * 997.0 * (double)i / 48000), 0.f}; });
    auto r = m.read(); CHECK(std::fabs(r.integrated + 3.01f) < 0.1f, "0 dBFS sine on one channel %.2f (want -3.01)", r.integrated); }
  { LoudnessMeter m(48000); feed(m, 20, sine(48000, -20, 1000)); feed(m, 20, sine(48000, -30, 1000));  // EBU 3342 case 1
    auto r = m.read(); CHECK(std::fabs(r.lra - 10.f) < 1.f, "LRA %.2f (want 10 +- 1)", r.lra); }
  { LoudnessMeter m(48000);  // samples land at +-0.354 but the waveform peaks at 0.5
    feed(m, 1, [](size_t i) { const float v = 0.5f * (float)std::sin(2 * M_PI * (double)i / 4.0 + M_PI / 4); return std::pair<float, float>{v, v}; });
    auto r = m.read();
    CHECK(std::fabs(r.samplePeak + 9.03f) < 0.1f && std::fabs(r.truePeak + 6.02f) < 0.4f, "sample peak %.2f (want -9.03), true peak %.2f (want -6.02)", r.samplePeak, r.truePeak); }
  { LoudnessMeter m(48000); feed(m, 1, sine(48000, -12)); CHECK(m.read().correlation > 0.99f, "identical channels correlate +1");
    LoudnessMeter n(48000); auto s = sine(48000, -12); feed(n, 1, [&](size_t i) { auto p = s(i); return std::pair<float, float>{p.first, -p.second}; });
    CHECK(n.read().correlation < -0.99f, "inverted channels correlate -1");
    LoudnessMeter u(48000); uint32_t x = 1, y = 7;
    feed(u, 2, [&](size_t) { x = x * 1664525u + 1013904223u; y = y * 22695477u + 1u;
                             return std::pair<float, float>{(float)((x >> 8) / 16777216.0 - 0.5), (float)((y >> 8) / 16777216.0 - 0.5)}; });
    CHECK(std::fabs(u.read().correlation) < 0.1f, "unrelated noise correlation %.2f", u.read().correlation); }
  { Engine e(SR); e.setMasterTapEnabled(true); auto& t = e.track(0); t.inputL = 0; t.armed = true; t.pan = -1.f;
    e.metronome().enabled = true; e.metronome().levelDb = 0; e.transport().play();
    long k = 0; std::vector<float> L, R; stream2(e, k, 4000, L, R);
    std::vector<float> tap(2 * 8000); const size_t got = e.readMasterTap(tap.data(), 8000);
    bool ok = got == 4000;
    for (size_t i = 0; ok && i < got; ++i) ok = tap[2 * i] == sigAt((long)i) && tap[2 * i + 1] == 0.f;
    CHECK(ok, "master tap must carry the mix exactly (frames %zu)", got);
    CHECK(peakOf(L) > 0.9f, "the output does contain the click (peak %f)", peakOf(L)); }
  std::printf("loudness: EBU 3341/3342 cases, true peak, correlation; master tap exact and click-free\n");
}

// Reference-suite / Listen tool measurements: 31-band analyser, band correlation, stereo image, programme stats.
static void testAnalysisTools() {
  const double sr = 48000;
  auto run = [&](auto& meter, double seconds, auto gen) {
    const size_t n = (size_t)(seconds * sr); std::vector<float> buf(2 * 4096);
    for (size_t done = 0; done < n;) { const size_t k = std::min<size_t>(4096, n - done);
      for (size_t i = 0; i < k; ++i) { auto [l, r] = gen(done + i); buf[2 * i] = l; buf[2 * i + 1] = r; }
      meter.process(buf.data(), k); done += k; }
  };
  auto tone = [&](double f, double a) { return [=](size_t i) { const float v = (float)(a * std::sin(2 * M_PI * f * (double)i / sr)); return std::pair<float, float>{v, v}; }; };
  { BandAnalyzer b(sr); run(b, 2, tone(1000, 0.5));
    const int k1 = 17;  // 1 kHz
    CHECK(std::fabs(BandAnalyzer::kCentres[k1] - 1000.f) < 1 && std::fabs(b.bandDb(k1) + 6.02f) < 0.5f, "1 kHz band %.2f (want -6.0)", b.bandDb(k1));
    CHECK(b.bandDb(k1 - 1) < b.bandDb(k1) - 6.f && b.bandDb(k1 + 1) < b.bandDb(k1) - 6.f, "neighbours %.1f / %.1f", b.bandDb(k1 - 1), b.bandDb(k1 + 1));
    CHECK(b.bandDb(7) < -50.f, "100 Hz band with a 1 kHz tone: %.1f", b.bandDb(7)); }
  { StereoBandMeter m(sr);  // same lows, inverted highs
    run(m, 2, [&](size_t i) { const double t = (double)i / sr; const float lo = (float)(0.3 * std::sin(2 * M_PI * 60 * t)), hi = (float)(0.2 * std::sin(2 * M_PI * 8000 * t));
                              return std::pair<float, float>{lo + hi, lo - hi}; });
    CHECK(m.correlation(0) > 0.9f && m.correlation(3) < -0.9f, "band correlation sub %.2f high %.2f", m.correlation(0), m.correlation(3)); }
  { LoudnessMeter m(sr); run(m, 9, tone(997, 0.5)); auto r = m.read();
    CHECK(r.width < 1.f && std::fabs(r.monoLoss) < 0.05f, "identical channels: width %.1f%% mono loss %.2f", r.width, r.monoLoss);
    CHECK(std::fabs(r.crest - 3.01f) < 0.1f && std::fabs(r.dr) < 0.3f, "sine crest %.2f (3.01) DR %.2f (0)", r.crest, r.dr);
    CHECK(r.overs == 0 && m.history().size() >= 5, "no overs, history %zu", m.history().size()); }
  { LoudnessMeter m(sr); auto t = tone(997, 0.5); run(m, 1, [&](size_t i) { auto p = t(i); return std::pair<float, float>{p.first, -p.second}; });
    CHECK(m.read().monoLoss < -30.f, "inverted channels vanish in mono: %.1f", m.read().monoLoss); }
  { LoudnessMeter m(sr); uint32_t x = 3, y = 11;
    run(m, 2, [&](size_t) { x = x * 1664525u + 1013904223u; y = y * 22695477u + 1u;
                            return std::pair<float, float>{(float)((x >> 8) / 16777216.0 - 0.5), (float)((y >> 8) / 16777216.0 - 0.5)}; });
    CHECK(std::fabs(m.read().monoLoss + 3.f) < 0.5f, "unrelated channels lose ~3 dB in mono: %.2f", m.read().monoLoss); }
  { LoudnessMeter m(sr); run(m, 1, tone(997, 1.2)); CHECK(m.read().overs > 0, "overs counted for a hot signal"); }
  std::printf("analysis tools: 31-band RTA, band correlation, width / mono loss, crest, DR, overs, history\n");
}

// Monitor section and reference A/B: only the speakers change; taps, takes and exports never do.
static void testMonitor() {
  auto rig = [](Engine& e) {  // track 1 hard left = input 1 (sigAt), track 2 hard right = input 2 (sig2At)
    e.track(0).inputL = 0; e.track(0).armed = true; e.track(0).pan = -1.f;
    e.track(1).inputL = 1; e.track(1).armed = true; e.track(1).pan = 1.f;
    e.setMasterTapEnabled(true);
  };
  struct Case { const char* name; int solo; bool mono, pol, dim; float (*l)(float, float); float (*r)(float, float); };
  const Case cases[] = {
      {"stereo", Monitor::Stereo, false, false, false, [](float a, float) { return a; }, [](float, float b) { return b; }},
      {"L", Monitor::Left, false, false, false, [](float a, float) { return a; }, [](float a, float) { return a; }},
      {"R", Monitor::Right, false, false, false, [](float, float b) { return b; }, [](float, float b) { return b; }},
      {"Mid", Monitor::Mid, false, false, false, [](float a, float b) { return 0.5f * (a + b); }, [](float a, float b) { return 0.5f * (a + b); }},
      {"Side", Monitor::Side, false, false, false, [](float a, float b) { return 0.5f * (a - b); }, [](float a, float b) { return 0.5f * (a - b); }},
      {"Mono", Monitor::Stereo, true, false, false, [](float a, float b) { return 0.5f * (a + b); }, [](float a, float b) { return 0.5f * (a + b); }},
      {"Pol", Monitor::Stereo, false, true, false, [](float a, float) { return a; }, [](float, float b) { return -b; }},
      {"Dim", Monitor::Stereo, false, false, true, [](float a, float) { return 0.1f * a; }, [](float, float b) { return 0.1f * b; }},
  };
  for (auto& cs : cases) {
    Engine e(SR); rig(e);
    auto& m = e.monitor(); m.solo = cs.solo; m.mono = cs.mono; m.polarity = cs.pol; m.dim = cs.dim;
    long k = 0; std::vector<float> L, R; stream2(e, k, 2000, L, R);
    std::vector<float> tap(4000); const size_t got = e.readMasterTap(tap.data(), 2000);
    bool ok = got == 2000, tapOk = ok;
    for (size_t i = 0; i < 2000 && ok; ++i) {
      const float a = sigAt((long)i), b = sig2At((long)i);
      ok = std::fabs(L[i] - cs.l(a, b)) < 1e-5f && std::fabs(R[i] - cs.r(a, b)) < 1e-5f;
    }
    for (size_t i = 0; i < got && tapOk; ++i) tapOk = std::fabs(tap[2 * i] - sigAt((long)i)) < 1e-6f && std::fabs(tap[2 * i + 1] - sig2At((long)i)) < 1e-6f;
    CHECK(ok, "monitor %s: speakers wrong", cs.name);
    CHECK(tapOk, "monitor %s: the master tap must stay the plain mix", cs.name);
  }
  { Engine e(SR); auto dir = tmpDir(); rig(e); e.monitor().mono = true; e.monitor().dim = true;  // recording unaffected
    long k = 0; std::vector<float> L, R; e.startRecording(dir); stream2(e, k, 3000, L, R); e.transport().stop(); stream2(e, k, 64, L, R); e.flushRecording();
    auto f = e.pollFinishedTakes(); bool ok = !f.empty();
    for (auto& x : f) if (x.track == 1) { WavData w; readWav(x.path, w); for (size_t i = 0; ok && i < w.left.size(); ++i) ok = w.left[i] == sig2At((long)i); }
    CHECK(ok, "takes must not contain the monitor section"); }
  { Engine e(SR); rig(e);  // reference A/B on its own transport
    auto ref = std::make_unique<Reference>(); for (int i = 0; i < 5000; ++i) { ref->l.push_back(0.001f * (float)(i % 500)); ref->r.push_back(-0.001f * (float)(i % 500)); }
    e.setReference(std::move(ref));
    auto& m = e.monitor(); m.listenB = true; m.refPlaying = true;
    long k = 0; std::vector<float> L, R; stream2(e, k, 1000, L, R);
    bool ok = true; for (size_t i = 0; i < 1000 && ok; ++i) ok = L[i] == 0.001f * (float)(i % 500) && R[i] == -0.001f * (float)(i % 500);
    CHECK(ok && m.refPos.load() == 1000 && e.transport().pos.load() == 0, "B plays the reference on its own transport (refPos %lld)", (long long)m.refPos.load());
    std::vector<float> heard(2000), mix(2000);
    const size_t hg = e.readHeardTap(heard.data(), 1000), mg = e.readMasterTap(mix.data(), 1000);
    CHECK(hg == 1000 && heard[2 * 700] == L[700] && mg == 1000 && std::fabs(mix[2 * 700] - sigAt(700)) < 1e-6f, "heard tap = reference, master tap = mix");
    m.refGainDb = -6.0206f; L.clear(); R.clear(); stream2(e, k, 128, L, R); L.clear(); R.clear(); stream2(e, k, 64, L, R);  // after the ramp
    const long p0 = (long)m.refPos.load() - 64;
    CHECK(std::fabs(L[10] - 0.5f * 0.001f * (float)((p0 + 10) % 500)) < 1e-5f, "level-match gain applied");
    m.refSeek = 4990; L.clear(); R.clear(); stream2(e, k, 64, L, R);
    CHECK(!m.refPlaying.load() && m.refPos.load() == 5000 && L[20] == 0.f, "reference stops at its end");
    m.listenB = false; m.refSeek = 100; m.refPlaying = true; L.clear(); R.clear(); stream2(e, k, 64, L, R);
    CHECK(std::fabs(L[5] - sigAt(k - 64 + 5)) < 1e-6f && m.refPos.load() == 164, "on A you hear the mix; the reference keeps its own time"); }
  { auto dir = tmpDir();  // exports ignore the monitor section
    { WavWriter w; w.open(dir + "/s.wav", 1, (int)SR); std::vector<float> s(4000); for (size_t i = 0; i < s.size(); ++i) s[i] = sigAt((long)i); w.write(s.data(), s.size()); w.close(); }
    Engine e(SR); e.track(0).pan = -1.f; e.setActiveTake(0, e.addTake(0, dir + "/s.wav", 0));
    e.monitor().mono = true; e.monitor().dim = true; e.monitor().solo = Monitor::Side;
    RenderOptions o; o.end = 4000; o.tailSeconds = 0; o.bits = 32; auto r = renderMix(e, dir + "/mix.wav", o);
    WavData w; bool ok = r.ok && readWav(dir + "/mix.wav", w) && w.left.size() == 4000;
    for (size_t i = 0; ok && i < 4000; ++i) ok = w.left[i] == sigAt((long)i) && w.right[i] == 0.f;
    CHECK(ok, "exports must not contain the monitor section"); }
  std::printf("monitor: L/R/Mid/Side/Mono/Pol/Dim on the speakers only; reference A/B with own transport, gain, end; taps, takes, exports clean\n");
}

// Airwindows library: the built-in table, and AirwindowsFX.dll (same code) loaded and used instead.
static void testFxLibrary() {
  const AwlApi& b = builtinFxLibrary();
  CHECK(b.apiVersion == kFxLibApi && b.count() > 400 && std::string(b.buildId).size() > 4, "built-in library: %d effects, build '%s'", b.count(), b.buildId);
#if defined(AIRDAW_FXLIB_PATH)
#ifdef _WIN32
  HMODULE h = LoadLibraryA(AIRDAW_FXLIB_PATH);
  CHECK(h != nullptr, "load %s", AIRDAW_FXLIB_PATH); if (!h) return;
  auto entry = reinterpret_cast<const AwlApi* (*)()>(GetProcAddress(h, kFxLibEntryPoint));
#else
  void* h = dlopen(AIRDAW_FXLIB_PATH, RTLD_NOW | RTLD_LOCAL);
  CHECK(h != nullptr, "load %s (%s)", AIRDAW_FXLIB_PATH, h ? "" : dlerror()); if (!h) return;
  auto entry = reinterpret_cast<const AwlApi* (*)()>(dlsym(h, kFxLibEntryPoint));
#endif
  const AwlApi* d = entry ? entry() : nullptr;
  CHECK(d && d != &b && d->apiVersion == kFxLibApi && d->count() == b.count() && std::string(d->buildId) == b.buildId,
        "the DLL has the same build and effects (%d)", d ? d->count() : -1);
  if (!d) return;
  auto indexOf = [](const AwlApi& a, const char* n) { for (int i = 0; i < a.count(); ++i) if (std::string(a.name(i)) == n) return i; return -1; };
  bool same = true;
  for (const char* name : {"ToTape8", "Console7Channel", "Galactic3", "Pressure5"}) {
    std::vector<float> out[2];
    int k = 0;
    for (const AwlApi* a : {&b, d}) {
      a->seedRandom(77);  // each module has its own rand() (dither seeds)
      void* fx = a->create(indexOf(*a, name), (float)SR);
      for (int p = 0; p < 2; ++p) a->setParam(fx, p, 0.7f);
      std::vector<float> l(4096), r(4096);
      for (int i = 0; i < 4096; ++i) { l[(size_t)i] = sigAt(i); r[(size_t)i] = sig2At(i); }
      for (int i = 0; i < 4096; i += 512) { float* io[2] = {l.data() + i, r.data() + i}; a->process(fx, io, io, 512); }
      char disp[64] = {0}; a->paramDisplay(fx, 0, disp);
      a->destroy(fx);
      out[k++] = l;
    }
    for (size_t i = 0; same && i < out[0].size(); ++i) same = out[0][i] == out[1][i];
    CHECK(same, "%s: the DLL must process exactly like the built-in copy", name);
  }
  AwlApi wrong = *d; wrong.apiVersion = kFxLibApi + 1;
  CHECK(!useFxLibrary(nullptr) && !useFxLibrary(&wrong) && !fxLibraryLoaded(), "a missing library or another API version is refused");
  CHECK(useFxLibrary(d) && fxLibraryLoaded() && &activeFxLibrary() == d, "the DLL becomes the active library");
  { Engine e(SR); e.track(0).inputL = 0; e.track(0).armed = true; e.track(0).pan = -1.f;
    CHECK(e.setInsert(0, 0, "ToTape8") && effectExists("Galactic3") && !effectDocumentation("ToTape8").empty() && listEffects().size() == (size_t)d->count(),
          "effects, picker list and write-ups come from the DLL");
    long kk = 0; std::vector<float> L, R; stream2(e, kk, 2048, L, R);
    CHECK(peakOf(L) > 0.01f, "an insert from the DLL processes audio (peak %f)", peakOf(L)); }
  std::printf("fx library: built-in %s (%d effects); AirwindowsFX.dll loads, matches bit for bit, becomes active\n", b.buildId, b.count());
#else
  std::printf("fx library: built-in %s (%d effects)\n", b.buildId, b.count());
#endif
}

// Insert reordering: same instances, new order, each insert processed exactly once per block.
struct Affine : InsertProcessor {
  float a, b; std::string nm; std::vector<FxParamInfo> ps; long calls = 0;
  Affine(float a_, float b_, std::string n) : a(a_), b(b_), nm(std::move(n)) {}
  const std::string& name() const override { return nm; }
  int numParams() const override { return 0; } const std::vector<FxParamInfo>& params() const override { return ps; }
  void setParam(int, float) override {} float getParam(int) const override { return 0; }
  bool byp = false;
  std::string paramDisplay(int) override { return {}; } void setBypass(bool b) override { byp = b; } bool bypassed() const override { return byp; }
  void process(float* l, float* r, int n) override { ++calls; for (int i = 0; i < n; ++i) { l[i] = l[i] * a + b; r[i] = r[i] * a + b; } }
};
// Channel polarity (tracks and buses), reference tap, reference synced to the song, the meter slot on B.
static void testPolarityAndReference() {
  { Engine e(SR); auto dir = tmpDir(); auto& t = e.track(0); t.inputL = 0; t.armed = true; t.pan = -1.f; t.polarity = true;
    long k = 0; std::vector<float> L, R; e.startRecording(dir); stream2(e, k, 3000, L, R); e.transport().stop(); stream2(e, k, 64, L, R); e.flushRecording();
    bool ok = true; for (size_t i = 64; ok && i < 3000; ++i) ok = std::fabs(L[i] + sigAt((long)i)) < 1e-6f;
    CHECK(ok, "track polarity must flip the signal");
    auto f = e.pollFinishedTakes(); bool rec = f.size() == 1;
    if (rec) { WavData w; readWav(f[0].path, w); for (size_t i = 0; rec && i < w.left.size(); ++i) rec = w.left[i] == sigAt((long)i); }
    CHECK(rec, "polarity must not reach the recorded take");
    t.polarity = false; e.track(0).route = (int)Route::Bus1; e.bus(0).polarity = true; L.clear(); R.clear(); stream2(e, k, 256, L, R);
    CHECK(std::fabs(L[200] + sigAt(k - 256 + 200)) < 1e-6f, "bus polarity must flip the bus");
    e.appData = "{\"reference\": \"C:\\\\Mix refs\\\\Beer mix2.wav\", \"midi\": [{\"target\": \"fx.0.1.2\", \"num\": 21}]}";
    CHECK(saveSession(e, dir + "/p.airdaw").ok, "save polarity");
    Engine b(SR); CHECK(loadSession(b, dir + "/p.airdaw").ok && b.bus(0).polarity.load() && !b.track(0).polarity.load(), "polarity survives save/load");
    CHECK(b.appData.find("C:\\\\Mix refs\\\\Beer mix2.wav") != std::string::npos && b.appData.find("fx.0.1.2") != std::string::npos,
          "app data survives save/load: %s", b.appData.c_str());
    auto blank = std::make_unique<Engine>(SR); auto c = std::make_unique<Engine>(SR); c->appData = "x";
    CHECK(saveSession(*blank, dir + "/blank.airdaw").ok && loadSession(*c, dir + "/blank.airdaw").ok && c->appData.find('{') == 0,
          "a new session has empty app data {}: '%s'", c->appData.c_str()); }

  auto makeRef = [] { auto r = std::make_unique<Reference>(); for (int i = 0; i < 20000; ++i) { r->l.push_back(0.0001f * (float)(i % 3000)); r->r.push_back(-0.0001f * (float)(i % 3000)); } return r; };
  auto refL = [](long p) { return 0.0001f * (float)(p % 3000); };
  { Engine e(SR); e.setMasterTapEnabled(true); e.track(0).inputL = 0; e.track(0).armed = true; e.track(0).pan = -1.f;
    e.setReference(makeRef()); auto& m = e.monitor(); m.refGainDb = -12.f;
    m.refSeek = 500; m.refPlaying = true;  // on A: the reference tap carries the raw reference while the mix is heard
    long k = 0; std::vector<float> L, R; stream2(e, k, 1000, L, R);
    std::vector<float> rt(4000); const size_t got = e.readRefTap(rt.data(), 2000);
    bool ok = got == 1000; for (size_t i = 0; ok && i < got; ++i) ok = rt[2 * i] == refL(500 + (long)i) && rt[2 * i + 1] == -refL(500 + (long)i);
    CHECK(ok && std::fabs(L[100] - sigAt(100)) < 1e-6f, "reference tap = raw reference while A plays the mix (frames %zu)", got);
    m.refPlaying = false; L.clear(); R.clear(); stream2(e, k, 256, L, R);
    CHECK(e.readRefTap(rt.data(), 2000) == 0, "nothing on the reference tap while it is stopped"); }
  { Engine e(SR); e.setReference(makeRef()); auto& m = e.monitor(); m.refSync = true; m.listenB = true;
    auto& t = e.transport(); t.seek(7000);
    long k = 0; std::vector<float> L, R; stream2(e, k, 128, L, R);
    CHECK(peakOf(L) == 0.f && !m.refPlaying.load(), "sync: stopped song = stopped reference");
    t.play(); L.clear(); R.clear(); stream2(e, k, 1000, L, R);
    bool ok = true; for (size_t i = 0; ok && i < 1000; ++i) ok = L[i] == refL(7000 + (long)i) && R[i] == -refL(7000 + (long)i);
    CHECK(ok && m.refPlaying.load() && m.refPos.load() == 8000, "sync: the reference plays at the song position (refPos %lld)", (long long)m.refPos.load());
    t.seek(19990); L.clear(); R.clear(); stream2(e, k, 64, L, R);
    CHECK(L[5] == refL(19995) && L[20] == 0.f && m.refPlaying.load(), "sync: past the reference's end is silence, the song keeps going");
    m.refSeek = 3; t.seek(100); L.clear(); R.clear(); stream2(e, k, 64, L, R);
    CHECK(L[0] == refL(100), "sync: song seeks move the reference; its own seek is ignored");
    t.stop(); L.clear(); R.clear(); stream2(e, k, 64, L, R);
    CHECK(peakOf(L) == 0.f && !m.refPlaying.load(), "sync: stopping the song stops the reference"); }
  { struct Probe : Affine { float seen = 0; Probe() : Affine(1.f, 0.f, "probe") {}
      void process(float* l, float* r, int n) override { seen = l[n - 1]; Affine::process(l, r, n); } };
    Engine e(SR); e.setMasterTapEnabled(true); e.track(0).inputL = 0; e.track(0).armed = true; e.track(0).pan = -1.f;
    auto pr = std::make_unique<Probe>(); Probe* probe = pr.get(); e.setInsertProcessor(200, 7, std::move(pr));
    auto dbl = std::make_unique<Affine>(2.f, 0.f, "x2"); e.setInsertProcessor(200, 0, std::move(dbl));
    e.setReference(makeRef()); auto& m = e.monitor(); m.listenSlot = 7; m.refSeek = 0; m.refPlaying = true;
    long k = 0; std::vector<float> L, R; stream2(e, k, 640, L, R);
    CHECK(std::fabs(probe->seen - 2.f * sigAt(k - 1)) < 1e-6f, "on A the meter slot measures the mix");
    m.listenB = true; L.clear(); R.clear(); stream2(e, k, 640, L, R);
    const long rp = (long)m.refPos.load() - 1;
    CHECK(probe->seen == refL(rp) && L.back() == refL(rp), "on B the meter slot measures the reference (and only it)");
    std::vector<float> mix(2 * 4000); const size_t mg = e.readMasterTap(mix.data(), 4000);
    CHECK(mg == 1280 && std::fabs(mix[2 * (mg - 1)] - 2.f * sigAt(k - 1)) < 1e-6f, "the master tap stays the mix through the rest of the chain on B"); }
  { struct Probe : Affine { float seen = 0; Probe() : Affine(1.f, 0.f, "probe") {}
      void process(float* l, float* r, int n) override { seen = l[n - 1]; Affine::process(l, r, n); } };
    Engine e(SR); e.track(0).inputL = 0; e.track(0).armed = true; e.track(0).pan = -1.f;
    auto pr = std::make_unique<Probe>(); Probe* probe = pr.get(); e.setInsertProcessor(200, kMaxInserts - 1, std::move(pr));
    e.setInsertProcessor(200, 0, std::make_unique<Affine>(2.f, 0.f, "x2"));
    e.monitor().listenSlot = kMaxInserts - 1; e.master().gainDb = -6.0206f; e.master().chainMix = 1.f;
    long k = 0; std::vector<float> L, R; stream2(e, k, 2000, L, R);
    CHECK(std::fabs(probe->seen - sigAt(k - 1)) < 1e-4f, "the meter measures after the master fader (%f vs %f)", probe->seen, sigAt(k - 1));
    e.master().chainMix = 0.f; L.clear(); R.clear(); stream2(e, k, 2000, L, R);
    CHECK(std::fabs(probe->seen - 0.5f * sigAt(k - 1)) < 1e-4f, "the master chain's wet / dry leaves the meter out of the chain"); }
  std::printf("polarity: tracks and buses flip, takes stay dry, saved; reference tap, song sync, meter slot follows A/B\n");
}

// Insert chain: wet / dry over the whole chain, parallel groups (averaged), bypassed inserts leave a group, saved.
static void testChainMixAndParallel() {
  Engine e(SR); auto& t = e.track(0); t.inputL = 0; t.armed = true; t.pan = -1.f;
  auto A = std::make_unique<Affine>(2.f, 0.f, "A"), B = std::make_unique<Affine>(0.5f, 0.f, "B"), C = std::make_unique<Affine>(1.f, 0.1f, "C");
  Affine *pa = A.get(), *pb = B.get(), *pc = C.get();
  e.setInsertProcessor(0, 0, std::move(A)); e.setInsertProcessor(0, 1, std::move(B)); e.setInsertProcessor(0, 2, std::move(C));
  std::vector<float> in(N, 0.25f), l(N), r(N); const float* ip[1] = {in.data()}; float* op[2] = {l.data(), r.data()};
  auto run = [&](int blocks) { for (int i = 0; i < blocks; ++i) e.process(ip, 1, op, 2, N); return l[N - 1]; };
  const float x = 0.25f;
  CHECK(std::fabs(run(4) - ((x * 2.f * 0.5f) + 0.1f)) < 1e-6f, "series A, B, C");
  pb->setParallel(true);
  CHECK(std::fabs(run(4) - ((x * 2.f + x * 0.5f) / 2.f + 0.1f)) < 1e-6f, "A and B in parallel (averaged), then C");
  pc->setParallel(true);
  CHECK(std::fabs(run(4) - (x * 2.f + x * 0.5f + (x + 0.1f)) / 3.f) < 1e-6f, "A, B and C in parallel");
  pb->byp = true;
  CHECK(std::fabs(run(4) - (x * 2.f + (x + 0.1f)) / 2.f) < 1e-6f, "a bypassed insert leaves its group");
  pb->byp = false; pb->setParallel(false); pc->setParallel(false);
  t.chainMix = 0.25f; run(2);
  CHECK(std::fabs(run(2) - (x + ((x * 2.f * 0.5f + 0.1f) - x) * 0.25f)) < 1e-6f, "chain wet / dry 25%");
  t.chainMix = 0.f; run(2);
  CHECK(std::fabs(run(2) - x) < 1e-6f, "chain fully dry = the signal before the chain");
  { std::vector<float> L2; t.chainMix = 1.f; float prev = run(1); bool smooth = true;
    t.chainMix = 0.f; e.process(ip, 1, op, 2, N);
    for (int i = 1; i < N; ++i) smooth &= std::fabs(l[(size_t)i] - l[(size_t)i - 1]) < 0.01f;
    CHECK(smooth && std::fabs(l[0] - prev) < 0.01f, "the wet / dry ramps (no click)"); }
  // saved with the session (real Airwindows inserts)
  auto dir = tmpDir(); Engine a(SR);
  a.setInsert(3, 0, "ToTape8"); a.setInsert(3, 1, "Density2"); a.insertAt(3, 1)->setParallel(true); a.track(3).chainMix = 0.4f;
  CHECK(saveSession(a, dir + "/chain.airdaw").ok, "chain save");
  Engine b(SR); CHECK(loadSession(b, dir + "/chain.airdaw").ok, "chain load");
  CHECK(b.insertAt(3, 1) && b.insertAt(3, 1)->parallel() && !b.insertAt(3, 0)->parallel() && std::fabs(b.track(3).chainMix.load() - 0.4f) < 1e-6f,
        "parallel flags and chain wet / dry round trip");
  (void)pa;
  std::printf("insert chain: wet / dry (ramped), parallel groups averaged, bypass leaves a group, saved; meter after the master fader\n");
}

static void testInsertReorder() {
  Engine e(SR); auto& t = e.track(0); t.inputL = 0; t.armed = true; t.pan = -1.f;
  auto A = std::make_unique<Affine>(2.f, 0.f, "A"), B = std::make_unique<Affine>(1.f, 0.1f, "B"), C = std::make_unique<Affine>(0.5f, 0.f, "C");
  Affine *pa = A.get(), *pb = B.get(), *pc = C.get();
  e.setInsertProcessor(0, 0, std::move(A)); e.setInsertProcessor(0, 1, std::move(B)); e.setInsertProcessor(0, 3, std::move(C));
  std::vector<float> in(N, 0.25f), l(N), r(N); const float* ip[1] = {in.data()}; float* op[2] = {l.data(), r.data()};
  auto run = [&](int blocks) { for (int i = 0; i < blocks; ++i) e.process(ip, 1, op, 2, N); return l[N - 1]; };
  float y = run(4);
  CHECK(std::fabs(y - ((0.25f * 2.f + 0.1f) * 0.5f)) < 1e-6f, "chain A,B,-,C gives %f", y);
  CHECK(e.moveInsert(0, 0, 3), "move A to the end");
  CHECK(e.insertAt(0, 0) == pb && e.insertAt(0, 1) == nullptr && e.insertAt(0, 2) == pc && e.insertAt(0, 3) == pa, "UI view after move");
  const long ca = pa->calls, cb = pb->calls, cc = pc->calls;
  y = run(10);
  CHECK(std::fabs(y - (0.25f + 0.1f) * 0.5f * 2.f) < 1e-6f, "chain B,-,C,A gives %f", y);
  CHECK(pa->calls - ca == 10 && pb->calls - cb == 10 && pc->calls - cc == 10, "each insert must run exactly once per block (A %ld B %ld C %ld)",
        pa->calls - ca, pb->calls - cb, pc->calls - cc);
  CHECK(e.moveInsert(0, 3, 0) && e.insertAt(0, 0) == pa && e.insertAt(0, 1) == pb, "move back to the front");
  CHECK(!e.moveInsert(0, 2, 0), "moving an empty slot is refused");
  run(2); e.setInsert(0, 0, ""); run(2); e.collectGarbage();  // replacing after a reorder still frees the right instance
  CHECK(e.insertAt(0, 0) == nullptr && e.insertAt(0, 1) == pb, "remove after reorder");
  std::printf("insert reorder: same instances, new order, each insert runs once per block\n");
}

// Project folders with spaces and non-ASCII letters (the "My Song1" overdub bug: the space-to-underscore
// rule was applied to the whole path, so takes went to a folder that did not exist and were silently lost).
static void testRecordingPaths() {
  const std::string proj = tmpDir() + "/My Song 1 Caf\xc3\xa9", audio = proj + "/audio";
  std::filesystem::create_directories(std::filesystem::u8path(audio));
  Engine e(SR); auto& t = e.track(1); t.inputL = 0; t.armed = true; t.name = "Lead Vox: take/1?";
  long k = 0; e.startRecording(audio); stream(e, k, 3000); e.transport().stop(); stream(e, k, 64); e.flushRecording();
  auto f = e.pollFinishedTakes(); auto errs = e.pollRecordingErrors();
  CHECK(f.size() == 1 && errs.empty(), "take in a folder with spaces/accents: takes=%zu errors=%zu %s", f.size(), errs.size(), errs.empty() ? "" : errs[0].c_str());
  if (f.size() != 1) return;
  const auto file = std::filesystem::u8path(f[0].path);
  CHECK(std::filesystem::exists(file) && file.parent_path() == std::filesystem::u8path(audio), "take must be in the project's own audio folder: %s", f[0].path.c_str());
  CHECK(file.filename().u8string() == "Lead_Vox__take_1_take001.wav", "file-safe take name, got %s", file.filename().u8string().c_str());
  e.setActiveTake(1, e.addTake(1, f[0].path, f[0].start));
  CHECK(e.numTakes(1) == 1, "take with a non-ASCII path must load");
  CHECK(saveSession(e, proj + "/My Song 1 Caf\xc3\xa9.airdaw").ok, "save into non-ASCII folder");
  Engine b(SR); auto r = loadSession(b, proj + "/My Song 1 Caf\xc3\xa9.airdaw");
  CHECK(r.ok && r.warnings.empty() && b.numTakes(1) == 1 && b.takeAt(1, 0)->l.size() == 3000, "reload from non-ASCII folder (warnings=%zu)", r.warnings.size());
  // A folder that does not exist: the take is lost, but it must be reported, not silent.
  Engine c(SR); c.track(0).inputL = 0; c.track(0).armed = true;
  long k2 = 0; c.startRecording(proj + "/no such folder"); stream(c, k2, 1000); c.transport().stop(); stream(c, k2, 64); c.flushRecording();
  CHECK(c.pollFinishedTakes().empty() && c.pollRecordingErrors().size() == 1, "an unwritable take must be reported");
  std::printf("recording paths: spaces, accents and odd track names work; unwritable takes are reported\n");
}

// Loading a session (or New) replaces the take list instead of appending to it, so takes never leak
// from one project into the next. Moved take files keep working via setTakePath.
static void testTakeLists() {
  auto dir = tmpDir();
  Engine e(SR); e.track(0).inputL = 0; e.track(0).armed = true;
  long k = 0; e.startRecording(dir); stream(e, k, 5000); e.transport().stop(); stream(e, k, 100); e.flushRecording();
  auto f = e.pollFinishedTakes(); CHECK(f.size() == 1, "take lists: recorded %zu takes", f.size());
  if (f.size() != 1) return;
  e.track(0).armed = false;
  CHECK(e.addTake(0, f[0].path, f[0].start) == 0, "first take index"); e.setActiveTake(0, 0);
  const Take* first = e.takeAt(0, 0);
  CHECK(saveSession(e, dir + "/a.airdaw").ok, "save a");
  { Engine blank(SR); CHECK(saveSession(blank, dir + "/blank.airdaw").ok, "save blank"); }
  CHECK(loadSession(e, dir + "/blank.airdaw").ok, "load blank");
  CHECK(e.numTakes(0) == 0 && e.track(0).take.load() == nullptr, "new session must start with no takes (numTakes=%d)", e.numTakes(0));
  CHECK(first->l.size() == 5000, "earlier take must stay in memory after the list is cleared");
  CHECK(loadSession(e, dir + "/a.airdaw").ok && loadSession(e, dir + "/a.airdaw").ok, "load a twice");
  CHECK(e.numTakes(0) == 1 && e.track(0).take.load() == e.takeAt(0, 0), "reloading must not duplicate takes (numTakes=%d)", e.numTakes(0));
  e.transport().seek(0); e.transport().play(); e.track(0).pan = -1.f;
  long k2 = 0; auto out = stream(e, k2, 5000); e.transport().stop();
  bool pb = true; for (size_t i = 0; pb && i < out.size(); ++i) pb = std::fabs(out[i] - sigAt((long)i)) < 1e-6f;
  CHECK(pb, "take plays back after reload");
  // Move the file (as Save As does) and point the take at it: the next save must reference the new place.
  auto moved = dir + "/audio_moved.wav"; std::filesystem::rename(f[0].path, moved);
  e.setTakePath(0, 0, moved); CHECK(saveSession(e, dir + "/b.airdaw").ok, "save b");
  Engine e2(SR); auto r = loadSession(e2, dir + "/b.airdaw");
  CHECK(r.ok && r.warnings.empty() && e2.numTakes(0) == 1 && e2.takeAt(0, 0)->l.size() == 5000, "moved take reloads (warnings=%zu)", r.warnings.size());
  std::printf("take lists: replaced on load/new, no duplicates, playback after reload, moved files follow\n");
  // Duplicating a track: one channel to JSON and onto another track (settings, insert and its knobs, takes).
  e.setInsert(0, 0, "ToTape8"); e.track(0).trimDb = 3.f; e.track(0).inputL = 0; e.track(0).inputR = 1; e.track(0).inputMix = true;
  if (auto* fx = e.insertAt(0, 0)) fx->setParam(0, 0.25f);
  auto dr = channelFromJson(e, 5, channelToJson(e, 0));
  CHECK(dr.ok && e.numTakes(5) == 1 && e.takeAt(5, 0)->l.size() == 5000 && e.track(5).take.load() == e.takeAt(5, 0), "duplicate: takes");
  CHECK(e.insertAt(5, 0) && std::fabs(e.insertAt(5, 0)->getParam(0) - 0.25f) < 1e-6f, "duplicate: insert and its settings");
  CHECK(e.track(5).trimDb.load() == 3.f && e.track(5).inputMix.load() && e.track(5).inputR.load() == 1, "duplicate: settings");
  CHECK(e.numTakes(0) == 1 && e.insertAt(0, 0), "duplicate: the original is untouched");
  std::printf("duplicate track: settings, inserts with their knobs, takes\n");
}

// Undo / redo states: only what differs is put back; an untouched plugin keeps running (same instance).
static void testUndoState() {
  Engine e(SR);
  e.setInsert(0, 0, "ToTape8"); e.setInsert(0, 1, "ToTape8"); e.track(0).gainDb = -3.f; e.track(2).name = "Bass";
  auto* keepFx = e.insertAt(0, 1);
  const float p0 = e.insertAt(0, 0)->getParam(0);
  const auto s0 = undoState(e);
  e.track(0).gainDb = -10.f; e.insertAt(0, 0)->setParam(0, p0 < 0.5f ? 0.9f : 0.1f); e.setInsert(1, 0, "ToTape8");
  e.track(2).name = "Vox"; e.setTempoMap({{5, 140.f, 4}}); e.transport().loopIn = 1000; e.transport().loopOut = 5000;
  const auto s1 = undoState(e);
  CHECK(s1 != s0, "undo: an edit changes the state");
  e.transport().seek(12345); e.track(3).armed = true;
  CHECK(undoState(e) == s1, "undo: the playhead and arming are not edits");
  e.track(3).armed = false;
  std::vector<std::string> warn;
  auto what = applyUndoState(e, s0, s1, warn);
  CHECK(warn.empty() && !what.empty(), "undo: applied (warnings=%zu)", warn.size());
  CHECK(e.track(0).gainDb.load() == -3.f && e.track(2).name == "Bass" && e.tempoMap() == nullptr && e.insertAt(1, 0) == nullptr,
        "undo: fader, name, tempo map, added insert put back");
  CHECK(std::fabs(e.insertAt(0, 0)->getParam(0) - p0) < 1e-6f, "undo: a plugin knob put back");
  CHECK(e.insertAt(0, 1) == keepFx, "undo: an untouched plugin keeps running");
  CHECK(e.transport().loopOut.load() == 0, "undo: loop region put back");
  CHECK(undoState(e) == s0, "undo: the state is the earlier one");
  applyUndoState(e, s1, s0, warn);
  CHECK(undoState(e) == s1 && e.insertAt(1, 0) != nullptr && e.track(0).gainDb.load() == -10.f, "redo: the edit is back");
  std::printf("undo state: playhead / arm ignored, only differences applied, untouched plugins kept, redo\n");
}

// A mono track fed by two inputs ("In 1+2"): their average; the flag off, the first input only.
// Export sample-rate conversion: a 1 kHz tone keeps its level and pitch, a 30 kHz tone (above the new Nyquist) is
// removed instead of folding back, lengths follow the duration, and fed in odd blocks it matches one block.
static void testResampler() {
  auto tone = [](double hz, double sr, int n) { std::vector<float> v((size_t)n * 2);
    for (int i = 0; i < n; ++i) v[(size_t)(2 * i)] = v[(size_t)(2 * i + 1)] = (float)(0.5 * std::sin(2.0 * 3.14159265358979 * hz * i / sr)); return v; };
  auto run = [](const std::vector<float>& in, double a, double b, size_t block) {
    airdaw::Resampler r(a, b, 2); std::vector<float> out;
    for (size_t i = 0; i < in.size() / 2; i += block) r.process(in.data() + 2 * i, std::min(block, in.size() / 2 - i), out);
    r.finish(out); return out; };
  const int n = 96000;
  auto lo = run(tone(1000.0, 96000.0, n), 96000.0, 44100.0, 4096);
  CHECK(lo.size() == 2 * 44100, "resample: 1 s at 96 kHz gives 1 s at 44.1 kHz (%zu frames)", lo.size() / 2);
  double pk = 0, cross = 0;  // level and zero crossings in the middle (away from the edges)
  for (size_t i = 4410; i < 39690; ++i) { pk = std::max(pk, (double)std::fabs(lo[2 * i])); if ((lo[2 * i] < 0) != (lo[2 * i + 2] < 0)) ++cross; }
  CHECK(std::fabs(pk - 0.5) < 0.005, "resample: 1 kHz level kept (peak %.4f)", pk);
  CHECK(std::fabs(cross / 0.8 - 2000.0) < 4.0, "resample: 1 kHz pitch kept (%.0f crossings/s)", cross / 0.8);
  auto hi = run(tone(30000.0, 96000.0, n), 96000.0, 44100.0, 1000);
  double e = 0; for (size_t i = 4410; i < 39690; ++i) e = std::max(e, (double)std::fabs(hi[2 * i]));
  CHECK(20.0 * std::log10(e / 0.5 + 1e-12) < -80.0, "resample: 30 kHz removed, no aliasing (%.1f dB)", 20.0 * std::log10(e / 0.5 + 1e-12));
  auto one = run(tone(1000.0, 96000.0, n), 96000.0, 44100.0, (size_t)n), odd = run(tone(1000.0, 96000.0, n), 96000.0, 44100.0, 777);
  CHECK(one == odd, "resample: block size does not change the result");
  auto up = run(tone(1000.0, 44100.0, 44100), 44100.0, 48000.0, 512);
  pk = 0; for (size_t i = 4800; i < 43200; ++i) pk = std::max(pk, (double)std::fabs(up[2 * i]));
  CHECK(up.size() == 2 * 48000 && std::fabs(pk - 0.5) < 0.005, "resample: 44.1 to 48 kHz (peak %.4f)", pk);
  std::printf("resampler: 96 kHz to 44.1 kHz keeps 1 kHz, removes 30 kHz (%.0f dB); 44.1 to 48 kHz\n", 20.0 * std::log10(e / 0.5 + 1e-12));
}

// Insert chain presets: order, settings and chain mix come back on another channel; a kept slot is left alone.
static void testChainPreset() {
  Engine e(SR);
  e.setInsert(0, 2, "ToTape8"); e.setInsert(0, 5, "Galactic");
  const float p = e.insertAt(0, 2)->getParam(0) < 0.5f ? 0.8f : 0.2f;
  e.insertAt(0, 2)->setParam(0, p); e.insertAt(0, 5)->setBypass(true); e.track(0).chainMix = 0.6f;
  const auto js = chainToJson(e, 0);
  e.setInsert(1, 0, "Galactic"); e.setInsert(1, 4, "ToTape8");  // replaced by the preset
  auto r = chainFromJson(e, 1, js);
  CHECK(r.ok && r.warnings.empty(), "chain: loaded (%s)", r.error.c_str());
  CHECK(e.insertAt(1, 0) && std::string(e.insertAt(1, 0)->name()) == "ToTape8" && e.insertAt(1, 1) && std::string(e.insertAt(1, 1)->name()) == "Galactic"
        && !e.insertAt(1, 4), "chain: plugins in order from slot 1, old ones gone");
  CHECK(std::fabs(e.insertAt(1, 0)->getParam(0) - p) < 1e-6f && e.insertAt(1, 1)->bypassed() && std::fabs(e.track(1).chainMix.load() - 0.6f) < 1e-6f,
        "chain: settings, bypass and chain mix");
  // the master keeps its last slot (the meter) and the preset fills around it
  e.setInsert(200, kMaxInserts - 1, "ToTape8"); auto* meter = e.insertAt(200, kMaxInserts - 1);
  r = chainFromJson(e, 200, js, kMaxInserts - 1);
  CHECK(r.ok && e.insertAt(200, kMaxInserts - 1) == meter && e.insertAt(200, 0) && e.insertAt(200, 1), "chain: kept slot left in place");
  CHECK(chainToJson(e, 200, kMaxInserts - 1) == chainToJson(e, 1), "chain: kept slot left out when saving");
  CHECK(!chainFromJson(e, 1, "{\"name\":1}").ok, "chain: a file that is not a chain is refused");
  std::printf("chain presets: order, settings, chain mix, kept slot\n");
}

static void testInputMix() {
  { Rig r; auto& t = r.e.track(0); t.inputL = 0; t.inputR = 1; t.inputMix = true; t.pan = -1.f;
    float pl, pr; r.run(30, 0.5f, pl, pr);  // input 2 silent: half of input 1
    CHECK(std::fabs(pl - 0.25f) < 0.01f, "In 1+2 mixed: L=%f (want 0.25)", pl); }
  { Rig r; auto& t = r.e.track(0); t.inputL = 0; t.inputR = 1; t.inputMix = false; t.pan = -1.f;
    float pl, pr; r.run(30, 0.5f, pl, pr);  // a left-over second input on a mono track is ignored
    CHECK(std::fabs(pl - 0.5f) < 0.01f, "mono, mix off: L=%f (want 0.5)", pl); }
  { Rig r; auto& t = r.e.track(0); t.inputL = 1; t.inputR = 0; t.inputMix = true; t.pan = -1.f;
    float pl, pr; r.run(30, 0.5f, pl, pr);  // either order
    CHECK(std::fabs(pl - 0.25f) < 0.01f, "In 2+1 mixed: L=%f", pl); }
  std::printf("input mix: two inputs averaged on a mono track, off = first input only\n");
}

static void testAutomation() {
  AutoLane l; l.points = {{100, 0.f}, {200, 1.f}};
  CHECK(l.valueAt(0) == 0.f && std::fabs(l.valueAt(150) - 0.5f) < 1e-6f && l.valueAt(999) == 1.f, "auto: held before / after, linear between");
  // a pass in the middle keeps the old curve outside it
  AutoLane m; m.points = {{0, 0.f}, {1000, 1.f}};
  mergeAutomationPass(m, 400, 600, {{400, 0.9f}, {600, 0.9f}});
  CHECK(std::fabs(m.valueAt(200) - 0.2f) < 1e-3f && std::fabs(m.valueAt(500) - 0.9f) < 1e-6f && std::fabs(m.valueAt(800) - 0.8f) < 1e-3f,
        "auto: pass replaces only its range (%f %f %f)", m.valueAt(200), m.valueAt(500), m.valueAt(800));
  AutoLane f; mergeAutomationPass(f, 50, 90, {{50, 0.3f}, {90, 0.7f}});
  CHECK(f.points.size() == 2 && f.valueAt(1000) == 0.7f, "auto: first pass on an empty lane");
  // playback: the engine moves the control while playing, not while stopped
  Engine e(SR);
  { Automation a; AutoLane g; g.channelId = 3; g.what = AutoParam::Gain; g.points = {{0, -20.f}, {(int64_t)SR, 0.f}};
    a.lanes.push_back(g); e.setAutomation(a); }
  std::vector<float> o(2 * 512); float* op[2] = {o.data(), o.data() + 512};
  e.track(3).gainDb = 5.f;
  e.process(nullptr, 0, op, 2, 512);
  CHECK(e.track(3).gainDb.load() == 5.f, "auto: stopped, the control is left alone");
  e.transport().seek((int64_t)(SR / 2)); e.transport().play();
  e.process(nullptr, 0, op, 2, 512);
  CHECK(std::fabs(e.track(3).gainDb.load() - (-10.f)) < 0.1f, "auto: playing, the fader follows the lane (%f)", e.track(3).gainDb.load());
  { Automation a = e.automation(); a.lanes[0].on = false; e.setAutomation(a); e.track(3).gainDb = 2.f;
    e.process(nullptr, 0, op, 2, 512);
    CHECK(e.track(3).gainDb.load() == 2.f, "auto: a lane turned off does not play"); }
  // plugin lanes follow the plugin when the chain is reordered, and go with it
  e.setInsert(5, 0, "ToTape8"); e.setInsert(5, 1, "Galactic");
  auto* gal = e.insertAt(5, 1);
  { Automation a = e.automation(); AutoLane p; p.channelId = 5; p.what = AutoParam::Insert; p.fx = gal; p.param = 0; p.points = {{0, 0.25f}};
    a.lanes.push_back(p); e.setAutomation(a); }
  e.moveInsert(5, 1, 0);
  e.process(nullptr, 0, op, 2, 512);
  CHECK(std::fabs(gal->getParam(0) - 0.25f) < 1e-6f, "auto: plugin parameter follows the lane after a reorder");
  // saved and loaded with the session (plugin lanes by slot)
  const auto path = tmpDir() + "/auto.airdaw";
  CHECK(saveSession(e, path).ok, "auto: save");
  Engine e2(SR); CHECK(loadSession(e2, path).ok, "auto: load");
  const auto* lg = e2.automation().find(3, AutoParam::Gain);
  const auto* lp = e2.automation().find(5, AutoParam::Insert, e2.insertAt(5, 0), 0);
  CHECK(lg && !lg->on && lg->points.size() == 2 && lp && lp->points.size() == 1, "auto: lanes come back (gain off, plugin on the moved Galactic)");
  // undo: values automation moves are not undo steps
  e.transport().seek(0); e.process(nullptr, 0, op, 2, 512);
  { Automation a = e.automation(); a.lanes[0].on = true; e.setAutomation(a); }
  e.process(nullptr, 0, op, 2, 512); const auto u1 = undoState(e);
  e.transport().seek((int64_t)(SR * 0.75)); e.process(nullptr, 0, op, 2, 512);
  CHECK(undoState(e) == u1, "auto: playback does not make undo steps");
  e.setInsert(5, 0, "");  // removing the plugin drops its lanes
  CHECK(!e.automation().find(5, AutoParam::Insert, gal, 0), "auto: a removed plugin's lanes go");
  e.transport().stop();
  std::printf("automation: lane values, passes, playback, plugin lanes, save / load, undo\n");
}

static void testDrums() {
  // every built-in sound renders, in range, no NaN
  int sounds = 0;
  for (auto& k : synthKits())
    for (auto& snd : k.sounds) {
      DrumSample d; const bool ok = synthDrum(k.name, snd, SR, d);
      float pk = 0; bool bad = false; for (float v : d.l) { pk = std::max(pk, std::fabs(v)); bad |= !std::isfinite(v); }
      CHECK(ok && d.l.size() > 100 && pk > 0.3f && pk <= 1.0f && !bad, "drums: %s/%s renders (peak %f)", k.name.c_str(), snd.c_str(), pk);
      ++sounds;
    }
  CHECK(sounds == 64, "drums: 4 kits of 16 (%d)", sounds);
  // patterns laid out by bar (4/4 then 3/4 from bar 3)
  DrumSong song; song.mode = DrumSong::Patterns;
  DrumPattern pat; pat.bars = 1; pat.notes = {{0.0, 0.25, 0, 1.f}, {2.5, 0.25, 1, 1.f}, {3.5, 0.25, 1, 1.f}};
  song.patterns.push_back(pat); song.placements = {{0, 0}, {3, 0}};
  auto flat = song.flatten({0, 4, 8, 11, 14}, {4, 4, 4, 3, 3});
  CHECK(flat.size() == 5 && flat[0].beat == 0.0 && flat[1].beat == 2.5 && flat[3].beat == 11.0 && flat[4].beat == 13.5,
        "drums: patterns placed by bar, cut to a 3/4 bar (%zu notes)", flat.size());
  // beats <-> samples through a tempo change (120 4/4, bar 3: 60 3/4)
  Engine e(SR);
  e.metronome().bpm = 120.f; e.metronome().beatsPerBar = 4;
  e.setTempoMap({{3, 60.f, 3}});
  CHECK(std::fabs(e.beatAtBar(2) - 8.0) < 1e-9 && std::fabs(e.beatAtBar(3) - 11.0) < 1e-9, "drums: beats at bars");
  CHECK(std::fabs(e.sampleAtBeat(8.0) - 4.0 * SR) < 1e-6 && std::fabs(e.sampleAtBeat(9.0) - 5.0 * SR) < 1e-6 && std::fabs(e.beatAtSample(5.0 * SR) - 9.0) < 1e-9,
        "drums: samples at beats across the change");
  e.setTempoMap({});
  // a note plays on its exact sample
  loadDrumKit(e, 0, "Analog");
  { DrumSong t; t.timeline = {{1.0, 0.25, 0, 1.f}}; e.setDrumSong(0, t); }
  std::vector<float> o(2 * 512); float* op[2] = {o.data(), o.data() + 512};
  e.transport().seek(0); e.transport().play();
  int64_t first = -1;
  for (int64_t pos = 0; pos < 60000 && first < 0; pos += 512) {
    e.process(nullptr, 0, op, 2, 512);
    for (int i = 0; i < 512; ++i) if (o[(size_t)i] != 0.f) { first = pos + i; break; }
  }
  CHECK(first == 48000, "drums: the kick starts on beat 2 at sample %lld (want 48000)", (long long)first);
  e.transport().stop();
  CHECK(songEnd(e) > 48000 + (int64_t)(SR * 0.3), "drums: the song end includes the drum note rung out (%lld)", (long long)songEnd(e));
  // a pad hit plays at once, even stopped; muted channel is silent
  for (int b = 0; b < 400; ++b) e.process(nullptr, 0, op, 2, 512);  // let it ring out
  e.hitPad(0, 1, 1.f); e.process(nullptr, 0, op, 2, 512);
  float pk = 0; for (int i = 0; i < 512; ++i) pk = std::max(pk, std::fabs(o[(size_t)i]));
  CHECK(pk > 0.05f, "drums: a pad hit sounds while stopped (%f)", pk);
  // saved and loaded: pads, arrangement, the channel
  e.pad(0, 2).tune = 3.f; e.pad(0, 2).choke = 2; e.pad(0, 5).midiNote = 60; e.midiChannel(0).gainDb = -4.f;
  { DrumSong t = song; t.timeline = {{0.5, 0.25, 3, 0.5f}}; e.setDrumSong(0, t); }
  const auto path = tmpDir() + "/drums.airdaw";
  CHECK(saveSession(e, path).ok, "drums: save");
  Engine e2(SR); auto lr = loadSession(e2, path);
  CHECK(lr.ok && lr.warnings.empty(), "drums: load (%s)", lr.warnings.empty() ? "" : lr.warnings[0].c_str());
  CHECK(e2.pad(0, 2).tune.load() == 3.f && e2.pad(0, 2).choke.load() == 2 && e2.pad(0, 5).midiNote == 60 && e2.pad(0, 0).sample.load()
        && e2.pad(0, 0).source == "synth:Analog/Kick" && std::fabs(e2.midiChannel(0).gainDb.load() + 4.f) < 1e-6f, "drums: pads and channel come back");
  CHECK(e2.drumSong(0).mode == DrumSong::Patterns && e2.drumSong(0).patterns.size() == 1 && e2.drumSong(0).placements.size() == 2
        && e2.drumSong(0).timeline.size() == 1 && std::fabs(e2.drumSong(0).timeline[0].vel - 0.5f) < 1e-6f, "drums: arrangement comes back");
  CHECK(e2.midiUsed(0) && !e2.midiUsed(1) && e2.midiKind(0) == kMidiDrums, "drums: only MIDI track 1 is in use");
  // a session from before MIDI tracks: its fixed drum machine becomes MIDI track 1
  { const auto oldPath = tmpDir() + "/old.airdaw";
    std::ofstream(oldPath) << "{\"format\":\"airdaw-session\",\"version\":1,\"sampleRate\":" << SR << ",\"channels\":[],"
                              "\"drums\":{\"mode\":0,\"pads\":[{\"source\":\"synth:Analog/Kick\",\"name\":\"Kick\",\"midi\":36}],\"timeline\":[1,0.25,0,1]}}";
    Engine e5(SR); auto r5 = loadSession(e5, oldPath);
    CHECK(r5.ok && e5.midiUsed(0) && e5.midiKind(0) == kMidiDrums && e5.pad(0, 0).source == "synth:Analog/Kick" && e5.drumSong(0).timeline.size() == 1,
          "drums: an old session's drum machine opens as MIDI track 1"); }
  std::printf("drum machine: 64 synthesised sounds, patterns by bar, beats through tempo changes, sample-exact notes, save / load\n");
}

// A stand-in instrument: a constant level while any note is held, and a log of its events (offsets).
struct TestSynth : InsertProcessor {
  std::string n = "TestSynth"; std::vector<FxParamInfo> ps; int held = 0, lat = 0;
  std::vector<std::string> log; bool bp = false;
  const std::string& name() const override { return n; }
  std::string sessionId() const override { return "test:synth"; }
  int numParams() const override { return 0; } const std::vector<FxParamInfo>& params() const override { return ps; }
  void setParam(int, float) override {} float getParam(int) const override { return 0.f; }
  std::string paramDisplay(int) override { return {}; } void setBypass(bool b) override { bp = b; } bool bypassed() const override { return bp; }
  bool isInstrument() const override { return true; }
  int latencySamples() const override { return lat; }
  void noteOn(int note, float, int off) override { ++held; log.push_back("on " + std::to_string(note) + "@" + std::to_string(off)); }
  void noteOff(int note, int off) override { if (held > 0) --held; log.push_back("off " + std::to_string(note) + "@" + std::to_string(off)); }
  void allNotesOff() override { held = 0; }
  void process(float* l, float* r, int n) override { for (int i = 0; i < n; ++i) { l[i] = held ? 0.25f : 0.f; r[i] = l[i]; } }
};

// A plugin that delays the signal by `d` samples and reports it (like a look-ahead limiter).
struct DelayFx : InsertProcessor {
  std::string n = "Delay"; std::vector<FxParamInfo> ps; int d; std::vector<float> bl, br; size_t w = 0; bool bp = false;
  explicit DelayFx(int samples) : d(samples), bl((size_t)samples + 1, 0.f), br((size_t)samples + 1, 0.f) {}
  const std::string& name() const override { return n; }
  int numParams() const override { return 0; } const std::vector<FxParamInfo>& params() const override { return ps; }
  void setParam(int, float) override {} float getParam(int) const override { return 0.f; }
  std::string paramDisplay(int) override { return {}; } void setBypass(bool b) override { bp = b; } bool bypassed() const override { return bp; }
  int latencySamples() const override { return d; }
  void process(float* l, float* r, int n) override {
    for (int i = 0; i < n; ++i) { const size_t rd = (w + 1) % bl.size(); bl[w] = l[i]; br[w] = r[i]; l[i] = bl[rd]; r[i] = br[rd]; w = rd; }
  }
};

// The dry master: before the master inserts, lined up with their latency, its own fader and polarity; Wet / Dry / Both.
static void testDryMaster() {
  Engine e(SR); e.setMasterTapEnabled(true); e.track(0).inputL = 0; e.track(0).armed = true; e.track(0).pan = -1.f;
  e.setInsertProcessor(200, 0, std::make_unique<DelayFx>(300));
  CHECK(e.masterOut.load() == Engine::OutWet && e.dryMaster().gainDb.load() <= -100.f, "dry master: a new engine is wet only, dry turned down");
  long k = 0; std::vector<float> L, R; stream2(e, k, 2000, L, R);
  bool ok = true; for (size_t i = 1000; ok && i < 2000; ++i) ok = std::fabs(L[i] - sigAt((long)i - 300)) < 1e-6f;
  CHECK(ok && e.dryMaster().meter.peakL.load() == 0.f, "dry master: wet only = the master chain's output, dry meter silent");
  e.dryMaster().gainDb = 0.f; e.masterOut = Engine::OutDry; L.clear(); R.clear(); stream2(e, k, 2000, L, R);
  ok = true; for (size_t i = 200; ok && i < 2000; ++i) ok = std::fabs(L[i] - sigAt(k - 2000 + (long)i - 300)) < 1e-6f;
  CHECK(ok && e.dryMaster().meter.peakL.load() > 0.1f, "dry master: dry only, delayed to line up with the master inserts");
  e.dryMaster().polarity = true; e.masterOut = Engine::OutBoth; L.clear(); R.clear(); stream2(e, k, 2000, L, R);
  CHECK(peakOf(L, 200) < 1e-5f, "dry master: both with the dry flipped cancels the (pure delay) wet: peak %g", peakOf(L, 200));
  std::vector<float> tap(2 * 8000); const size_t got = e.readMasterTap(tap.data(), 8000);
  float tp = 0; for (size_t i = got - 1000; i < got; ++i) tp = std::max(tp, std::fabs(tap[2 * i]));
  CHECK(got == 6000 && tp < 1e-5f, "dry master: the master tap (meters, listening tools) reads what leaves the master");
  e.dryMaster().polarity = false; L.clear(); R.clear(); stream2(e, k, 2000, L, R);
  ok = true; for (size_t i = 200; ok && i < 2000; ++i) ok = std::fabs(L[i] - 2.f * sigAt(k - 2000 + (long)i - 300)) < 1e-5f;
  CHECK(ok, "dry master: both = wet + dry, in time");
  auto dir = tmpDir(); e.dryMaster().gainDb = -7.5f; e.dryMaster().polarity = true;
  CHECK(saveSession(e, dir + "/d.airdaw").ok, "dry master: save");
  Engine b(SR); CHECK(loadSession(b, dir + "/d.airdaw").ok && b.masterOut.load() == Engine::OutBoth && std::fabs(b.dryMaster().gainDb.load() + 7.5f) < 1e-6f
                      && b.dryMaster().polarity.load(), "dry master: survives save/load");
  const std::string before = sessionToJson(b, dir); b.masterOut = Engine::OutWet; b.dryMaster().gainDb = -200.f;
  std::vector<std::string> w; applyUndoState(b, before, sessionToJson(b, dir), w);
  CHECK(b.masterOut.load() == Engine::OutBoth && std::fabs(b.dryMaster().gainDb.load() + 7.5f) < 1e-6f, "dry master: undo restores it");
  std::printf("dry master: wet / dry / both, lined up with master plugin delay, polarity, master tap, saved, undo\n");
}

// Takes past the memory budget play straight from their files (the same samples); recording buffers exist only for
// tracks that were armed.
static bool g_mappedRun = false;  // --mapped
static void testTakeMemory() {
  Engine::setTakeMemoryBudget(INT64_MAX);
  auto dir = tmpDir();
  auto make = [&](const std::string& name, int ch, int bits, int frames) {
    WavWriter w; w.open(dir + "/" + name, ch, (int)SR, bits); std::vector<float> s((size_t)frames * ch);
    for (int i = 0; i < frames; ++i) for (int c = 0; c < ch; ++c) s[(size_t)(i * ch + c)] = sigAt(i) * (c ? -0.5f : 1.f);
    w.write(s.data(), (size_t)frames); w.close(); return dir + "/" + name;
  };
  const auto mono = make("m.wav", 1, 32, 30000), stereo = make("s.wav", 2, 32, 30000), pcm = make("p.wav", 1, 24, 30000);
  const int64_t before = Engine::takeMemoryInUse();
  auto mix = [&](Engine& e) {
    e.setActiveTake(0, e.addTake(0, mono, 500)); e.setActiveTake(1, e.addTake(1, stereo, 0)); e.setActiveTake(2, e.addTake(2, pcm, 1000));
    e.track(1).stereo = true; e.transport().play(); long k = 0; std::vector<float> L, R; stream2(e, k, 32000, L, R); e.transport().stop();
    L.insert(L.end(), R.begin(), R.end()); return L;
  };
  std::vector<float> inRam, fromFile;
  { Engine e(SR); inRam = mix(e);
    CHECK(!e.takeAt(0, 0)->mapped() && !e.takeAt(1, 0)->mapped() && Engine::takeMemoryInUse() - before == (30000 + 60000 + 30000) * 4,
          "take memory: within the budget takes are in memory and counted (%lld)", (long long)(Engine::takeMemoryInUse() - before)); }
  CHECK(Engine::takeMemoryInUse() == before, "take memory: freed with the engine");
  Engine::setTakeMemoryBudget(0);
  { Engine e(SR); fromFile = mix(e);
    CHECK(e.takeAt(0, 0)->mapped() && e.takeAt(1, 0)->mapped() && !e.takeAt(2, 0)->mapped() && e.takeAt(1, 0)->l.size() == 30000
          && e.takeAt(1, 0)->r.size() == 30000 && e.takeAt(1, 0)->r[100] == sigAt(100) * -0.5f,
          "take memory: past the budget float takes play from their files (24-bit ones stay in memory)");
    // Save As moves a recording while it is mapped.
    std::error_code ec; std::filesystem::rename(std::filesystem::u8path(stereo), std::filesystem::u8path(dir + "/moved.wav"), ec);
    CHECK(!ec && e.takeAt(1, 0)->r[200] == sigAt(200) * -0.5f, "take memory: a mapped take's file can be moved (%s)", ec.message().c_str()); }
  Engine::setTakeMemoryBudget(g_mappedRun ? 0 : INT64_MAX);
  CHECK(inRam == fromFile && peakOf(inRam, 0) > 0.1f, "take memory: the mix is identical played from memory or from the files");
  { Engine e(SR); CHECK(e.addTake(0, dir + "/missing.wav", 0) < 0 && e.takeError().empty(), "take memory: a missing file is not an out-of-memory error"); }

  { DiskWriter w(4, (int)SR); CHECK(!w.ready(0) && !w.ready(3), "recording buffers: none until a track is armed");
    w.prepare(2); CHECK(w.ready(2) && !w.ready(0), "recording buffers: made for the armed track only"); }
  { // armed while recording: the take starts once its buffer exists (made by the writer thread)
    Engine e(SR); e.track(0).inputL = 0; e.track(0).armed = true; e.track(1).inputL = 0;
    long k = 0; e.startRecording(dir); stream(e, k, 4000);
    e.track(1).armed = true; stream(e, k, 800);
    std::this_thread::sleep_for(std::chrono::milliseconds(50)); stream(e, k, 8000); e.stopRecording(); stream(e, k, 200); e.flushRecording();
    auto fin = e.pollFinishedTakes(); const FinishedTake* t1 = nullptr; for (auto& f : fin) if (f.track == 1) t1 = &f;
    CHECK(fin.size() == 2 && t1 && t1->start >= 4000 && t1->start < 12800 && t1->droppedFrames == 0 && e.droppedFrames() == 0,
          "recording buffers: a track armed mid-recording records (from %lld)", t1 ? (long long)t1->start : -1LL); }
  std::printf("take memory: budget, takes from files sample-identical, movable while mapped; recording buffers on arming\n");
}

// The engine's largest block (the audio device's buffer size): hosted plugins are told it and never get more,
// whatever the device or the export hands the engine.
struct BlockSpy : InsertProcessor {
  std::string n = "BlockSpy"; std::vector<FxParamInfo> ps; bool bp = false; int prepared, most = 0; long seen = 0;
  explicit BlockSpy(int maxBlock) : prepared(maxBlock) {}
  const std::string& name() const override { return n; }
  std::string sessionId() const override { return "test:spy"; }
  int numParams() const override { return 0; } const std::vector<FxParamInfo>& params() const override { return ps; }
  void setParam(int, float) override {} float getParam(int) const override { return 0.f; }
  std::string paramDisplay(int) override { return {}; } void setBypass(bool b) override { bp = b; } bool bypassed() const override { return bp; }
  void process(float*, float*, int k) override { most = std::max(most, k); seen += k; }
};

static void testMaxBlock() {
  CHECK(Engine(SR).maxBlock() == kMaxBlock && Engine(SR, 4).maxBlock() == 16 && Engine(SR, 1 << 20).maxBlock() == kMaxBlock,
        "max block: defaults to kMaxBlock, kept within 16..kMaxBlock");
  auto spy = [](Engine& x, int ch) { return dynamic_cast<BlockSpy*>(x.insertAt(ch, 0)); };
  Engine e(SR, 128); e.track(0).inputL = 0; e.track(0).armed = true;
  e.setInsertFactory([](const std::string& id, double, int mb) -> std::unique_ptr<InsertProcessor> { return id == "test:spy" ? std::make_unique<BlockSpy>(mb) : nullptr; });
  e.setInsertProcessor(0, 0, std::make_unique<BlockSpy>(e.maxBlock())); e.setInsertProcessor(200, 0, std::make_unique<BlockSpy>(e.maxBlock()));
  long k = 0; stream(e, k, 5000, 1000);  // the device hands over 1000 samples at a time
  CHECK(spy(e, 0) && spy(e, 200) && spy(e, 0)->most == 128 && spy(e, 200)->most == 128 && spy(e, 200)->seen == 5000,
        "max block: live blocks cut to the engine's largest block (track %d, master %d)", spy(e, 0) ? spy(e, 0)->most : -1, spy(e, 200) ? spy(e, 200)->most : -1);
  auto dir = tmpDir(); CHECK(saveSession(e, dir + "/b.airdaw").ok, "max block: save");
  Engine f(SR, 64); f.setInsertFactory(e.insertFactory());
  CHECK(loadSession(f, dir + "/b.airdaw").ok && spy(f, 0) && spy(f, 200) && spy(f, 0)->prepared == 64 && spy(f, 200)->prepared == 64,
        "max block: plugins loaded with a session are prepared for that engine's largest block");
  RenderOptions o; o.start = 0; o.end = 5000; o.tailSeconds = 0; o.bits = 32;  // the export asks for 1024
  const auto r = renderMix(f, dir + "/b.wav", o);
  CHECK(r.ok && spy(f, 200)->most == 64 && spy(f, 200)->seen >= 5000, "max block: the export never exceeds it either (%d)", spy(f, 200)->most);
  std::printf("max block: plugins told the device buffer size, never handed more (live, loaded sessions, export)\n");
}

static void testMidiAndDelay() {
  // An instrument track: arrangement notes on and off on their exact samples, live notes, a stop releases them.
  { Engine e(SR);
    e.setMidiKind(2, kMidiInstrument);
    auto synth = std::make_unique<TestSynth>(); TestSynth* sy = synth.get();
    CHECK(e.setInstrument(2, std::move(synth)) && e.instrument(2) == sy, "midi: instrument installed");
    { DrumSong t; t.timeline = {{1.0, 0.5, 60, 1.f}}; e.setDrumSong(2, t); }  // beat 1 (48000) for half a beat (to 72000)
    std::vector<float> o(2 * 512); float* op[2] = {o.data(), o.data() + 512};
    e.transport().seek(0); e.transport().play();
    int64_t on = -1, off = -1;
    for (int64_t pos = 0; pos < 80384; pos += 512) {
      e.process(nullptr, 0, op, 2, 512);
      for (int i = 0; i < 512; ++i) { if (on < 0 && o[(size_t)i] != 0.f) on = pos + i; if (on >= 0 && off < 0 && o[(size_t)i] == 0.f && pos + i > on) off = pos + i; }
    }
    CHECK(sy->log.size() >= 2 && sy->log[0] == "on 60@" + std::to_string(48000 % 512) && sy->log[1] == "off 60@" + std::to_string(72000 % 512),
          "midi: note on / off at their offsets (%s, %s)", sy->log.size() > 0 ? sy->log[0].c_str() : "-", sy->log.size() > 1 ? sy->log[1].c_str() : "-");
    CHECK(on >= 47616 && on < 48512 && off >= 71680 && off < 72512, "midi: the instrument sounds from the note's block to its end (%lld..%lld)", (long long)on, (long long)off);
    // held across a stop: the note goes off
    sy->log.clear(); { DrumSong t; t.timeline = {{0.9, 10.0, 64, 1.f}}; e.setDrumSong(2, t); }
    e.transport().seek(0); for (int b = 0; b < 100; ++b) e.process(nullptr, 0, op, 2, 512);
    e.transport().stop(); e.process(nullptr, 0, op, 2, 512);
    CHECK(sy->held == 0 && !sy->log.empty() && sy->log.back().rfind("off 64", 0) == 0, "midi: stopping the song releases the arrangement's notes");
    // live notes (UI / MIDI input routed to the track)
    sy->log.clear(); e.hitPad(2, 67, 0.8f); e.process(nullptr, 0, op, 2, 512); e.hitPad(2, 67, 0.f); e.process(nullptr, 0, op, 2, 512);
    e.setMidiTargets(1u << 2); e.midiInput(69, 0.5f); e.process(nullptr, 0, op, 2, 512);
    CHECK(sy->log.size() == 3 && sy->log[0] == "on 67@0" && sy->log[1] == "off 67@0" && sy->log[2] == "on 69@0", "midi: live notes and the MIDI input reach it");
    // saved: kind and instrument (through the factory)
    e.setInsertFactory([](const std::string& id, double, int) -> std::unique_ptr<InsertProcessor> { return id == "test:synth" ? std::make_unique<TestSynth>() : nullptr; });
    const auto path = tmpDir() + "/midi.airdaw"; CHECK(saveSession(e, path).ok, "midi: save");
    Engine f(SR); f.setInsertFactory(e.insertFactory()); auto lr = loadSession(f, path);
    CHECK(lr.ok && f.midiKind(2) == kMidiInstrument && f.instrument(2) && f.instrument(2)->sessionId() == "test:synth" && f.drumSong(2).timeline.size() == 1
          && f.drumSong(2).timeline[0].pad == 64, "midi: an instrument track comes back with its instrument and notes"); }

  // Plugin delay compensation: a 300-sample plugin on track 1; track 2 (no plugin) is delayed to match at the master.
  { Engine e(SR);
    e.track(0).inputL = 0; e.track(0).armed = true; e.track(0).pan = -1.f;   // left: through the delaying plugin
    e.track(1).inputL = 0; e.track(1).armed = true; e.track(1).pan = 1.f;    // right: straight
    e.setInsertProcessor(0, 0, std::make_unique<DelayFx>(300));
    std::vector<float> in((size_t)512, 0.f), o(2 * 512); const float* ip[1] = {in.data()}; float* op[2] = {o.data(), o.data() + 512};
    e.process(ip, 1, op, 2, 512);  // the delay is measured
    CHECK(e.pluginDelay() == 300 && e.latencySamples() == 300, "pdc: total plugin delay %lld (want 300)", (long long)e.pluginDelay());
    for (int b = 0; b < 4; ++b) e.process(ip, 1, op, 2, 512);
    in[10] = 1.f; int64_t atL = -1, atR = -1;
    for (int64_t pos = 0; pos < 2048; pos += 512) {
      e.process(ip, 1, op, 2, 512); in[10] = 0.f;
      for (int i = 0; i < 512; ++i) { if (atL < 0 && std::fabs(o[(size_t)i]) > 0.1f) atL = pos + i; if (atR < 0 && std::fabs(o[(size_t)(512 + i)]) > 0.1f) atR = pos + i; }
    }
    CHECK(atL == 310 && atR == 310, "pdc: both paths arrive together, 300 samples late (left %lld, right %lld)", (long long)atL, (long long)atR);
    // through a bus: a plugin on bus 1 adds to the paths through it; the direct track waits for both
    e.track(0).route = 1; e.setInsertProcessor(100, 0, std::make_unique<DelayFx>(200));
    e.process(ip, 1, op, 2, 512);
    CHECK(e.pluginDelay() == 500, "pdc: track 300 + bus 200 = 500 (got %lld)", (long long)e.pluginDelay()); }
  // an export starts exactly at its start despite the delay
  { Engine e(SR);
    auto dir = tmpDir();
    { WavWriter w; w.open(dir + "/click.wav", 1, (int)SR, 32); std::vector<float> v(20000, 0.f); v[5000] = 0.9f; w.write(v.data(), v.size()); w.close(); }
    CHECK(e.addTake(0, dir + "/click.wav", 0) == 0, "pdc: take"); e.setActiveTake(0, 0);
    e.track(0).pan = -1.f;
    e.setInsertProcessor(0, 0, std::make_unique<DelayFx>(777));
    RenderOptions ro; ro.start = 0; ro.end = 20000; ro.tailSeconds = 0.0; ro.bits = 32;
    auto rr = renderMix(e, dir + "/mix.wav", ro);
    WavData wd; CHECK(rr.ok && readWav(dir + "/mix.wav", wd), "pdc: render");
    int64_t at = -1; for (size_t i = 0; i < wd.left.size(); ++i) if (std::fabs(wd.left[i]) > 0.1f) { at = (int64_t)i; break; }
    CHECK(at == 5000 && wd.left.size() == 20000, "pdc: the export lines up (click at %lld, want 5000; %zu frames)", (long long)at, wd.left.size()); }
  std::printf("MIDI tracks and plugin delay compensation: instrument notes, stop, live input, save / load; aligned paths, buses, export\n");
}

int main(int argc, char** argv) {
  // --mapped: every float take is played from its file (the low-memory path), for the whole suite
  if (argc > 1 && std::string(argv[1]) == "--mapped") { g_mappedRun = true; Engine::setTakeMemoryBudget(0); std::printf("(takes played from their files)\n"); }
  // 1. Registry
  auto fx = listEffects();
  std::printf("Airwindows effects in registry: %zu\n", fx.size());
  CHECK(fx.size() > 400, "registry too small");
  CHECK(effectExists("ToTape8") && effectExists("Console7Channel") && effectExists("Monitoring3"), "key plugins missing");
  { auto t = FxInstance::create("ToTape8", SR);
    CHECK(t && t->numParams() > 4, "ToTape8 should expose more than 4 knobs");
    if (t) { std::printf("ToTape8 params (%d):", t->numParams()); for (auto& p : t->params()) std::printf(" %s", p.name.c_str()); std::printf("\n"); } }

  // 2. Unity: mono track at centre pan -> -3 dB each side
  { Rig r; auto& t = r.e.track(0); t.inputL = 0; t.stereo = false; t.pan = 0.f;
    float pl, pr; r.run(30, 0.5f, pl, pr);
    CHECK(std::fabs(db(pl) - (db(0.5f) - 3.01f)) < 0.1f, "centre pan law L=%f", db(pl));
    CHECK(std::fabs(pl - pr) < 1e-5f, "centre symmetric"); }
  // 3. Hard pan
  { Rig r; auto& t = r.e.track(0); t.inputL = 0; t.pan = -1.f;
    float pl, pr; r.run(30, 0.5f, pl, pr);
    CHECK(pl > 0.49f && pr < 1e-4f, "hard left L=%f R=%f", pl, pr); }
  // 4. Fader -6 dB
  { Rig r; auto& t = r.e.track(0); t.inputL = 0; t.pan = -1.f; t.gainDb = -6.f;
    float pl, pr; r.run(30, 0.5f, pl, pr);
    CHECK(std::fabs(db(pl) - db(0.25f)) < 0.2f, "fader -6 got %f", db(pl)); }
  // 5. Mute & solo
  { Rig r; r.e.track(0).inputL = 0; r.e.track(0).mute = true; float pl, pr; r.run(30, 0.5f, pl, pr);
    CHECK(pl < 1e-6f, "mute"); }
  { Rig r; r.e.track(0).inputL = 0; r.e.track(1).inputL = 0; r.e.track(1).solo = true; r.e.track(0).pan = -1; r.e.track(1).pan = 1;
    float pl, pr; r.run(30, 0.5f, pl, pr);
    CHECK(pl < 1e-5f && pr > 0.49f, "solo isolates track 2 (L=%f R=%f)", pl, pr); }
  // 6. Bus routing: track -> bus1 with bus fader -6, master unity
  { Rig r; auto& t = r.e.track(0); t.inputL = 0; t.pan = -1; t.route = 1; r.e.bus(0).gainDb = -6.f;
    float pl, pr; r.run(30, 0.5f, pl, pr);
    CHECK(std::fabs(db(pl) - db(0.25f)) < 0.2f, "bus -6 got %f", db(pl));
    CHECK(r.e.bus(0).meter.peakL > 0.2f, "bus meter"); }
  // 7. Hot-insert Airwindows plugins while running; output must stay finite
  { Rig r; auto& t = r.e.track(0); t.inputL = 0;
    bool a = r.e.setInsert(0, 0, "Console7Channel"), b = r.e.setInsert(0, 1, "ToTape8"), c = r.e.setInsert(200, 0, "Console7Buss");
    CHECK(a && b && c, "insert create");
    CHECK(!r.e.setInsert(0, 2, "NotARealPlugin"), "unknown plugin rejected");
    float pl, pr; r.run(200, 0.5f, pl, pr);
    CHECK(std::isfinite(pl) && std::isfinite(pr) && pl > 0.05f, "chain output L=%f", pl);
    // swap + remove while running, then collect garbage
    CHECK(r.e.setInsert(0, 0, "Density2"), "swap");
    r.run(5, 0.5f, pl, pr);
    CHECK(r.e.setInsert(0, 1, ""), "remove");
    r.run(5, 0.5f, pl, pr);
    r.e.collectGarbage();
    CHECK(std::isfinite(pl), "after swap");
    // the last slot works, one past it is refused
    CHECK(r.e.setInsert(0, kMaxInserts - 1, "ToTape8") && r.e.insertAt(0, kMaxInserts - 1) != nullptr, "last insert slot (%d)", kMaxInserts);
    CHECK(!r.e.setInsert(0, kMaxInserts, "ToTape8"), "slot past the last refused");
    r.run(5, 0.5f, pl, pr);
    CHECK(std::isfinite(pl) && r.e.moveInsert(0, kMaxInserts - 1, 2) && r.e.insertAt(0, 2) != nullptr, "move from the last slot"); }
  // 8. Parameter change is applied
  { Rig r; r.e.track(0).inputL = 0; r.e.setInsert(0, 0, "ToTape8");
    float pl, pr; r.run(100, 0.5f, pl, pr); float before = pl;
    auto* fxp = r.e.insertAt(0, 0); fxp->setParam(0, 1.0f); fxp->setBypass(false);
    r.run(100, 0.5f, pl, pr);
    CHECK(std::fabs(pl - before) > 1e-4f, "param change had no effect"); }


  // 11. Recording: plain take, bit-exact
  { Engine e(SR); auto dir = tmpDir(); e.track(0).inputL = 0; e.track(0).armed = true; e.track(0).name = "Kick";
    long k = 0; e.startRecording(dir); stream(e, k, 20000); e.stopRecording(); stream(e, k, 200); e.flushRecording();
    auto f = e.pollFinishedTakes();
    CHECK(f.size() == 1, "expected 1 take, got %zu", f.size());
    if (f.size() == 1) {
      WavData w; CHECK(readWav(f[0].path, w), "read wav"); CHECK(w.channels == 1 && w.sampleRate == 96000, "wav format");
      CHECK(w.left.size() == 20000 && f[0].start == 0, "len=%zu start=%lld", w.left.size(), (long long)f[0].start);
      bool exact = w.left.size() == 20000; for (size_t i = 0; exact && i < w.left.size(); ++i) exact = w.left[i] == sigAt((long)i);
      CHECK(exact, "recorded audio is not bit-exact");
      std::printf("record: %s (%zu frames, 32-bit float, bit-exact)\n", f[0].path.c_str(), w.left.size()); } }
  // 12. Punch in/out lands on exact samples
  { Engine e(SR); auto dir = tmpDir(); e.track(0).inputL = 0; e.track(0).armed = true;
    auto& t = e.transport(); t.punchOn = true; t.punchIn = 1000; t.punchOut = 3000;
    long k = 0; e.startRecording(dir); stream(e, k, 5000); e.stopRecording(); stream(e, k, 100); e.flushRecording();
    auto f = e.pollFinishedTakes(); CHECK(f.size() == 1, "punch: takes=%zu", f.size());
    if (f.size() == 1) { WavData w; readWav(f[0].path, w);
      CHECK(f[0].start == 1000 && w.left.size() == 2000, "punch start=%lld len=%zu", (long long)f[0].start, w.left.size());
      bool ex = w.left.size() == 2000; for (size_t i = 0; ex && i < 2000; ++i) ex = w.left[i] == sigAt(1000 + (long)i);
      CHECK(ex, "punch content"); } }
  // 13. Loop recording: each pass is a separate take; pick one and play it back in the loop
  { Engine e(SR); auto dir = tmpDir(); auto& tk = e.track(0); tk.inputL = 0; tk.armed = true; tk.pan = -1.f;
    auto& t = e.transport(); t.loopOn = true; t.loopIn = 1000; t.loopOut = 3000; t.seek(1000);
    long k = 0; stream(e, k, 0);  // apply seek
    e.startRecording(dir); stream(e, k, 6000); e.stopRecording(); stream(e, k, 100); e.flushRecording();
    auto f = e.pollFinishedTakes(); CHECK(f.size() == 3, "loop takes=%zu", f.size());
    std::sort(f.begin(), f.end(), [](auto& a, auto& b) { return a.path < b.path; });
    bool ok = f.size() == 3;
    for (size_t j = 0; ok && j < 3; ++j) { WavData w; readWav(f[j].path, w); ok = w.left.size() == 2000 && f[j].start == 1000;
      for (size_t i = 0; ok && i < 2000; ++i) ok = w.left[i] == sigAt((long)(j * 2000 + i)); }
    CHECK(ok, "loop takes content/start");
    if (f.size() == 3) {
      for (auto& x : f) e.addTake(0, x.path, x.start);
      e.setActiveTake(0, 1);                // second pass
      tk.armed = false; t.punchOn = false; t.seek(1000);
      long k2 = 0; auto out = stream(e, k2, 5000);
      bool pb = true; for (size_t i = 0; pb && i < out.size(); ++i) pb = std::fabs(out[i] - sigAt(2000 + (long)(i % 2000))) < 1e-6f;
      CHECK(pb, "take playback through loop"); std::printf("loop record: 3 takes, pass 2 plays back sample-exact across loop wraps\n"); } }

  // 13b. Metronome: clicks on the beat grid, accent on beat 1, output only (never recorded), count-in
  testMetronome();
  testTakeLists();
  testChainPreset();
  testResampler();
  testAutomation();
  testDrums();
  testMidiAndDelay();
  testInputMix();
  testUndoState();
  testMonitoringAndLayering();
  testRecordingPaths();
  testInsertReorder();
  testChainMixAndParallel();
  testKeepAndRemoveTakes();
  testRenderMix();
  testLoudness();
  testAnalysisTools();
  testMonitor();
  testPolarityAndReference();
  testDryMaster();
  testMaxBlock();
  testTakeMemory();
  testFxLibrary();
  testComping();

  // 14. Session save/load round trip, including plugin parameters, takes, loop/punch
  { auto dir = tmpDir(); std::string sess = dir + "/song.airdaw";
    Engine a(SR); a.track(2).name = "Snare"; a.track(2).gainDb = -4.5f; a.track(2).pan = 0.25f; a.track(2).stereo = true; a.track(2).route = 2; a.track(2).mute = true;
    a.track(2).inputL = 3; a.track(2).inputR = 4; a.bus(1).gainDb = -2.f; a.master().gainDb = -0.5f;
    a.setInsert(2, 0, "ToTape8"); a.setInsert(2, 1, "Density2"); a.setInsert(200, 0, "Console7Buss");
    a.insertAt(2, 0)->setParam(3, 0.321f); a.insertAt(2, 1)->setBypass(true);
    a.transport().loopOn = true; a.transport().loopIn = 500; a.transport().loopOut = 4500; a.transport().punchIn = 10; a.transport().punchOut = 90;
    // a take on disk
    { Engine r(SR); r.track(0).inputL = 0; r.track(0).armed = true; r.track(0).name = "Vox"; long k = 0; r.startRecording(dir); stream(r, k, 3000); r.stopRecording(); stream(r, k, 100); r.flushRecording();
      auto f = r.pollFinishedTakes(); a.track(5).name = "Vox2"; if (!f.empty()) { a.addTake(5, f[0].path, 777); a.setActiveTake(5, 0); } }
    loadDrumKit(a, 0, "Analog");
    auto sr = saveSession(a, sess); CHECK(sr.ok, "save: %s", sr.error.c_str());
    Engine b(SR); auto lr = loadSession(b, sess); CHECK(lr.ok, "load: %s", lr.error.c_str());
    for (auto& w : lr.warnings) std::printf("  warning: %s\n", w.c_str());
    CHECK(b.track(2).name == "Snare" && std::fabs(b.track(2).gainDb - (-4.5f)) < 1e-6f && std::fabs(b.track(2).pan - 0.25f) < 1e-6f, "channel fields");
    CHECK(b.track(2).stereo && b.track(2).route == 2 && b.track(2).mute && b.track(2).inputL == 3 && b.track(2).inputR == 4, "channel flags");
    CHECK(std::fabs(b.bus(1).gainDb - (-2.f)) < 1e-6f && std::fabs(b.master().gainDb - (-0.5f)) < 1e-6f, "bus/master");
    CHECK(b.insertAt(2, 0) && b.insertAt(2, 0)->name() == "ToTape8" && std::fabs(b.insertAt(2, 0)->getParam(3) - 0.321f) < 1e-6f, "insert param");
    CHECK(b.insertAt(2, 1) && b.insertAt(2, 1)->bypassed() && b.insertAt(200, 0), "bypass/master insert");
    CHECK(b.transport().loopOn && b.transport().loopIn == 500 && b.transport().loopOut == 4500 && b.transport().punchOut == 90, "transport");
    CHECK(b.numTakes(5) == 1 && b.takeAt(5, 0)->start == 777 && b.track(5).take.load() == b.takeAt(5, 0), "takes restored");
    CHECK(sessionToJson(a, dir) == sessionToJson(b, dir), "re-serialised session is identical");
    // corrupt file must fail cleanly, not crash
    { std::ofstream bad(dir + "/bad.airdaw"); bad << "{ not json"; } Engine c(SR); CHECK(!loadSession(c, dir + "/bad.airdaw").ok, "corrupt rejected");
    // missing plugin + missing take -> warnings, still loads
    { auto txt = sessionToJson(a, dir); size_t p = txt.find("Density2"); txt.replace(p, 8, "GoneFX999"); std::ofstream o(dir + "/old.airdaw"); o << txt; }
    Engine d(SR); auto lr2 = loadSession(d, dir + "/old.airdaw"); CHECK(lr2.ok && !lr2.warnings.empty(), "missing plugin should warn, not fail");
    std::printf("session: save/load round trip OK (%zu bytes)\n", sessionToJson(a, dir).size()); }
  // 15. Auto-save: interval, skip-while-recording, skip-if-unchanged, rotation, recovery
  { auto dir = tmpDir(); Engine e(SR); AutoSaver as(e); as.setLocation(dir + "/autosave", "Song");
    as.configure({true, 30, 3});
    CHECK(as.tick(0).empty(), "first tick only starts the timer");
    CHECK(as.tick(29).empty(), "before interval");
    std::string p1 = as.tick(31); CHECK(!p1.empty() && std::filesystem::exists(p1), "saves when due");
    CHECK(as.tick(70).empty(), "unchanged -> no new file");
    e.track(0).gainDb = -3.f; e.transport().recording = true;
    CHECK(as.tick(100).empty(), "never saves while recording");
    e.transport().recording = false;
    std::string p2 = as.tick(131); CHECK(!p2.empty() && p2 != p1, "saves after change once recording stops");
    for (int i = 0; i < 4; ++i) { e.track(0).gainDb = -10.f - i; std::this_thread::sleep_for(std::chrono::milliseconds(1100)); as.tick(200 + 40 * i); }
    int count = 0; for (auto& f : std::filesystem::directory_iterator(dir + "/autosave")) count += f.path().extension() == ".airdaw";
    CHECK(count == 3, "rotation keeps newest 3, found %d", count);
    CHECK(!std::filesystem::exists(p1) && !std::filesystem::exists(p2), "the oldest auto-saves are the ones replaced");
    { AutoSaver big(e); big.configure({true, 30, 500}); CHECK(big.settings().keep == 500, "up to 999 kept (500 stays 500)");
      big.configure({true, 30, 5000}); CHECK(big.settings().keep == 999, "more than 999 is capped"); }
    auto latest = AutoSaver::latestAutosave(dir + "/autosave", "Song"); Engine r(SR);
    CHECK(!latest.empty() && loadSession(r, latest).ok && std::fabs(r.track(0).gainDb - (-13.f)) < 1e-6f, "recover latest autosave");
    as.configure({false, 30, 3}); e.track(0).gainDb = -1.f; CHECK(as.tick(1000).empty() && as.tick(2000).empty(), "disabled saves nothing");
    std::printf("autosave: interval, change detection, recording guard, rotation, recovery OK\n"); }

  // 16. Non-Airwindows inserts (stand-in for hosted VST3): process, session round trip via factory
  { struct Gain2 : InsertProcessor {  // doubles the signal; state blob = its own setting
      std::string n = "TestGain"; std::vector<FxParamInfo> ps{{"Amount", "", 0.5f}}; std::atomic<float> v{0.5f}; bool bp = false; std::string st;
      const std::string& name() const override { return n; }
      std::string sessionId() const override { return "test:gain"; }
      int numParams() const override { return 1; } const std::vector<FxParamInfo>& params() const override { return ps; }
      void setParam(int, float x) override { v = x; } float getParam(int) const override { return v; }
      std::string paramDisplay(int) override { return "x"; } void setBypass(bool b) override { bp = b; } bool bypassed() const override { return bp; }
      std::string saveState() override { return "state-" + std::to_string(int(v * 100)); }
      void loadState(const std::string& s) override { st = s; v = std::stoi(s.substr(6)) / 100.f; }
      void process(float* l, float* r, int n) override { for (int i = 0; i < n; ++i) { l[i] *= 2 * v; r[i] *= 2 * v; } } };
    auto dir = tmpDir(); Engine a(SR); a.setInsertFactory([](const std::string& id, double, int) -> std::unique_ptr<InsertProcessor> { return id == "test:gain" ? std::make_unique<Gain2>() : nullptr; });
    a.track(0).inputL = 0; a.track(0).armed = true; a.track(0).pan = -1.f; auto g = std::make_unique<Gain2>(); g->v = 0.25f; a.setInsertProcessor(0, 0, std::move(g));
    long k = 0; auto out = stream(a, k, 400); CHECK(std::fabs(out[300] - sigAt(300) * 0.5f) < 1e-6f, "hosted insert processes audio");
    CHECK(saveSession(a, dir + "/h.airdaw").ok, "save hosted");
    Engine b(SR); b.setInsertFactory(a.insertFactory()); auto lr = loadSession(b, dir + "/h.airdaw");
    CHECK(lr.ok && lr.warnings.empty() && b.insertAt(0, 0) && std::fabs(b.insertAt(0, 0)->getParam(0) - 0.25f) < 1e-6f, "hosted insert restored from state blob");
    Engine c(SR); auto lr2 = loadSession(c, dir + "/h.airdaw"); CHECK(lr2.ok && !lr2.warnings.empty(), "no factory -> warning only");
    std::printf("hosted-insert interface: processing, state blob, factory restore OK\n"); }

  // 17. Multi-core: output bit-identical for any thread count, plus speed-up, pool idle/wake, and recording under load
  { auto build = [&](Engine& e) {
      const char* chain[4] = {"Console7Channel", "Density2", "ToTape8", "Pressure5"};
      for (int t = 0; t < 24; ++t) { e.track(t).inputL = t % 8; e.track(t).armed = true; e.track(t).stereo = (t % 2); e.track(t).route = t % 5; e.track(t).pan = (t % 7 - 3) / 3.f;
        for (int s2 = 0; s2 < 4; ++s2) e.setInsert(t, s2, chain[s2]); }
      for (int b = 0; b < 4; ++b) { e.setInsert(100 + b, 0, "Console7Buss"); e.setInsert(100 + b, 1, "Density2"); }
      e.setInsert(200, 0, "Console7Buss"); e.setInsert(200, 1, "ADClip8"); };
    auto render = [&](Engine& e, int blocks, std::vector<float>* keep, double* avgMs, double* worstMs) {
      std::vector<std::vector<float>> in(8, std::vector<float>(N)), out(2, std::vector<float>(N));
      const float* ip[8]; float* op[2] = {out[0].data(), out[1].data()};
      for (int c = 0; c < 8; ++c) ip[c] = in[c].data();
      double total = 0, worst = 0;
      for (int b = 0; b < blocks; ++b) {
        for (int c = 0; c < 8; ++c) for (int i = 0; i < N; ++i) in[c][i] = 0.3f * std::sin(2 * M_PI * (200 + 150 * c) * (b * N + i) / SR);
        auto a = std::chrono::steady_clock::now(); e.process(ip, 8, op, 2, N);
        double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a).count(); total += ms; worst = std::max(worst, ms);
        if (keep) { keep->insert(keep->end(), out[0].begin(), out[0].end()); keep->insert(keep->end(), out[1].begin(), out[1].end()); }
      }
      if (avgMs) *avgMs = total / blocks; if (worstMs) *worstMs = worst; };
    std::vector<float> ref, par;
    // Several Airwindows effects seed their dither from rand() at construction, so seed it identically per run.
    { seedFxRandom(1234); Engine e(SR); build(e); render(e, 300, &ref, nullptr, nullptr); }
    { seedFxRandom(1234); Engine e(SR); build(e); e.setWorkerThreads(3); render(e, 300, &par, nullptr, nullptr); }
    CHECK(ref.size() == par.size() && std::memcmp(ref.data(), par.data(), ref.size() * sizeof(float)) == 0, "multi-thread output differs from single-thread");
    if (ref.size() == par.size() && std::memcmp(ref.data(), par.data(), ref.size() * sizeof(float)) == 0) std::printf("multicore: output bit-identical with 0 and 3 workers over %zu samples\n", ref.size());
    for (int w : {0, 1, -1}) {
      Engine e(SR); build(e); e.setWorkerThreads(w); double avg, worst; render(e, kQuick ? 5 : 200, nullptr, nullptr, nullptr); render(e, kQuick ? 20 : 2000, nullptr, &avg, &worst);
      std::printf("  workers=%d (threads incl. audio: %d): avg %.3f ms/block, worst %.3f ms, budget %.3f ms -> %.0f%% of budget\n",
                  w, e.workerThreads() + 1, avg, worst, 1000.0 * N / SR, 100 * avg / (1000.0 * N / SR)); }
    // idle -> park -> wake: workers must resume after a long pause
    { Engine e(SR); build(e); e.setWorkerThreads(2); std::vector<float> a1, a2; render(e, 20, nullptr, nullptr, nullptr);
      std::this_thread::sleep_for(std::chrono::milliseconds(600)); double avg; render(e, 50, nullptr, &avg, nullptr); CHECK(avg < 5.0, "pool did not wake after idle (avg %.2f ms)", avg); }
    // recording from many threads at once
    { Engine e(SR); auto dir = tmpDir(); for (int t = 0; t < 8; ++t) { e.track(t).inputL = t; e.track(t).armed = true; e.setInsert(t, 0, "Density2"); e.track(t).name = "T" + std::to_string(t); }
      e.setWorkerThreads(2); e.startRecording(dir);
      std::vector<std::vector<float>> in(8, std::vector<float>(N)), out(2, std::vector<float>(N)); const float* ip[8]; float* op[2] = {out[0].data(), out[1].data()};
      for (int c = 0; c < 8; ++c) ip[c] = in[c].data();
      for (int b = 0; b < (kQuick ? 300 : 1500); ++b) { for (int c = 0; c < 8; ++c) for (int i = 0; i < N; ++i) in[c][i] = 0.1f * (c + 1) * std::sin(2 * M_PI * 440.0 * (b * N + i) / SR); e.process(ip, 8, op, 2, N); }
      e.stopRecording(); e.process(ip, 8, op, 2, N); e.flushRecording(); auto f = e.pollFinishedTakes();
      CHECK(f.size() == 8, "recorded takes=%zu", f.size()); bool ok = f.size() == 8;
      for (auto& x : f) { WavData w; ok &= readWav(x.path, w) && w.left.size() == (kQuick ? 300u : 1500u) * N; int c = x.track;
        for (size_t i = 0; ok && i < w.left.size(); ++i) { float want = 0.1f * (c + 1) * std::sin(2 * M_PI * 440.0 * (double)i / SR); if (std::fabs(w.left[i] - want) > 1e-6f) { ok = false; } } }
      CHECK(ok, "parallel recording content"); std::printf("multicore: 8 tracks recorded in parallel, all bit-accurate\n"); } }

  // 18. Work pool stress: jobs of alternating sizes, 1..3 workers, every result checked
  { long bad = 0; int iters = kQuick ? 1500 : 20000;
    for (int workers : {1, 2, 3}) { WorkPool p; p.start(workers); std::vector<int> in(24), out(24);
      struct Job { int base; std::vector<int>* in; std::vector<int>* out; };
      for (int it = 0; it < iters; ++it) { int n = (it % 3 == 0) ? 4 : 24; for (int i = 0; i < 24; ++i) in[i] = it * 100 + i;
        Job j{it, &in, &out}; p.run(n, [](void* c, int i) { auto* jj = (Job*)c; (*jj->out)[i] = (*jj->in)[i] + jj->base; }, &j);
        for (int i = 0; i < n; ++i) bad += (out[i] != in[i] + it); } }
    CHECK(bad == 0, "work pool produced %ld wrong results", bad); if (!bad) std::printf("work pool: %d jobs x 3 configurations, no wrong results\n", iters * 3); }

  // 9. Load benchmark: 24 tracks x 4 inserts + 4 buses x 2 + master x 2, 96 kHz, 64-sample blocks
  { Engine e(SR);
    const char* chain[4] = {"Console7Channel", "Density2", "ToTape8", "Pressure5"};
    for (int t = 0; t < 24; ++t) { e.track(t).inputL = t % 8; e.track(t).armed = true; e.track(t).stereo = (t % 2); e.track(t).route = 1 + t % 4;
      for (int s = 0; s < 4; ++s) e.setInsert(t, s, chain[s]); }
    for (int b = 0; b < 4; ++b) { e.setInsert(100 + b, 0, "Console7Buss"); e.setInsert(100 + b, 1, "Density2"); }
    e.setInsert(200, 0, "Console7Buss"); e.setInsert(200, 1, "ADClip8");
    std::vector<std::vector<float>> in(8, std::vector<float>(N)), out(2, std::vector<float>(N));
    const float* ip[8]; float* op[2] = {out[0].data(), out[1].data()};
    for (int c = 0; c < 8; ++c) ip[c] = in[c].data();
    int blocks = kQuick ? 60 : 3000;
    auto t0 = std::chrono::steady_clock::now(); double worst = 0;
    for (int b = 0; b < blocks; ++b) {
      for (int c = 0; c < 8; ++c) for (int i = 0; i < N; ++i) in[c][i] = 0.3f * std::sin(2 * M_PI * (200 + 150 * c) * (b * N + i) / SR);
      auto a = std::chrono::steady_clock::now();
      e.process(ip, 8, op, 2, N);
      worst = std::max(worst, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a).count());
    }
    double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    double budget = 1000.0 * N / SR;
    std::printf("FULL LOAD (24 trk x4 inserts + 4 bus x2 + master x2 = 108 inserts): avg %.3f ms/block, worst %.3f ms, budget %.3f ms -> avg DSP %.1f%%\n",
                ms / blocks, worst, budget, 100.0 * (ms / blocks) / budget);
    CHECK(std::isfinite(out[0][0]), "bench finite"); }

  // 10. Per-effect cost (one stereo instance, 96 kHz, 64-sample blocks) for the benchmark chain
  for (const char* nm : {"Console7Channel", "Density2", "ToTape8", "Pressure5", "Console7Buss", "ADClip8"}) {
    auto f = FxInstance::create(nm, SR); std::vector<float> l(N, 0.2f), r(N, 0.2f);
    for (int i = 0; i < N; ++i) l[i] = r[i] = 0.3f * std::sin(i * 0.1f);
    auto t0 = std::chrono::steady_clock::now();
    for (int b = 0; b < (kQuick ? 50 : 5000); ++b) f->process(l.data(), r.data(), N);
    double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count() / (kQuick ? 50 : 5000);
    std::printf("  %-16s %6.2f us/block  (%.2f%% of one core)\n", nm, us, 100 * us / (1e6 * N / SR));
  }
  for (auto& d : g_tmpDirs) std::filesystem::remove_all(d);  // test recordings are large; never leave them behind
  std::printf(failures ? "\n%d FAILURE(S)\n" : "\nALL TESTS PASSED\n", failures);
  return failures ? 1 : 0;
}

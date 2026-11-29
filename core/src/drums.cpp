#include "airdaw/drums.h"
#include <algorithm>
#include <cmath>
#include <functional>
#include <map>

namespace airdaw {

// ---------------------------------------------------------------- arrangement
std::vector<DrumNote> DrumSong::flatten(const std::vector<double>& beatsAtBar, const std::vector<int>& bpbAtBar) const {
  std::vector<DrumNote> out;
  if (mode == Timeline) out = timeline;
  else {
    auto beatOf = [&](int bar) {
      if (bar < (int)beatsAtBar.size()) return beatsAtBar[(size_t)bar];
      const int last = (int)beatsAtBar.size() - 1;
      return last < 0 ? bar * 4.0 : beatsAtBar.back() + (double)(bar - last) * (bpbAtBar.empty() ? 4 : bpbAtBar.back());
    };
    auto bpbOf = [&](int bar) { return bar < (int)bpbAtBar.size() ? bpbAtBar[(size_t)bar] : bpbAtBar.empty() ? 4 : bpbAtBar.back(); };
    for (auto& pl : placements) {
      if (pl.pattern < 0 || pl.pattern >= (int)patterns.size() || pl.bar < 0) continue;
      const auto& p = patterns[(size_t)pl.pattern];
      const double start = beatOf(pl.bar), len = (double)std::max(1, p.bars) * bpbOf(pl.bar);
      for (auto n : p.notes)
        if (n.beat >= 0.0 && n.beat < len) { n.beat += start; out.push_back(n); }
    }
  }
  std::stable_sort(out.begin(), out.end(), [](const DrumNote& a, const DrumNote& b) { return a.beat < b.beat; });
  out.erase(std::remove_if(out.begin(), out.end(), [](const DrumNote& n) { return n.pad < 0 || n.pad >= kDrumPads || n.beat < 0.0; }), out.end());
  return out;
}

int defaultDrumNote(int pad) {
  // kick, snare, clap, closed hat, open hat, low / mid / high tom, rim, cowbell, crash, ride, shaker, clave, conga, perc
  static const int notes[kDrumPads] = {36, 38, 39, 42, 46, 41, 45, 48, 37, 56, 49, 51, 70, 75, 63, 54};
  return pad >= 0 && pad < kDrumPads ? notes[pad] : -1;
}

// ---------------------------------------------------------------- synthesis
namespace {
constexpr double kTau = 6.283185307179586;

struct Noise {
  uint32_t s;
  explicit Noise(uint32_t seed) : s(seed * 2654435761u + 12345u) {}
  float operator()() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return (float)((double)s / 2147483648.0 - 1.0); }
};

// RBJ biquad
struct Biquad {
  double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
  static Biquad make(int type, double f, double q, double sr) {  // 0 LP, 1 HP, 2 BP
    Biquad b; f = std::min(f, sr * 0.45);
    const double w = kTau * f / sr, c = std::cos(w), al = std::sin(w) / (2.0 * q), a0 = 1.0 + al;
    if (type == 0) { b.b0 = (1 - c) / 2; b.b1 = 1 - c; b.b2 = (1 - c) / 2; }
    else if (type == 1) { b.b0 = (1 + c) / 2; b.b1 = -(1 + c); b.b2 = (1 + c) / 2; }
    else { b.b0 = al; b.b1 = 0; b.b2 = -al; }
    b.a1 = -2 * c; b.a2 = 1 - al;
    b.b0 /= a0; b.b1 /= a0; b.b2 /= a0; b.a1 /= a0; b.a2 /= a0;
    return b;
  }
  float operator()(float x) { const double y = b0 * x + z1; z1 = b1 * x - a1 * y + z2; z2 = b2 * x - a2 * y; return (float)y; }
};

// The six detuned square waves of a classic analog hi-hat / cymbal, summed (metallic, no clear pitch).
struct Metal {
  double ph[6] = {0, 0.1, 0.27, 0.43, 0.61, 0.83};
  double f[6] = {205.3, 304.4, 369.6, 522.7, 540.0, 800.0};
  float next(double sr, double scale) {
    float s = 0.f;
    for (int i = 0; i < 6; ++i) { ph[i] += f[i] * scale / sr; ph[i] -= std::floor(ph[i]); s += ph[i] < 0.5 ? 1.f : -1.f; }
    return s / 6.f;
  }
};

struct Ctx {
  double sr;
  std::vector<float> o;
  Ctx(double rate, double seconds) : sr(rate), o((size_t)std::max(1.0, seconds * rate), 0.f) {}
  size_t n() const { return o.size(); }
  double t(size_t i) const { return (double)i / sr; }
};

void kick(Ctx& c, double f0, double f1, double pitchTau, double ampTau, double click, double drive) {
  double ph = 0; Noise nz(1);
  for (size_t i = 0; i < c.n(); ++i) {
    const double t = c.t(i), f = f1 + (f0 - f1) * std::exp(-t / pitchTau);
    ph += f / c.sr;
    double v = std::sin(kTau * ph) * std::exp(-t / ampTau);
    v += click * std::exp(-t / 0.0015) * nz();
    c.o[i] = (float)(drive > 0 ? std::tanh(v * (1.0 + drive)) / std::tanh(1.0 + drive) : v);
  }
}
void snare(Ctx& c, double f1, double f2, double toneTau, double noiseTau, double noiseMix, double bp, double q) {
  Noise nz(2); auto f = Biquad::make(2, bp, q, c.sr); auto hp = Biquad::make(1, 900, 0.7, c.sr);
  double p1 = 0, p2 = 0;
  for (size_t i = 0; i < c.n(); ++i) {
    const double t = c.t(i);
    p1 += f1 * (1.0 + 0.3 * std::exp(-t / 0.01)) / c.sr; p2 += f2 / c.sr;
    const double tone = (std::sin(kTau * p1) * 0.6 + std::sin(kTau * p2) * 0.4) * std::exp(-t / toneTau);
    const double ns = hp(f(nz())) * 3.0 * std::exp(-t / noiseTau);
    c.o[i] = (float)(tone * (1.0 - noiseMix) + ns * noiseMix);
  }
}
void clap(Ctx& c, int bursts, double spacing, double tau, double bp) {
  Noise nz(3); auto f = Biquad::make(2, bp, 1.2, c.sr);
  for (size_t i = 0; i < c.n(); ++i) {
    const double t = c.t(i);
    double env = 0;
    for (int b = 0; b < bursts; ++b) { const double tb = t - b * spacing; if (tb >= 0) env = std::max(env, std::exp(-tb / (b == bursts - 1 ? tau : 0.007))); }
    c.o[i] = (float)(f(nz()) * 4.0 * env);
  }
}
void hat(Ctx& c, double tau, double cut, double metalMix, double scale) {
  Noise nz(4); Metal m; auto hp = Biquad::make(1, cut, 0.8, c.sr); auto bp = Biquad::make(2, cut * 1.3, 0.9, c.sr);
  for (size_t i = 0; i < c.n(); ++i) {
    const double t = c.t(i), env = std::exp(-t / tau) * std::min(1.0, t / 0.0005);
    const double raw = m.next(c.sr, scale) * metalMix + nz() * (1.0 - metalMix);
    c.o[i] = (float)(hp(bp(raw)) * 2.5 * env);
  }
}
void tom(Ctx& c, double f0, double f1, double tau, double noise) {
  Noise nz(5); double ph = 0; auto lp = Biquad::make(0, 3000, 0.7, c.sr);
  for (size_t i = 0; i < c.n(); ++i) {
    const double t = c.t(i), f = f1 + (f0 - f1) * std::exp(-t / 0.05);
    ph += f / c.sr;
    c.o[i] = (float)((std::sin(kTau * ph) + noise * lp(nz()) * std::exp(-t / 0.02)) * std::exp(-t / tau));
  }
}
void rim(Ctx& c, double f, double tau) {
  Noise nz(6); double ph = 0; auto bp = Biquad::make(2, f * 2.0, 3.0, c.sr);
  for (size_t i = 0; i < c.n(); ++i) {
    const double t = c.t(i); ph += f / c.sr;
    c.o[i] = (float)((std::sin(kTau * ph) * 0.7 + bp(nz()) * 2.0) * std::exp(-t / tau));
  }
}
void cowbell(Ctx& c, double fa, double fb, double tau) {
  double pa = 0, pb = 0; auto bp = Biquad::make(2, 2600, 1.4, c.sr);
  for (size_t i = 0; i < c.n(); ++i) {
    const double t = c.t(i); pa += fa / c.sr; pb += fb / c.sr; pa -= std::floor(pa); pb -= std::floor(pb);
    const double sq = (pa < 0.5 ? 1 : -1) + (pb < 0.5 ? 1 : -1);
    const double env = t < 0.012 ? 1.0 : 0.55 * std::exp(-(t - 0.012) / tau) + 0.45 * std::exp(-(t - 0.012) / 0.015);
    c.o[i] = (float)(bp((float)sq) * 1.5 * env);
  }
}
void cymbal(Ctx& c, double tau, double cut, double bell) {
  Noise nz(7); Metal m; auto hp = Biquad::make(1, cut, 0.7, c.sr); double pb = 0;
  for (size_t i = 0; i < c.n(); ++i) {
    const double t = c.t(i);
    pb += 3150.0 / c.sr;
    const double raw = m.next(c.sr, 4.0) * 0.6 + nz() * 0.4 + bell * std::sin(kTau * pb) * std::exp(-t / (tau * 0.5));
    c.o[i] = (float)(hp((float)raw) * 1.6 * std::exp(-t / tau) * std::min(1.0, t / 0.001));
  }
}
void shaker(Ctx& c, double attack, double tau) {
  Noise nz(8); auto hp = Biquad::make(1, 5000, 0.7, c.sr);
  for (size_t i = 0; i < c.n(); ++i) {
    const double t = c.t(i), env = t < attack ? t / attack : std::exp(-(t - attack) / tau);
    c.o[i] = (float)(hp(nz()) * 1.4 * env);
  }
}
void clave(Ctx& c, double f, double tau) {
  double ph = 0;
  for (size_t i = 0; i < c.n(); ++i) { const double t = c.t(i); ph += f / c.sr; c.o[i] = (float)(std::sin(kTau * ph) * std::exp(-t / tau)); }
}
void conga(Ctx& c, double f0, double f1, double tau) {
  double ph = 0;
  for (size_t i = 0; i < c.n(); ++i) {
    const double t = c.t(i), f = f1 + (f0 - f1) * std::exp(-t / 0.008);
    ph += f / c.sr; c.o[i] = (float)((std::sin(kTau * ph) + 0.2 * std::sin(2 * kTau * ph)) * std::exp(-t / tau));
  }
}
void zap(Ctx& c, double f0, double f1, double tau) {
  double ph = 0;
  for (size_t i = 0; i < c.n(); ++i) {
    const double t = c.t(i), f = f1 + (f0 - f1) * std::exp(-t / 0.02);
    ph += f / c.sr; c.o[i] = (float)(std::sin(kTau * ph) * std::exp(-t / tau));
  }
}
void tambourine(Ctx& c, double tau) {
  Noise nz(9); Metal m; auto hp = Biquad::make(1, 6500, 0.7, c.sr);
  for (size_t i = 0; i < c.n(); ++i) {
    const double t = c.t(i);
    const double jingle = 0.6 + 0.4 * std::sin(kTau * 38.0 * t);
    c.o[i] = (float)(hp(m.next(c.sr, 9.0) * 0.5f + nz() * 0.5f) * 1.8 * jingle * std::exp(-t / tau) * std::min(1.0, t / 0.002));
  }
}

// Lo-fi: sample-and-hold to a low rate, fewer bits, a little saturation.
void crush(Ctx& c, double rate, int bits) {
  const double step = c.sr / rate; double acc = 0; float held = 0;
  const float q = (float)(1 << (bits - 1));
  for (size_t i = 0; i < c.n(); ++i) {
    if ((acc += 1.0) >= step || i == 0) { acc -= step; held = std::round(c.o[i] * q) / q; }
    c.o[i] = (float)std::tanh(held * 1.3);
  }
}

void finish(Ctx& c, double level) {
  float pk = 0; for (float v : c.o) pk = std::max(pk, std::abs(v));
  const float g = pk > 0 ? (float)(level / pk) : 1.f;
  for (auto& v : c.o) v *= g;
  // trim the silent tail, then a short fade so the end never clicks
  size_t end = c.o.size(); while (end > 1 && std::abs(c.o[end - 1]) < 0.0003f) --end;
  c.o.resize(std::max<size_t>(end, 16));
  const size_t fade = std::min(c.o.size() / 4, (size_t)(c.sr * 0.004));
  for (size_t i = 0; i < fade; ++i) c.o[c.o.size() - 1 - i] *= (float)i / (float)fade;
}

using Maker = std::function<void(Ctx&)>;
struct Sound { const char* name; double seconds; double level; Maker make; };

// The 16 sounds of each kit, in pad order: kick, snare, clap, closed hat, open hat, low / mid / high tom, rim,
// cowbell, crash, ride, shaker, clave, conga, percussion.
const std::map<std::string, std::vector<Sound>>& kitTable() {
  static const std::map<std::string, std::vector<Sound>> t = {
      {"Analog", {  // deep and round, long kick
         {"Kick", 1.4, 0.95, [](Ctx& c) { kick(c, 140, 48, 0.025, 0.45, 0.15, 0.3); }},
         {"Snare", 0.5, 0.9, [](Ctx& c) { snare(c, 238, 476, 0.06, 0.12, 0.6, 4200, 0.8); }},
         {"Clap", 0.6, 0.9, [](Ctx& c) { clap(c, 4, 0.011, 0.13, 1200); }},
         {"Closed Hat", 0.2, 0.75, [](Ctx& c) { hat(c, 0.035, 7000, 0.8, 1.6); }},
         {"Open Hat", 1.0, 0.7, [](Ctx& c) { hat(c, 0.3, 7000, 0.8, 1.6); }},
         {"Low Tom", 1.0, 0.9, [](Ctx& c) { tom(c, 120, 85, 0.35, 0.1); }},
         {"Mid Tom", 0.9, 0.9, [](Ctx& c) { tom(c, 175, 125, 0.3, 0.1); }},
         {"High Tom", 0.8, 0.9, [](Ctx& c) { tom(c, 250, 180, 0.25, 0.1); }},
         {"Rim", 0.15, 0.85, [](Ctx& c) { rim(c, 1700, 0.012); }},
         {"Cowbell", 0.8, 0.8, [](Ctx& c) { cowbell(c, 540, 800, 0.18); }},
         {"Crash", 3.0, 0.7, [](Ctx& c) { cymbal(c, 0.9, 4500, 0.0); }},
         {"Ride", 3.0, 0.6, [](Ctx& c) { cymbal(c, 1.1, 6000, 0.35); }},
         {"Shaker", 0.3, 0.7, [](Ctx& c) { shaker(c, 0.02, 0.06); }},
         {"Clave", 0.2, 0.85, [](Ctx& c) { clave(c, 2500, 0.025); }},
         {"Conga", 0.6, 0.9, [](Ctx& c) { conga(c, 380, 330, 0.18); }},
         {"Maracas", 0.15, 0.7, [](Ctx& c) { shaker(c, 0.003, 0.03); }}}},
      {"Punch", {  // tight and bright
         {"Kick", 0.7, 0.95, [](Ctx& c) { kick(c, 260, 55, 0.012, 0.22, 0.5, 0.9); }},
         {"Snare", 0.45, 0.9, [](Ctx& c) { snare(c, 190, 330, 0.05, 0.16, 0.75, 6000, 0.6); }},
         {"Clap", 0.5, 0.9, [](Ctx& c) { clap(c, 3, 0.009, 0.1, 1500); }},
         {"Closed Hat", 0.15, 0.75, [](Ctx& c) { hat(c, 0.025, 8500, 0.5, 2.0); }},
         {"Open Hat", 0.9, 0.7, [](Ctx& c) { hat(c, 0.22, 8500, 0.5, 2.0); }},
         {"Low Tom", 0.7, 0.9, [](Ctx& c) { tom(c, 140, 95, 0.22, 0.25); }},
         {"Mid Tom", 0.6, 0.9, [](Ctx& c) { tom(c, 200, 140, 0.2, 0.25); }},
         {"High Tom", 0.5, 0.9, [](Ctx& c) { tom(c, 280, 200, 0.18, 0.25); }},
         {"Rim", 0.12, 0.85, [](Ctx& c) { rim(c, 1900, 0.008); }},
         {"Cowbell", 0.6, 0.8, [](Ctx& c) { cowbell(c, 587, 845, 0.12); }},
         {"Crash", 2.5, 0.7, [](Ctx& c) { cymbal(c, 0.7, 5000, 0.0); }},
         {"Ride", 2.5, 0.6, [](Ctx& c) { cymbal(c, 0.9, 7000, 0.5); }},
         {"Shaker", 0.25, 0.7, [](Ctx& c) { shaker(c, 0.012, 0.05); }},
         {"Clave", 0.15, 0.85, [](Ctx& c) { clave(c, 2800, 0.018); }},
         {"Conga", 0.5, 0.9, [](Ctx& c) { conga(c, 420, 360, 0.14); }},
         {"Tambourine", 0.5, 0.7, [](Ctx& c) { tambourine(c, 0.12); }}}},
      {"Electro", {  // synthetic, zappy
         {"Kick", 0.9, 0.95, [](Ctx& c) { kick(c, 400, 45, 0.008, 0.3, 0.3, 2.0); }},
         {"Snare", 0.35, 0.9, [](Ctx& c) { snare(c, 300, 600, 0.03, 0.09, 0.85, 3000, 1.5); }},
         {"Clap", 0.4, 0.9, [](Ctx& c) { clap(c, 5, 0.006, 0.08, 2000); }},
         {"Closed Hat", 0.1, 0.75, [](Ctx& c) { hat(c, 0.015, 10000, 0.9, 2.6); }},
         {"Open Hat", 0.6, 0.7, [](Ctx& c) { hat(c, 0.15, 9000, 0.9, 2.6); }},
         {"Low Tom", 0.6, 0.9, [](Ctx& c) { zap(c, 400, 90, 0.2); }},
         {"Mid Tom", 0.5, 0.9, [](Ctx& c) { zap(c, 600, 140, 0.17); }},
         {"High Tom", 0.4, 0.9, [](Ctx& c) { zap(c, 900, 210, 0.14); }},
         {"Rim", 0.1, 0.85, [](Ctx& c) { rim(c, 2400, 0.006); }},
         {"Cowbell", 0.4, 0.8, [](Ctx& c) { cowbell(c, 700, 1050, 0.08); }},
         {"Crash", 1.8, 0.7, [](Ctx& c) { cymbal(c, 0.5, 6000, 0.2); }},
         {"Ride", 1.8, 0.6, [](Ctx& c) { cymbal(c, 0.6, 8000, 0.7); }},
         {"Shaker", 0.2, 0.7, [](Ctx& c) { shaker(c, 0.005, 0.04); }},
         {"Blip", 0.12, 0.85, [](Ctx& c) { clave(c, 1200, 0.03); }},
         {"Zap", 0.3, 0.9, [](Ctx& c) { zap(c, 3500, 120, 0.08); }},
         {"Laser", 0.5, 0.9, [](Ctx& c) { zap(c, 6000, 300, 0.15); }}}},
      {"Lo-Fi", {  // the Analog kit, crunched
         {"Kick", 1.0, 0.95, [](Ctx& c) { kick(c, 120, 50, 0.03, 0.3, 0.1, 0.6); crush(c, 12000, 8); }},
         {"Snare", 0.45, 0.9, [](Ctx& c) { snare(c, 220, 440, 0.05, 0.1, 0.65, 3500, 0.8); crush(c, 11025, 8); }},
         {"Clap", 0.5, 0.9, [](Ctx& c) { clap(c, 4, 0.012, 0.11, 1100); crush(c, 11025, 7); }},
         {"Closed Hat", 0.15, 0.75, [](Ctx& c) { hat(c, 0.03, 5000, 0.6, 1.4); crush(c, 16000, 8); }},
         {"Open Hat", 0.8, 0.7, [](Ctx& c) { hat(c, 0.25, 5000, 0.6, 1.4); crush(c, 16000, 8); }},
         {"Low Tom", 0.8, 0.9, [](Ctx& c) { tom(c, 110, 80, 0.3, 0.15); crush(c, 11025, 8); }},
         {"Mid Tom", 0.7, 0.9, [](Ctx& c) { tom(c, 160, 115, 0.26, 0.15); crush(c, 11025, 8); }},
         {"High Tom", 0.6, 0.9, [](Ctx& c) { tom(c, 230, 165, 0.22, 0.15); crush(c, 11025, 8); }},
         {"Rim", 0.12, 0.85, [](Ctx& c) { rim(c, 1500, 0.012); crush(c, 11025, 6); }},
         {"Cowbell", 0.6, 0.8, [](Ctx& c) { cowbell(c, 520, 780, 0.15); crush(c, 11025, 7); }},
         {"Crash", 2.0, 0.7, [](Ctx& c) { cymbal(c, 0.7, 3500, 0.0); crush(c, 14000, 8); }},
         {"Ride", 2.0, 0.6, [](Ctx& c) { cymbal(c, 0.8, 4500, 0.3); crush(c, 14000, 8); }},
         {"Shaker", 0.25, 0.7, [](Ctx& c) { shaker(c, 0.015, 0.05); crush(c, 12000, 7); }},
         {"Clave", 0.15, 0.85, [](Ctx& c) { clave(c, 2300, 0.025); crush(c, 11025, 6); }},
         {"Conga", 0.5, 0.9, [](Ctx& c) { conga(c, 360, 310, 0.16); crush(c, 11025, 8); }},
         {"Vinyl Snap", 0.12, 0.8, [](Ctx& c) { clap(c, 1, 0.0, 0.015, 2500); crush(c, 8000, 5); }}}},
  };
  return t;
}
}  // namespace

const std::vector<SynthKit>& synthKits() {
  static const std::vector<SynthKit> kits = [] {
    std::vector<SynthKit> v;
    for (const char* k : {"Analog", "Punch", "Electro", "Lo-Fi"}) {
      SynthKit s; s.name = k;
      for (auto& snd : kitTable().at(k)) s.sounds.push_back(snd.name);
      v.push_back(std::move(s));
    }
    return v;
  }();
  return kits;
}

bool synthDrum(const std::string& kit, const std::string& sound, double sr, DrumSample& out) {
  auto it = kitTable().find(kit);
  if (it == kitTable().end() || sr <= 0) return false;
  for (auto& s : it->second)
    if (sound == s.name) {
      Ctx c(sr, s.seconds);
      s.make(c);
      finish(c, s.level);
      out.l = std::move(c.o); out.r.clear(); out.source = "synth:" + kit + "/" + sound;
      return true;
    }
  return false;
}

}  // namespace airdaw

// Automation: a mixer control's value over song time (fader, trim, pan, chain mix, or a plugin parameter).
// The engine plays the lanes while the transport runs; the UI records them (see the app's AutomationRecorder).
// An Automation set is immutable once published (Engine::setAutomation copies it in); the audio thread reads it.
#pragma once
#include <cstdint>
#include <vector>

namespace airdaw {

class InsertProcessor;

enum class AutoParam : int { Gain = 0, Trim = 1, Pan = 2, ChainMix = 3, Insert = 4 };

struct AutoPoint { int64_t t = 0; float v = 0.f; };  // song position (samples), value in the control's own units

struct AutoLane {
  int channelId = 0;                      // 0..23 tracks, 100..103 buses, 200 master
  AutoParam what = AutoParam::Gain;       // Gain / Trim in dB, Pan -1..1, ChainMix 0..1, Insert 0..1 (normalised)
  const InsertProcessor* fx = nullptr;    // Insert: the plugin instance (it follows the plugin when the chain is reordered)
  int param = -1;                         // Insert: parameter index
  std::vector<AutoPoint> points;          // sorted by t
  bool on = true;                         // played back
  bool writing = false;                   // being recorded right now: not played back

  bool sameTarget(int ch, AutoParam w, const InsertProcessor* f, int p) const {
    return channelId == ch && what == w && (w != AutoParam::Insert || (fx == f && param == p));
  }
  // The value at position t: linear between points, held before the first and after the last. points must not be empty.
  float valueAt(int64_t t) const;
};

struct Automation {
  std::vector<AutoLane> lanes;
  const AutoLane* find(int ch, AutoParam w, const InsertProcessor* f = nullptr, int p = -1) const;
  AutoLane* find(int ch, AutoParam w, const InsertProcessor* f = nullptr, int p = -1);
};

// One recording pass: the points of `lane` in [from, to] are replaced by `pass` (sorted, inside [from, to]). Where the
// lane already had a curve, its old values just outside the pass are kept, so it carries on as before after `to`.
void mergeAutomationPass(AutoLane& lane, int64_t from, int64_t to, const std::vector<AutoPoint>& pass);

}  // namespace airdaw

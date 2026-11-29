// Records automation from the mixer's controls (faders, trim and pan, chain mix, plugin knobs), Latch style:
// right-click a control > Record automation arms it; while the song plays, the first move starts writing and it keeps
// writing the control's value (moved or not) until playback stops. Each pass replaces that stretch of the lane.
// The engine plays the lanes back (airdaw::Engine::setAutomation); this class only reads controls and publishes lanes.
#pragma once
#include <juce_gui_basics/juce_gui_basics.h>
#include "airdaw/engine.h"
#include "ui/AppCtx.h"
#include "ui/Widgets.h"

class AutomationRecorder : public ui::AutoHooks, private juce::Timer {
 public:
  explicit AutomationRecorder(ui::AppCtx& ctx);
  ~AutomationRecorder() override;
  std::function<void()> onChanged;  // a dot appeared / went (repaint the controls)

  int state(const ui::AutoTarget&) override;
  void menu(ui::DragControl&) override;
  void touched(const ui::AutoTarget&) override;
  void arm(const ui::AutoTarget& t) { Key k; if (keyOf(t, k)) { armed_.push_back(k); changed(); } }  // test hook
  void disarmAll() { armed_.clear(); passes_.clear(); changed(); }  // a new / loaded project

 private:
  struct Key {
    int ch = -1; airdaw::AutoParam what = airdaw::AutoParam::Gain; const airdaw::InsertProcessor* fx = nullptr; int param = -1;
    bool operator==(const Key& o) const { return ch == o.ch && what == o.what && fx == o.fx && param == o.param; }
  };
  struct Pass { Key key; juce::int64 from = 0, last = 0; std::vector<airdaw::AutoPoint> points; };
  bool keyOf(const ui::AutoTarget& t, Key& k) const;
  bool read(const Key& k, float& v) const;  // the control's current value in the engine
  bool alive(const Key& k) const;           // its channel / plugin still exists
  void timerCallback() override;
  void add(Pass& p, juce::int64 pos);
  void commit(Pass& p);                      // merges the pass into its lane
  void setWriting(const Key& k, bool on);
  void changed() { if (onChanged) onChanged(); }
  ui::AppCtx& ctx_;
  std::vector<Key> armed_;
  std::vector<Pass> passes_;
};

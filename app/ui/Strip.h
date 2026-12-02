// Mixer channel strips (mockup .st / .mst), wired to the real engine.
#pragma once
#include <array>
#include "AppCtx.h"
#include "airdaw/analysis.h"
#include "Widgets.h"
#include "../midi/MidiControl.h"

namespace ui {

// Small caption + amber value box (mockup .mrd div).
class MiniReadout : public juce::Component, public juce::SettableTooltipClient {
 public:
  explicit MiniReadout(juce::String cap) : cap_(std::move(cap)) {}
  void set(const juce::String& v, juce::Colour c = {}) { if (v != v_ || c != c_) { v_ = v; c_ = c; repaint(); } }
  void paint(juce::Graphics&) override;
  std::function<void()> onClick;
  void mouseUp(const juce::MouseEvent& e) override { if (onClick && e.mouseWasClicked()) onClick(); }
 private:
  juce::String cap_, v_; juce::Colour c_;
};

// Strip button with a drawn headphone icon (input monitoring on/off).
class MonitorButton : public juce::TextButton {
 public:
  void paintButton(juce::Graphics&, bool over, bool down) override;
};

// Track or bus strip. Drag it by its name plate onto another strip (tracks among tracks, buses among buses) to move it.
// The small X at a strip name's top-left: closes the track.
class CloseX : public juce::Component, public juce::SettableTooltipClient {
 public:
  CloseX() { setRepaintsOnMouseActivity(true); setMouseCursor(juce::MouseCursor::PointingHandCursor); }
  std::function<void()> onClick;
  void paint(juce::Graphics& g) override {
    const bool over = isMouseOver(), down = isMouseButtonDown();
    auto r = getLocalBounds().toFloat().reduced(1.f);
    if (over) { g.setColour(juce::Colour(0xffc0392b).withAlpha(down ? 0.95f : 0.8f)); g.fillEllipse(r); }
    const float k = r.getWidth() * 0.27f;
    const auto c = r.getCentre();
    g.setColour(over ? juce::Colours::white : juce::Colour(0xff1b1b1b).withAlpha(0.55f));
    g.drawLine(c.x - k, c.y - k, c.x + k, c.y + k, 1.5f);
    g.drawLine(c.x - k, c.y + k, c.x + k, c.y - k, 1.5f);
  }
  void mouseUp(const juce::MouseEvent& e) override {
    if (e.mouseWasClicked() && !e.mods.isPopupMenu() && getLocalBounds().contains(e.getPosition()) && onClick) onClick();
  }
};

class Strip : public juce::Component, public juce::DragAndDropTarget {
 public:
  Strip(AppCtx& ctx, int channelId);
  int id() const { return id_; }
  void sync();  // pull state + meters from the engine (~30x/s)
  void paint(juce::Graphics&) override;
  void paintOverChildren(juce::Graphics&) override;
  void resized() override;
  bool isInterestedInDragSource(const SourceDetails&) override;
  void itemDragMove(const SourceDetails& d) override { const int s = d.localPosition.x < getWidth() / 2 ? -1 : 1; if (s != dropSide_) { dropSide_ = s; repaint(); } }
  void itemDragExit(const SourceDetails&) override { dropSide_ = 0; repaint(); }
  void itemDropped(const SourceDetails&) override;
  static constexpr int kWidth = 128;
 private:
  void chooseInput();
  void chooseRoute();
  void chooseTake();
  AppCtx& ctx_;
  const int id_;
  NamePlate plate_;
  CloseX close_;  // tracks and MIDI tracks
  juce::TextButton chn_, in_, route_, m_{"M"}, s_{"S"}, t_{"T"}, r_{"R"}, pol_;
  MonitorButton mon_;
  GainKnob gain_;
  InsertSlot ins_;  // the one Inserts button: opens the channel's insert panel
  PanSlider pan_;
  FaderBlock fader_;
  int dropSide_ = 0;  // a strip dragged over this one: -1 goes before it, 1 after
};

// Correlation bar (mockup .hb under "Corr  -1 . 0 . +1").
class CorrBar : public juce::Component {
 public:
  void set(float c) { if (std::abs(c - c_) > 0.005f) { c_ = c; repaint(); } }
  void paint(juce::Graphics&) override;
 private:
  float c_ = 0.f;
};

// Master strip: insert grid, VU pair, loudness readouts (LUFS M/S/I, true peak, RMS, clip), correlation, fader.
class MasterStrip : public juce::Component {
 public:
  explicit MasterStrip(AppCtx& ctx);
  void sync();
  void setLoudness(const airdaw::LoudnessReadout& r);   // from the master analysis (MainComponent)
  std::function<void()> onResetLoudness;                // click on LUFS I / TRUE PK / CLIP
  void paint(juce::Graphics&) override;
  void resized() override;
  void setListenLayout(bool big) { fader_.bigReadout = big; dry_.bigReadout = big; resized(); }
  static constexpr int kWidth = 300;
 private:
  AppCtx& ctx_;
  NamePlate plate_;
  InsertSlot ins_;
  VuMeter vuL_{"VU L"}, vuR_{"VU R"};
  MiniReadout lm_{"LUFS M"}, ls_{"LUFS S"}, li_{"LUFS I"}, tp_{"TRUE PK"}, rms_{"RMS"}, clip_{"CLIP"};
  CorrBar corr_;
  bool showCorr_ = true;
  FaderBlock fader_;
  // The dry master (before the master inserts) and what leaves the master: Wet / Both / Dry.
  FaderBlock dry_;
  juce::TextButton dryPol_, wet_{"Wet"}, both_{"Both"}, dryOut_{"Dry"};
  float vuL = 0.f, vuR = 0.f;
  bool clipped_ = false;
};

}  // namespace ui

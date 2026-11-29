// The Export window: a small waveform of the song with start and end handles (drag them, Shift for fine moves, or
// type the times; the < > buttons move 10 ms), buttons to hear where it starts and where it stops, and what to
// export (mix and / or stems) and how (format, quality, sample rate, normalising, tail).
#pragma once
#include "../Export.h"
#include "AppCtx.h"
#include "Theme.h"

namespace ui {

class ExportWave : public juce::Component, public juce::SettableTooltipClient {
 public:
  ExportWave() { setTooltip("Drag the handles to set where the export starts and stops (Shift: fine). Click elsewhere to listen from there."); }
  void build(airdaw::Engine& e, juce::int64 songEnd);
  juce::int64 start = 0, end = 0, playhead = -1;
  double tail = 2.0, sr = 48000.0;
  std::function<void()> onChange;
  std::function<void(int which)> onReleased;   // 0 start, 1 end: a handle was let go
  std::function<void(juce::int64)> onClick;    // a click away from the handles: listen from there
  void paint(juce::Graphics&) override;
  void mouseDown(const juce::MouseEvent&) override;
  void mouseDrag(const juce::MouseEvent&) override;
  void mouseUp(const juce::MouseEvent&) override;
  void mouseMove(const juce::MouseEvent&) override;
 private:
  juce::Rectangle<float> area() const { return getLocalBounds().toFloat().reduced(8.f, 4.f).withTrimmedTop(14.f); }
  float xAt(double s) const { auto a = area(); return a.getX() + (float)(s / len_) * a.getWidth(); }
  double sampleAt(float x) const { auto a = area(); return juce::jlimit(0.0, len_, (double)(x - a.getX()) / a.getWidth() * len_); }
  int handleAt(float x) const;
  std::vector<float> peaks_;
  double len_ = 1.0;
  int drag_ = -1;          // which handle
  double dragFrom_ = 0, dragX_ = 0;
};

class ExportContent : public juce::Component, private juce::Timer {
 public:
  ExportContent(AppCtx& ctx, const exporter::Settings& s, juce::int64 songEnd, juce::String warning);
  ~ExportContent() override;
  std::function<void(const exporter::Settings&)> onExport;
  std::function<void()> onCancel;
  void paint(juce::Graphics&) override;
  void resized() override;
  void stopListening();
 private:
  void timerCallback() override;
  void rebuildQuality();
  void refresh();           // the times, length and notes
  void readControls();
  void listenFrom(juce::int64 pos, juce::int64 stopAt);
  void nudge(int which, double seconds);
  AppCtx& ctx_;
  exporter::Settings s_;
  juce::int64 songEnd_ = 0, loopIn_ = 0, loopOut_ = 0;
  double sr_ = 48000.0;
  juce::String warning_;
  ExportWave wave_;
  juce::Label startT_, endT_, length_, notes_;
  juce::TextButton startL_{"<"}, startR_{">"}, endL_{"<"}, endR_{">"};
  juce::TextButton playStart_, playEnd_, stop_, whole_, loop_, export_, cancel_;
  juce::ComboBox what_, format_, quality_, rate_, norm_, tail_;
  juce::ToggleButton stemsMaster_;
  // listening
  juce::int64 stopAt_ = -1;
  bool listening_ = false, savedLoop_ = false;
};

class ExportWindow : public juce::DocumentWindow {
 public:
  ExportWindow(AppCtx& ctx, const exporter::Settings& s, juce::int64 songEnd, juce::String warning)
      : DocumentWindow("AirDAW - Export", juce::Colour(0xff0b0b0c), DocumentWindow::closeButton) {
    content_ = new ExportContent(ctx, s, songEnd, std::move(warning));
    setUsingNativeTitleBar(true);
    setContentOwned(content_, true);
    centreWithSize(getWidth(), getHeight());
    setVisible(true);
  }
  ExportContent& content() { return *content_; }
  void closeButtonPressed() override { if (content_->onCancel) content_->onCancel(); }
 private:
  ExportContent* content_;
};

}  // namespace ui

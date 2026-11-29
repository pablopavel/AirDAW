// The drum machine window: 16 pads (click to play, MIDI notes play them too), the kit (built-in synthesised kits or
// your saved ones), the selected pad's sound and settings (a built-in sound, a file, or a recording from an input),
// and a piano roll of the notes, with a velocity lane, grid, quantise and swing. Two arrangements, switched at the
// top: one Timeline of notes across the song, or Patterns (1-8 bar loops) placed on bars of the song.
#pragma once
#include "AppCtx.h"
#include "Theme.h"
#include "Widgets.h"
#include "CategoryPicker.h"
#include "airdaw/drums.h"

namespace ui {

class DrumContent;

// A hit while recording (the drum machine armed, the transport recording) becomes a note; false when not recording.
// grid > 0: it lands on the grid. Also used for MIDI hits while the window is closed.
bool recordDrumHit(airdaw::Engine& e, int pad, float vel, juce::int64 pos, double grid, int curPattern);

// The 4x4 pads.
class DrumPads : public juce::Component, private juce::Timer {
 public:
  explicit DrumPads(DrumContent& o) : owner_(o) { startTimerHz(30); }
  void mouseUp(const juce::MouseEvent&) override { down_ = -1; repaint(); }
  void paint(juce::Graphics&) override;
  void mouseDown(const juce::MouseEvent&) override;
  int padAt(juce::Point<int> p) const;
  void flash(int pad) { if (pad >= 0 && pad < airdaw::kDrumPads) lit_[(size_t)pad] = 1.f; }
 private:
  void timerCallback() override;
  juce::Rectangle<float> cell(int pad) const;
  DrumContent& owner_;
  std::array<float, airdaw::kDrumPads> lit_{};
  std::array<unsigned, airdaw::kDrumPads> seen_{};
  int down_ = -1;  // the pad held down with the mouse (drawn pressed in)
};

// The piano roll: one row per pad, time across, a velocity lane under it.
class DrumRoll : public juce::Component, public juce::SettableTooltipClient {
 public:
  explicit DrumRoll(DrumContent& o);
  void paint(juce::Graphics&) override;
  void resized() override;
  void mouseDown(const juce::MouseEvent&) override;
  void mouseDrag(const juce::MouseEvent&) override;
  void mouseUp(const juce::MouseEvent&) override;
  void mouseMove(const juce::MouseEvent&) override;
  void mouseDoubleClick(const juce::MouseEvent&) override;
  void mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails&) override;
  double pxPerBeat = 48.0, scroll = 0.0;  // scroll: beats at the left edge of the grid
  static constexpr int kNames = 112, kRuler = 20, kVelH = 0;
  bool velocityMode = false;  // drag a note up / down to set its velocity
  int kRowH = 21;  // follows the height (resized)
  double beatAt(float x) const { return scroll + (x - kNames) / pxPerBeat; }
  float xAt(double beat) const { return (float)(kNames + (beat - scroll) * pxPerBeat); }
  void scrollTo(double beat) { scroll = juce::jmax(0.0, beat); repaint(); }
  std::function<void()> onScroll;
 private:
  int rowAt(float y) const { return (int)std::floor((y - kRuler) / kRowH); }
  int noteAt(juce::Point<float> p, bool& edge) const;
  float gridBottom() const { return (float)(kRuler + airdaw::kDrumPads * kRowH); }
  DrumContent& o_;
  enum Drag { None, Move, Resize, Band, Vel } drag_ = None;
  juce::Point<float> down_;
  std::vector<airdaw::DrumNote> before_;  // the selection as it was when the drag started
  int velNote_ = -1;                      // velocity mode: the note being set (its value is shown)
  std::vector<int> velIdx_;               // velocity mode: the notes the drag changes
  double grab_ = 0.0;                     // beat under the mouse at the start of a move
  int grabRow_ = 0;
  juce::Rectangle<float> band_;
};

// The song row of Patterns mode: which pattern plays at each bar.
class DrumSongRow : public juce::Component, public juce::SettableTooltipClient {
 public:
  explicit DrumSongRow(DrumContent& o) : o_(o) {
    setTooltip("Patterns on the song: click a placed pattern to open it, click an empty bar to place the current pattern there, "
               "Ctrl+click to put the current pattern over one, right-click to remove one");
  }
  void paint(juce::Graphics&) override;
  void mouseDown(const juce::MouseEvent&) override;
  void mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails& w) override {
    scrollBars = juce::jmax(0.0, scrollBars - (std::abs(w.deltaX) > std::abs(w.deltaY) ? w.deltaX : w.deltaY) * 8.0); repaint();
  }
  double scrollBars = 0.0;
  static constexpr int kBarW = 30;
 private:
  DrumContent& o_;
};

class DrumContent : public juce::Component, public juce::KeyListener, private juce::ScrollBar::Listener, private juce::Timer {
 public:
  explicit DrumContent(AppCtx& ctx);
  ~DrumContent() override;
  void paint(juce::Graphics&) override;
  void resized() override;
  bool keyPressed(const juce::KeyPress&, juce::Component*) override;

  // --- shared with the pads, the roll and the song row ---
  AppCtx& ctx;
  airdaw::DrumSong song;                    // the editor's copy (published on every change)
  int selPad = 0, curPattern = 0;
  static constexpr int kPatterns = 32;      // pattern slots in Patterns mode
  void ensurePatterns();                    // makes sure the 32 slots exist
  void openPattern(int p);
  std::vector<int> selected;                // indices into notes() that are selected
  bool patterns() const { return song.mode == airdaw::DrumSong::Patterns; }
  std::vector<airdaw::DrumNote>& notes();   // the timeline, or the current pattern
  double lengthBeats() const;               // what the roll shows
  double gridBeats() const;                 // the grid step
  int bpb() const;
  void publish();                           // song -> engine
  void selectPad(int p);
  void playPad(int pad, float vel);         // a click on a pad or its row name: sound it (and record it when armed)
  void recordHit(int pad, float vel, juce::int64 pos);  // a hit while recording becomes a note
  void midiNote(int note, float vel, int pad, juce::int64 pos);  // from the MIDI input (MainComponent forwards it)
  void showSoundPicker(bool inlineForSnapshot) { if (inlineForSnapshot) sound_.getProperties().set("inline", true); sound_.showPopup(); }
  double playheadBeat() const;              // in the roll's own beats (-1: not shown)
  DrumPads pads{*this};
  DrumRoll roll{*this};
  DrumSongRow songRow{*this};

 private:
  void timerCallback() override;
  void scrollBarMoved(juce::ScrollBar*, double start) override;
  void syncFromEngine();
  void refreshPadEditor();
  void buildKitMenu();
  void buildSoundBox();
  void loadKit(const juce::String& id);
  void saveKit();
  void chooseFile();
  void startSampling();
  void stopSampling(bool keep);
  void quantize();
  void copySel(); void paste(); void duplicateSel(); void deleteSel();
  void rebuildPatternBox();
  void setKnobText();
  juce::File drumsFolder() const;
  static juce::File kitsFolder();
  int version_ = -1;
  // top
  juce::ComboBox kit_; juce::TextButton saveKit_{"Save kit"};
  juce::TextButton modeTimeline_{"Timeline"}, modePatterns_{"Patterns"};
  juce::TextButton arm_{"Rec arm"}; juce::ToggleButton inputQ_{"Quantise while recording"};
  // pad editor
  juce::Label padName_; CategoryCombo sound_;
  juce::TextButton file_{juce::String(juce::CharPointer_UTF8("Load file\xe2\x80\xa6"))}, rec_{"Sample"}, learn_{"Learn"};
  juce::ComboBox sampleIn_;
  PluginKnob gain_, pan_, tune_;
  juce::ComboBox choke_; juce::ToggleButton mute_{"Mute"};
  juce::Label midiLbl_, info_;
  bool learning_ = false;
  // roll toolbar
  juce::ComboBox grid_; juce::TextButton quant_{"Quantise"}, dup_{"Duplicate"}, clear_{"Clear"}, zoomIn_{"+"}, zoomOut_{"-"}, vel_{"Velocity"};
  juce::Slider swing_; juce::ToggleButton follow_{"Follow"};
  juce::ComboBox bars_; juce::TextButton copyPat_{"Copy to next empty"}, delPat_{"Clear pattern"}, toTimeline_{"Patterns to timeline"};
  std::array<juce::TextButton, kPatterns> patBtn_;
  juce::ScrollBar hbar_{false};
  std::vector<airdaw::DrumNote> clip_;
  std::vector<juce::String> soundIds_;      // sound_ item id -1 -> source
  std::vector<juce::String> kitIds_;        // kit_ item id -1 -> "synth:<name>" / user kit folder
  // sampling
  bool sampling_ = false; std::vector<float> take_; float sampLevel_ = 0.f;
};

class DrumWindow : public juce::DocumentWindow {
 public:
  explicit DrumWindow(AppCtx& ctx) : DocumentWindow("AirDAW - Drum machine", juce::Colour(0xff0b0b0c), DocumentWindow::allButtons) {
    content_ = new DrumContent(ctx);
    setUsingNativeTitleBar(true);
    setContentOwned(content_, true);
    setResizable(true, false);
    setResizeLimits(980, 640, 4000, 3000);
    centreWithSize(getWidth(), getHeight());
    setVisible(true);
  }
  DrumContent& content() { return *content_; }
  std::function<void()> onClose;
  void closeButtonPressed() override { if (onClose) onClose(); }
  void moved() override { DocumentWindow::moved(); content_->ctx.windowMovedAt = juce::Time::getMillisecondCounter(); }
 private:
  DrumContent* content_;
};

}  // namespace ui

// "Audio" window: device selection, test tone, metronome settings and auto-save.
// (These lived on the old single test screen; the mockup has no place for them in the main view.)
#pragma once
#include <juce_audio_utils/juce_audio_utils.h>
#include "AppCtx.h"
#include "Tempo.h"
#include "Theme.h"

namespace ui {

class SettingsContent : public juce::Component, private juce::Timer {
 public:
  SettingsContent(AppCtx& ctx) : ctx_(ctx), selector_(ctx.devices, 0, kMaxHardwareIns, 0, kMaxHardwareOuts, true, false, true, false), tempo_(ctx) {
    for (juce::Component* c : std::initializer_list<juce::Component*>{&selector_, &tone_, &bpm_, &tap_, &beats_, &countIn_, &level_,
                                                                      &sound_, &tempo_, &autoSave_, &autoEvery_, &autoInfo_, &autoKeep_,
                                                                      &cloud_, &cloudDir_, &cloudNow_, &cloudPath_, &cloudInfo_, &masterOut_})
      addAndMakeVisible(c);
    masterOut_.setTooltip("The outputs the master (the whole mix, the click and the monitor section) plays on; the other outputs stay silent");
    masterOut_.onChange = [this] {
      const int p = juce::jmax(0, masterOut_.getSelectedId() - 1);
      ctx_.bridge.masterPair = p; ctx_.props.setValue("audio.masterPair", p); ctx_.props.saveIfNeeded();
    };
    tone_.setButtonText("Test tone on track 1 (440 Hz, -15 dBFS)");
    tone_.onClick = [this] { ctx_.bridge.testTone = tone_.getToggleState(); if (tone_.getToggleState()) ctx_.requireAudio("Test tone"); };
    bpm_.setSliderStyle(juce::Slider::IncDecButtons); bpm_.setTextBoxStyle(juce::Slider::TextBoxLeft, false, 60, 26);
    bpm_.setRange(20.0, 400.0, 1.0);
    tap_.setButtonText("Tap"); tap_.setTriggeredOnMouseDown(true);
    tap_.setTooltip("Tap in time (2 taps or more) to set the tempo");
    tap_.onClick = [this] { ctx_.tapTempo(); sync(); };
    level_.setSliderStyle(juce::Slider::LinearHorizontal); level_.setTextBoxStyle(juce::Slider::TextBoxRight, false, 64, 22);
    level_.setRange(-40.0, 0.0, 0.5); level_.setTextValueSuffix(" dB");
    for (int b = 1; b <= 12; ++b) beats_.addItem(juce::String(b) + "/4", b);
    countIn_.addItem("No count-in", 1); countIn_.addItem("Count-in 1 bar", 2); countIn_.addItem("Count-in 2 bars", 3);
    for (int s = 0; s < airdaw::kNumClickSounds; ++s) sound_.addItem(airdaw::clickSoundName(s), s + 1);
    sound_.onChange = [this] { apply(); };
    tempo_.onHeightChanged = [this] { updateSize(); };
    bpm_.onValueChange = [this] { apply(); }; level_.onValueChange = [this] { apply(); };
    beats_.onChange = [this] { apply(); }; countIn_.onChange = [this] { apply(); };
    autoSave_.setButtonText("Auto-save every");
    const char* labels[] = {"1 min", "2 min", "5 min", "10 min", "15 min", "30 min"};
    for (int i = 0; i < 6; ++i) autoEvery_.addItem(labels[i], i + 1);
    autoSave_.onClick = [this] { if (onAutoSave) onAutoSave(autoSave_.getToggleState(), autoEvery_.getSelectedId()); };
    autoEvery_.onChange = [this] { if (onAutoSave) onAutoSave(autoSave_.getToggleState(), autoEvery_.getSelectedId()); };
    autoKeep_.setSliderStyle(juce::Slider::IncDecButtons); autoKeep_.setTextBoxStyle(juce::Slider::TextBoxLeft, false, 74, 26);
    autoKeep_.setRange(1.0, 999.0, 1.0); autoKeep_.setTextValueSuffix(" kept");
    autoKeep_.setTooltip("How many auto-saves each project keeps (type a number): once there are that many, each new one replaces the oldest");
    autoKeep_.onValueChange = [this] { if (onAutoKeep) onAutoKeep((int)autoKeep_.getValue()); };
    autoInfo_.setColour(juce::Label::textColourId, Theme::dim());
    cloud_.setButtonText("Copy every save and auto-save to");
    cloud_.setTooltip("The project folder is copied into <folder>/AirDAW/<project>; your sync app (Google Drive, OneDrive, Dropbox) uploads it");
    cloud_.onClick = [this] { if (onCloud) onCloud(cloud_.getToggleState()); };
    cloudDir_.setTooltip("Choose the synced folder (for Google Drive for desktop: My Drive)");
    cloudDir_.onClick = [this] { if (onCloudFolder) onCloudFolder(); };
    cloudNow_.setButtonText("Copy now");
    cloudNow_.onClick = [this] { if (onCloudNow) onCloudNow(); };
    cloudInfo_.setColour(juce::Label::textColourId, Theme::dim());
    cloudInfo_.setMinimumHorizontalScale(0.7f);
    cloudDir_.setButtonText("Choose folder");
    cloudPath_.setMinimumHorizontalScale(0.7f);
    sync();
    startTimerHz(4);
    updateSize();
  }
  void updateSize() { setSize(640, 1078 + tempo_.preferredHeight()); resized(); }
  // The master output choice: one item per pair of the enabled outputs, named by their output numbers.
  void syncMasterOut() {
    juce::StringArray pairs;
    if (auto* d = ctx_.devices.getCurrentAudioDevice()) {
      const auto bits = d->getActiveOutputChannels();
      std::vector<int> on; for (int c = 0; c < bits.getHighestBit() + 1; ++c) if (bits[c]) on.push_back(c + 1);
      for (size_t i = 0; i + 1 < on.size(); i += 2) pairs.add("Outputs " + juce::String(on[i]) + " + " + juce::String(on[i + 1]));
    }
    if (pairs.isEmpty()) pairs.add("Outputs 1 + 2");
    if (pairs != masterPairs_) {
      masterPairs_ = pairs; masterOut_.clear(juce::dontSendNotification);
      for (int i = 0; i < pairs.size(); ++i) masterOut_.addItem(pairs[i], i + 1);
    }
    const int p = juce::jlimit(0, pairs.size() - 1, ctx_.bridge.masterPair.load());
    masterOut_.setSelectedId(p + 1, juce::dontSendNotification);
  }

  std::function<void(bool on, int intervalId)> onAutoSave;
  std::function<juce::String()> autoSaveInfo;
  std::function<std::pair<bool, int>()> autoSaveState;
  std::function<void(int)> onAutoKeep;
  std::function<int()> autoKeep;
  std::function<void(bool)> onCloud;
  std::function<void()> onCloudFolder, onCloudNow;
  std::function<std::pair<bool, juce::String>()> cloudState;  // on, folder
  std::function<juce::String()> cloudInfo;

  void sync() {
    syncMasterOut();
    auto* e = ctx_.engine(); if (!e) return;
    auto& m = e->metronome();
    if (!bpm_.isMouseButtonDown()) bpm_.setValue(m.bpm.load(), juce::dontSendNotification);
    if (!level_.isMouseButtonDown()) level_.setValue(m.levelDb.load(), juce::dontSendNotification);
    beats_.setSelectedId(juce::jlimit(1, 12, m.beatsPerBar.load()), juce::dontSendNotification);
    countIn_.setSelectedId(juce::jlimit(0, 2, m.countInBars.load()) + 1, juce::dontSendNotification);
    sound_.setSelectedId(juce::jlimit(0, airdaw::kNumClickSounds - 1, m.sound.load()) + 1, juce::dontSendNotification);
    tempo_.sync();
    tone_.setToggleState(ctx_.bridge.testTone.load(), juce::dontSendNotification);
    if (autoSaveState) { auto [on, id] = autoSaveState(); autoSave_.setToggleState(on, juce::dontSendNotification);
                         autoEvery_.setSelectedId(id, juce::dontSendNotification); }
    if (autoKeep && !autoKeep_.isMouseButtonDown() && !autoKeep_.hasKeyboardFocus(true))
      autoKeep_.setValue(autoKeep(), juce::dontSendNotification);
    if (autoSaveInfo) autoInfo_.setText(autoSaveInfo(), juce::dontSendNotification);
    if (cloudState) {
      auto [on, dir] = cloudState();
      cloud_.setToggleState(on, juce::dontSendNotification);
      cloudPath_.setText(dir.isEmpty() ? juce::String("No folder chosen yet (for Google Drive for desktop: My Drive)")
                                       : "Folder: " + dir + juce::File::getSeparatorString() + "AirDAW", juce::dontSendNotification);
    }
    if (cloudInfo) cloudInfo_.setText(cloudInfo(), juce::dontSendNotification);
  }

  void paint(juce::Graphics& g) override {
    g.fillAll(juce::Colour(0xff0b0b0c));
    auto head = [&](int y, const char* s) {
      g.setColour(juce::Colour(0x14ffffff)); g.fillRect(16, y - 6, getWidth() - 32, 1);
      g.setColour(Theme::cream()); g.setFont(Theme::spaced(Theme::uiFont(11.5f, true), 0.18f));
      g.drawText(s, 16, y, getWidth() - 32, 20, juce::Justification::centredLeft);
    };
    head(12, "AUDIO DEVICE");
    head(metroY_, "METRONOME");
    head(autoY_, "AUTO-SAVE");
    head(cloudY_, "CLOUD BACKUP");
    g.setColour(Theme::dim()); g.setFont(Theme::uiFont(13.f));
    g.drawText("Tempo (BPM)", 24, bpm_.getY(), 120, 26, juce::Justification::centredLeft);
    g.drawText("Beats / count-in", 24, beats_.getY(), 120, 26, juce::Justification::centredLeft);
    g.drawText("Click level", 24, level_.getY(), 120, 26, juce::Justification::centredLeft);
    g.drawText("Master output", 24, masterY_, 120, 26, juce::Justification::centredLeft);
    g.drawText("Click sound", 24, sound_.getY(), 120, 26, juce::Justification::centredLeft);
    g.drawText("Tempo changes", 24, tempoY_, 140, 26, juce::Justification::centredLeft);
    g.setFont(Theme::uiFont(12.f));
    g.drawText("Bar 1 plays the tempo above; also on the overview's bar ruler (double-click a bar).", 24, tempoY_ + 22, getWidth() - 48, 20,
               juce::Justification::centredLeft);
  }

  void resized() override {
    auto r = getLocalBounds().reduced(16);
    r.removeFromTop(24);
    selector_.setBounds(r.removeFromTop(470));
    masterOut_.setBounds(r.removeFromTop(28).withTrimmedLeft(140).withWidth(260)); masterY_ = masterOut_.getY();
    r.removeFromTop(10);
    tone_.setBounds(r.removeFromTop(28).withTrimmedLeft(8));
    r.removeFromTop(22); metroY_ = r.getY(); r.removeFromTop(28);
    { auto br = r.removeFromTop(28).withTrimmedLeft(140); bpm_.setBounds(br.removeFromLeft(170)); br.removeFromLeft(8); tap_.setBounds(br.removeFromLeft(70)); }
    r.removeFromTop(8);
    auto row = r.removeFromTop(28).withTrimmedLeft(140);
    beats_.setBounds(row.removeFromLeft(80)); row.removeFromLeft(8); countIn_.setBounds(row.removeFromLeft(150));
    r.removeFromTop(8);
    level_.setBounds(r.removeFromTop(28).withTrimmedLeft(140).withWidth(300));
    r.removeFromTop(8);
    sound_.setBounds(r.removeFromTop(28).withTrimmedLeft(140).withWidth(160));
    r.removeFromTop(10); tempoY_ = r.getY(); r.removeFromTop(48);
    tempo_.setBounds(r.removeFromTop(tempo_.preferredHeight()).withTrimmedLeft(24));
    r.removeFromTop(22); autoY_ = r.getY(); r.removeFromTop(28);
    row = r.removeFromTop(28).withTrimmedLeft(8);
    autoSave_.setBounds(row.removeFromLeft(150)); autoEvery_.setBounds(row.removeFromLeft(100)); row.removeFromLeft(16);
    autoKeep_.setBounds(row.removeFromLeft(170));
    autoInfo_.setBounds(r.removeFromTop(26).withTrimmedLeft(8));
    r.removeFromTop(22); cloudY_ = r.getY(); r.removeFromTop(28);
    row = r.removeFromTop(28).withTrimmedLeft(8);
    cloud_.setBounds(row.removeFromLeft(250)); cloudDir_.setBounds(row.removeFromLeft(130));
    cloudPath_.setBounds(r.removeFromTop(26).withTrimmedLeft(8));
    r.removeFromTop(4);
    row = r.removeFromTop(28).withTrimmedLeft(8);
    cloudNow_.setBounds(row.removeFromLeft(90)); row.removeFromLeft(10); cloudInfo_.setBounds(row);
  }

 private:
  void apply() {
    auto* e = ctx_.engine(); if (!e) return;
    auto& m = e->metronome();
    m.bpm = (float)bpm_.getValue(); m.levelDb = (float)level_.getValue();
    m.beatsPerBar = juce::jlimit(1, 16, beats_.getSelectedId()); m.countInBars = juce::jlimit(0, 4, countIn_.getSelectedId() - 1);
    if (sound_.getSelectedId() > 0) m.sound = sound_.getSelectedId() - 1;
    ctx_.rememberMetronome();
  }
  void timerCallback() override { sync(); }
  AppCtx& ctx_;
  juce::AudioDeviceSelectorComponent selector_;
  juce::ToggleButton tone_, autoSave_, cloud_;
  juce::TextButton tap_, cloudDir_, cloudNow_;
  juce::Slider bpm_, level_;
  juce::ComboBox beats_, countIn_, autoEvery_, sound_, masterOut_;
  juce::Slider autoKeep_;
  juce::StringArray masterPairs_;
  TempoList tempo_;
  juce::Label autoInfo_, cloudInfo_, cloudPath_;
  int metroY_ = 0, autoY_ = 0, tempoY_ = 0, cloudY_ = 0, masterY_ = 0;
};

class SettingsWindow : public juce::DocumentWindow {
 public:
  SettingsWindow(AppCtx& ctx, std::function<void(SettingsContent&)> wire)
      : DocumentWindow("AirDAW - Audio", juce::Colour(0xff0b0b0c), DocumentWindow::closeButton) {
    auto* c = new SettingsContent(ctx);
    if (wire) wire(*c);
    c->sync();
    setUsingNativeTitleBar(true);
    // the page scrolls when it is taller than the window (a long tempo list)
    view_.setViewedComponent(c, true);
    view_.setScrollBarsShown(true, false);
    view_.setSize(c->getWidth() + view_.getScrollBarThickness(), juce::jmin(c->getHeight(), 900));
    setContentNonOwned(&view_, true);
    setResizable(true, false);
    centreWithSize(getWidth(), getHeight());
    setVisible(true);
  }
  ~SettingsWindow() override { clearContentComponent(); }  // the viewport is a member: let go of it first
  void closeButtonPressed() override { setVisible(false); }
  void scrollToBottom() { view_.setViewPosition(0, 1 << 20); }
 private:
  juce::Viewport view_;
};

}  // namespace ui

// The Import window: the files to import (each onto a new track, or as a new take on a track you pick), where they
// start (song start, the playhead, or lined up by their Broadcast WAV time stamps), and, when the files carry one,
// an option to take their tempo (and time signature) for the project.
#pragma once
#include "../Import.h"
#include "AppCtx.h"
#include "Theme.h"

namespace ui {

struct ImportChoice {
  std::vector<int> dest;      // per file: -1 a new track, else that track (a new take on it)
  int place = 0;              // 0 song start, 1 playhead
  bool lineUp = false;        // keep the files' time stamps relative to each other
  bool setTempo = false; double bpm = 120.0; int beatsPerBar = 0;  // 0: leave the time signature
};

class ImportContent : public juce::Component {
 public:
  // tracks: (id, name) of the tracks shown in the mixer
  ImportContent(std::vector<importer::FileInfo> files, double projectRate, double playheadSec, double projectBpm,
                std::vector<std::pair<int, juce::String>> tracks);
  std::function<void(const ImportChoice&)> onImport;
  std::function<void()> onCancel;
  void paint(juce::Graphics&) override;
  void resized() override;
  int preferredHeight() const;
 private:
  struct Row : public juce::Component {
    juce::Label name, info; juce::ComboBox dest;
    Row() { addAndMakeVisible(name); addAndMakeVisible(info); addAndMakeVisible(dest); }
    void resized() override {
      auto r = getLocalBounds().reduced(0, 3);
      dest.setBounds(r.removeFromRight(230)); r.removeFromRight(10);
      name.setBounds(r.removeFromTop(r.getHeight() / 2)); info.setBounds(r);
    }
  };
  std::vector<importer::FileInfo> files_;
  juce::Component list_; juce::Viewport view_;
  std::vector<std::unique_ptr<Row>> rows_;
  juce::ComboBox place_;
  juce::ToggleButton lineUp_, tempo_;
  juce::Label bpm_, bpmUnit_, tempoNote_, notes_;
  juce::TextButton import_{juce::String(juce::CharPointer_UTF8("Import"))}, cancel_{"Cancel"};
  int beatsPerBar_ = 0;
};

class ImportWindow : public juce::DocumentWindow {
 public:
  ImportWindow(std::vector<importer::FileInfo> files, double projectRate, double playheadSec, double projectBpm,
               std::vector<std::pair<int, juce::String>> tracks)
      : DocumentWindow("AirDAW - Import audio", juce::Colour(0xff0b0b0c), DocumentWindow::closeButton) {
    content_ = new ImportContent(std::move(files), projectRate, playheadSec, projectBpm, std::move(tracks));
    setUsingNativeTitleBar(true);
    setContentOwned(content_, true);
    centreWithSize(getWidth(), getHeight());
    setVisible(true);
  }
  ImportContent& content() { return *content_; }
  void closeButtonPressed() override { if (content_->onCancel) content_->onCancel(); }
 private:
  ImportContent* content_;
};

}  // namespace ui

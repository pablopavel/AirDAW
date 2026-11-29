#include "ImportDialog.h"
#include <map>

namespace ui {

static juce::String mmss(double s) {
  const int t = (int)std::lround(juce::jmax(0.0, s));
  return juce::String::formatted("%d:%02d", t / 60, t % 60);
}
static juce::String khz(double r) {
  const double k = r / 1000.0;
  return (std::abs(k - std::round(k)) < 0.01 ? juce::String((int)std::round(k)) : juce::String(k, 1)) + " kHz";
}
static const juce::String kDot(juce::CharPointer_UTF8("  \xc2\xb7  "));
static juce::String bpmText(double b) {
  return std::abs(b - std::round(b)) < 0.005 ? juce::String((int)std::round(b)) : juce::String(b, 2);
}

ImportContent::ImportContent(std::vector<importer::FileInfo> files, double projectRate, double playheadSec, double projectBpm,
                             std::vector<std::pair<int, juce::String>> tracks)
    : files_(std::move(files)) {
  view_.setViewedComponent(&list_, false);
  view_.setScrollBarsShown(true, false);
  addAndMakeVisible(view_);
  bool anyRef = false;
  for (auto& f : files_) {
    auto row = std::make_unique<Row>();
    row->name.setText(f.file.getFileName(), juce::dontSendNotification);
    row->name.setFont(Theme::uiFont(13.5f, true)); row->name.setColour(juce::Label::textColourId, Theme::cream());
    juce::String info;
    if (!f.ok) info = f.error;
    else {
      info << (f.channels == 1 ? "mono" : f.channels == 2 ? "stereo" : juce::String(f.channels) + " channels (first 2 used)")
           << kDot << mmss(f.seconds()) << kDot << khz(f.rate);
      if (std::abs(f.rate - projectRate) > 0.5) info << " (converted to " << khz(projectRate) << ")";
      if (f.bpm > 0) info << kDot << bpmText(f.bpm) << " BPM";
      if (f.timeRef >= 0) info << kDot << "time stamp " << mmss((double)f.timeRef / f.rate);
    }
    row->info.setText(info, juce::dontSendNotification);
    row->info.setFont(Theme::uiFont(12.f)); row->info.setColour(juce::Label::textColourId, f.ok ? Theme::dim() : juce::Colour(0xffe5484d));
    row->dest.addItem("New track", 1);
    for (auto& [id, nm] : tracks) row->dest.addItem("New take on " + juce::String(id + 1) + " " + nm, 100 + id);
    row->dest.setSelectedId(1, juce::dontSendNotification);
    row->dest.setEnabled(f.ok);
    list_.addAndMakeVisible(*row);
    rows_.push_back(std::move(row));
    anyRef |= f.ok && f.timeRef >= 0;
  }
  place_.addItem("At the start of the song (0:00)", 1);
  place_.addItem("At the playhead (" + mmss(playheadSec) + ")", 2);
  place_.setSelectedId(1, juce::dontSendNotification);
  addAndMakeVisible(place_);
  lineUp_.setButtonText("Line them up by their time stamps (Broadcast WAV)");
  lineUp_.setTooltip("Stems exported with time stamps keep their places relative to each other; the earliest starts where chosen above");
  lineUp_.setToggleState(anyRef, juce::dontSendNotification);
  addChildComponent(lineUp_); lineUp_.setVisible(anyRef);

  // Tempo: the most common value among the files (the first file's on a tie)
  std::map<double, int> votes; const importer::FileInfo* src = nullptr;
  for (auto& f : files_) if (f.ok && f.bpm > 0) { ++votes[std::round(f.bpm * 100.0) / 100.0]; if (!src) src = &f; }
  double best = 0; int bestN = 0;
  for (auto& [b, n] : votes) if (n > bestN || (n == bestN && src && std::abs(b - src->bpm) < 0.005)) { best = b; bestN = n; }
  if (best > 0) {
    for (auto& f : files_) if (f.ok && std::abs(f.bpm - best) < 0.005) { src = &f; break; }
    beatsPerBar_ = src->beatsPerBar;
    tempo_.setButtonText("Set the project tempo to");
    tempo_.setToggleState(std::abs(best - projectBpm) > 0.005, juce::dontSendNotification);
    bpm_.setText(bpmText(best), juce::dontSendNotification);
    bpm_.setEditable(true); bpm_.setJustificationType(juce::Justification::centred);
    bpm_.setColour(juce::Label::backgroundColourId, juce::Colour(0xff050506)); bpm_.setColour(juce::Label::outlineColourId, juce::Colour(0xff2a2a2c));
    bpm_.setColour(juce::Label::textColourId, Theme::cream()); bpm_.setFont(Theme::monoFont(13.f));
    bpmUnit_.setText(beatsPerBar_ > 0 ? "BPM, and " + juce::String(beatsPerBar_) + "/4 time" : juce::String("BPM"), juce::dontSendNotification);
    bpmUnit_.setFont(Theme::uiFont(13.f)); bpmUnit_.setColour(juce::Label::textColourId, Theme::tx());
    addAndMakeVisible(bpmUnit_);
    juce::String n; n << "From " << src->file.getFileName() << " (" << src->bpmFrom << "). The project is at " << bpmText(projectBpm) << " BPM";
    if (votes.size() > 1) { juce::StringArray v; for (auto& [b, k] : votes) v.add(bpmText(b)); n << "; the files disagree: " << v.joinIntoString(", "); }
    n << ".";
    tempoNote_.setText(n, juce::dontSendNotification);
    addAndMakeVisible(tempo_); addAndMakeVisible(bpm_);
  } else {
    tempoNote_.setText("No tempo found in the files (an ACID chunk, or \"120 BPM\" in the name): the project tempo stays at "
                       + bpmText(projectBpm) + " BPM", juce::dontSendNotification);
  }
  tempoNote_.setFont(Theme::uiFont(12.5f)); tempoNote_.setColour(juce::Label::textColourId, Theme::dim());
  addAndMakeVisible(tempoNote_);
  notes_.setFont(Theme::uiFont(12.5f)); notes_.setColour(juce::Label::textColourId, Theme::dim());
  notes_.setText("Each file is copied into the project's audio folder as a 32-bit float WAV at " + khz(projectRate)
                 + ". New tracks take the file's name; a stereo file makes a stereo track.", juce::dontSendNotification);
  addAndMakeVisible(notes_);
  int okCount = 0; for (auto& f : files_) okCount += f.ok;
  import_.setButtonText(okCount == 1 ? "Import 1 file" : "Import " + juce::String(okCount) + " files");
  import_.setEnabled(okCount > 0);
  import_.onClick = [this] {
    ImportChoice c;
    for (size_t i = 0; i < files_.size(); ++i) {
      const int id = rows_[i]->dest.getSelectedId();
      c.dest.push_back(!files_[i].ok ? -2 : id >= 100 ? id - 100 : -1);  // -2: skipped
    }
    c.place = place_.getSelectedId() == 2 ? 1 : 0;
    c.lineUp = lineUp_.isVisible() && lineUp_.getToggleState();
    c.setTempo = tempo_.isVisible() && tempo_.getToggleState();
    c.bpm = juce::jlimit(20.0, 400.0, bpm_.getText().getDoubleValue());
    c.beatsPerBar = beatsPerBar_;
    if (onImport) onImport(c);
  };
  cancel_.onClick = [this] { if (onCancel) onCancel(); };
  addAndMakeVisible(import_); addAndMakeVisible(cancel_);
  setSize(860, preferredHeight());
}

int ImportContent::preferredHeight() const {
  const int rows = juce::jlimit(1, 8, (int)files_.size());
  return 360 + rows * 46;
}

void ImportContent::paint(juce::Graphics& g) {
  g.fillAll(juce::Colour(0xff0b0b0c));
  auto head = [&](int y, const char* s) {
    g.setColour(juce::Colour(0x14ffffff)); g.fillRect(16, y - 6, getWidth() - 32, 1);
    g.setColour(Theme::cream()); g.setFont(Theme::spaced(Theme::uiFont(11.5f, true), 0.18f));
    g.drawText(s, 16, y, getWidth() - 32, 20, juce::Justification::centredLeft);
  };
  head(12, "FILES");
  head(place_.getY() - 34, "WHERE THEY START");
  head((tempo_.isVisible() ? tempo_.getY() : tempoNote_.getY()) - 34, "TEMPO");
}

void ImportContent::resized() {
  auto r = getLocalBounds().reduced(16);
  r.removeFromTop(26);
  const int rows = juce::jlimit(1, 8, (int)files_.size());
  view_.setBounds(r.removeFromTop(rows * 46));
  const int w = view_.getWidth() - (files_.size() > 8 ? 10 : 0);
  list_.setSize(w, (int)rows_.size() * 46);
  for (size_t i = 0; i < rows_.size(); ++i) rows_[i]->setBounds(0, (int)i * 46, w, 46);
  r.removeFromTop(16 + 34);
  place_.setBounds(r.removeFromTop(28).removeFromLeft(320)); r.removeFromTop(10);
  lineUp_.setBounds(r.removeFromTop(28).removeFromLeft(520));
  r.removeFromTop(40);
  if (tempo_.isVisible()) {
    auto row = r.removeFromTop(28);
    tempo_.setBounds(row.removeFromLeft(200)); bpm_.setBounds(row.removeFromLeft(80)); row.removeFromLeft(8);
    bpmUnit_.setBounds(row);
    r.removeFromTop(4);
  }
  tempoNote_.setBounds(r.removeFromTop(tempo_.isVisible() ? 28 : 38));
  auto bottom = r.removeFromBottom(32);
  cancel_.setBounds(bottom.removeFromRight(110)); bottom.removeFromRight(10);
  import_.setBounds(bottom.removeFromRight(150));
  r.removeFromBottom(8);
  notes_.setBounds(r);
}

}  // namespace ui

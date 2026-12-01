// Mixer area (mockup #mixw): scrolling tracks + "add track" + buses, master fixed on the right.
#pragma once
#include <array>
#include <memory>
#include <vector>
#include "Deck.h"
#include "Strip.h"

namespace ui {

class Mixer : public juce::Component {
 public:
  explicit Mixer(AppCtx& ctx);
  void sync();  // ~30x/s
  void resized() override;
  void paint(juce::Graphics&) override;
  void paintOverChildren(juce::Graphics&) override;
  int tracksShown() const { return shown_; }
  int tracksVisible() const { int n = 0; for (int t = 0; t < shown_; ++t) n += !removed_[(size_t)t]; return n; }  // not removed
  // Listen mode: only the master strip, larger readouts (mockup body.listen).
  void setListenMode(bool on) { listen_ = on; view_.setVisible(!on); master_.setListenLayout(on); resized(); }
  // Full screen mixer: the strips wrap into two rows (when there is height for them). The button on the master strip
  // asks for it (onFullToggle); MainComponent hides the other panels and calls setFull.
  void setFull(bool on) { twoRows_ = on; full_.setIcon(on ? IconKey::Contract : IconKey::Expand);
                          full_.setTooltip(on ? "Back to the normal view" : "Mixer full screen: just the deck, the song overview and the channels, in two rows");
                          relayout(); }
  bool full() const { return twoRows_; }
  std::function<void()> onFullToggle;
  MasterStrip& master() { return master_; }
  void restyle();  // the Buttons option changed: strips lay their rows out again
  // Removed tracks: their strips are hidden (the track itself is cleared by the caller). "Add track" brings back the
  // lowest removed slot first. The list is saved per project (onRemovedChanged / setRemovedTracks).
  void removeTrack(int t);
  // A free track for a new one (a removed slot first, else the next unused one), now shown; -1 when all are in use.
  int claimTrack();
  void setRemovedTracks(const juce::var& list);
  juce::var removedTracks() const;
  std::function<void()> onRemovedChanged;
  // The order strips are shown in (tracks among tracks, buses among buses); the engine's channels don't move.
  // Saved per project (onOrderChanged / setStripOrder).
  void moveStrip(int moving, int onto, bool after);
  void setStripOrder(const juce::var& list);
  juce::var stripOrder() const;
  std::function<void()> onOrderChanged;
  // MIDI tracks shown (saved per project: onMidiChanged / setMidiTracks). Add MIDI track takes the first free one and
  // calls onAddMidi(m) (the app sets it up and opens its window).
  void setMidiTracks(const juce::var& list);
  juce::var midiTracks() const;
  bool midiShown(int m) const { return m >= 0 && m < airdaw::kMidiTracks && midiShown_[(size_t)m]; }
  int claimMidi();
  void hideMidi(int m);
  std::function<void()> onMidiChanged;
  std::function<void(int m)> onAddMidi;
 private:
  void relayout();
  std::array<bool, airdaw::kMaxTracks> removed_{};
  std::vector<int> order_, busOrder_;  // track ids / bus ids, left to right
  void resetOrder();
  AppCtx& ctx_;
  juce::Viewport view_;
  juce::Component content_;
  std::vector<std::unique_ptr<Strip>> tracks_, buses_;
  std::array<std::unique_ptr<Strip>, airdaw::kMidiTracks> midi_;  // MIDI tracks (after the audio tracks)
  std::array<bool, airdaw::kMidiTracks> midiShown_{};
  juce::TextButton addMidi_;
  juce::TextButton add_;  // the Add track / Add MIDI track column
  MasterStrip master_;
  int shown_ = 8;
  bool listen_ = false, twoRows_ = false;
  IconKey full_{IconKey::Expand};
};

}  // namespace ui

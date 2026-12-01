#include "Mixer.h"
#include <algorithm>

namespace ui {

void Mixer::restyle() {
  for (auto& s : tracks_) s->resized();
  for (auto& s : buses_) s->resized();
  for (auto& s : midi_) s->resized();
  master_.resized();
}

Mixer::Mixer(AppCtx& ctx) : ctx_(ctx), master_(ctx) {
  for (int m = 0; m < airdaw::kMidiTracks; ++m) { midi_[(size_t)m] = std::make_unique<Strip>(ctx, airdaw::kMidiBase + m); content_.addChildComponent(*midi_[(size_t)m]); }
  for (int i = 0; i < airdaw::kMaxTracks; ++i) { tracks_.push_back(std::make_unique<Strip>(ctx, i)); content_.addChildComponent(*tracks_.back()); }
  for (int b = 0; b < airdaw::kNumBuses; ++b) { buses_.push_back(std::make_unique<Strip>(ctx, 100 + b)); content_.addAndMakeVisible(*buses_.back()); }
  resetOrder();
  ctx_.moveStrip = [this](int moving, int onto, bool after) { moveStrip(moving, onto, after); };
  add_.getProperties().set("kind", "flat");
  add_.onClick = [this] {  // a removed slot comes back first (at the end of the strips), else the next new one
    for (int t = 0; t < shown_; ++t)
      if (removed_[(size_t)t]) {
        removed_[(size_t)t] = false;
        int last = -1;
        for (int i = 0; i < (int)order_.size(); ++i) { const int u = order_[(size_t)i]; if (u != t && u < shown_ && !removed_[(size_t)u]) last = u; }
        if (last >= 0) moveStrip(t, last, true);
        relayout(); if (onRemovedChanged) onRemovedChanged(); return;
      }
    if (shown_ < airdaw::kMaxTracks) { ++shown_; relayout(); }
  };
  content_.addAndMakeVisible(add_);
  remove_.getProperties().set("kind", "flat");
  remove_.setTooltip("Remove the highest-numbered track that has no recorded takes (its inserts and settings are cleared; Ctrl+Z undoes it)");
  remove_.onClick = [this] { removeEmptyTrack(); };
  content_.addAndMakeVisible(remove_);
  addMidi_.getProperties().set("kind", "flat");
  addMidi_.setTooltip("Add a MIDI track: a drum machine or an instrument (VST3), with its own piano roll");
  addMidi_.onClick = [this] {
    const int m = claimMidi();
    if (m < 0) { ctx_.note("All " + juce::String(airdaw::kMidiTracks) + " MIDI tracks are in use"); return; }
    if (onAddMidi) onAddMidi(m);
  };
  content_.addAndMakeVisible(addMidi_);
  view_.setViewedComponent(&content_, false);
  view_.setScrollBarsShown(false, true);
  view_.setScrollBarThickness(9);
  addAndMakeVisible(view_);
  addAndMakeVisible(master_);
  full_.setTooltip("Mixer full screen: just the deck, the song overview and the channels, in two rows");
  full_.onClick = [this] { if (onFullToggle) onFullToggle(); };
  addAndMakeVisible(full_);
}

// A track is "in use" if anything about it differs from a fresh track.
static bool inUse(airdaw::Engine& e, int t) {
  auto& c = e.track(t);
  if (c.armed.load() || e.numTakes(t) > 0 || c.inputL.load() >= 0 || c.name != "TRACK " + std::to_string(t + 1)) return true;
  for (int s = 0; s < airdaw::kMaxInserts; ++s) if (e.insertAt(t, s)) return true;
  return false;
}

void Mixer::sync() {
  auto* e = ctx_.engine(); if (!e) return;
  int need = 8;
  bool unhid = false;
  for (int t = 0; t < airdaw::kMaxTracks; ++t)
    if (inUse(*e, t)) {
      need = juce::jmax(need, t + 1);
      if (removed_[(size_t)t]) { removed_[(size_t)t] = false; unhid = true; }  // something was put on a removed track: show it
    }
  if (need > shown_ || unhid) { shown_ = juce::jmax(shown_, need); relayout(); }
  if (unhid && onRemovedChanged) onRemovedChanged();
  for (int t = 0; t < shown_; ++t) if (!removed_[(size_t)t]) tracks_[(size_t)t]->sync();
  for (auto& b : buses_) b->sync();
  for (int m = 0; m < airdaw::kMidiTracks; ++m) if (midiShown_[(size_t)m]) midi_[(size_t)m]->sync();
  master_.sync();
}

void Mixer::relayout() {
  const int full = juce::jmax(200, view_.getHeight() - (view_.isHorizontalScrollBarShown() ? view_.getScrollBarThickness() : 0));
  const bool two = twoRows_ && full >= 2 * 300;  // two rows only when each still gets a usable fader
  const int h = two ? full / 2 : full;
  // the strips in order (drum machine, tracks, Add track, buses), wrapped into a second row halfway in full screen
  struct Item { juce::Component* c; int w; bool add; };
  std::vector<Item> items;
  int visible = 0;
  for (int t : order_) {
    auto& s = *tracks_[(size_t)t];
    const bool show = t < shown_ && !removed_[(size_t)t];
    s.setVisible(show);
    if (show) { items.push_back({&s, Strip::kWidth, false}); ++visible; }
  }
  // the Add track / Remove track column (a full strip wide in full screen, so the strips after it stay on the grid)
  int midiCount = 0;
  for (int m = 0; m < airdaw::kMidiTracks; ++m) {  // MIDI tracks after the audio tracks
    midi_[(size_t)m]->setVisible(midiShown_[(size_t)m]);
    if (midiShown_[(size_t)m]) { items.push_back({midi_[(size_t)m].get(), Strip::kWidth, false}); ++midiCount; }
  }
  addMidi_.setEnabled(midiCount < airdaw::kMidiTracks);
  addMidi_.setButtonText((two ? juce::String(juce::CharPointer_UTF8("\xef\xbc\x8b Add MIDI track\n")) : juce::String(juce::CharPointer_UTF8("\xef\xbc\x8b MIDI\n"))) + juce::String(midiCount) + "/" + juce::String(airdaw::kMidiTracks));
  add_.setEnabled(visible < airdaw::kMaxTracks);
  add_.setButtonText((two ? juce::String(juce::CharPointer_UTF8("\xef\xbc\x8b Add track\n")) : juce::String(juce::CharPointer_UTF8("\xef\xbc\x8b Track\n"))) + juce::String(visible) + "/24");
  remove_.setButtonText(two ? juce::String(juce::CharPointer_UTF8("\xe2\x88\x92 Remove track")) : juce::String(juce::CharPointer_UTF8("\xe2\x88\x92\nRemove")));
  remove_.setEnabled(visible > 1);
  items.push_back({&add_, two ? Strip::kWidth : 90, true});
  for (int b : busOrder_) items.push_back({buses_[(size_t)(b - 100)].get(), Strip::kWidth, false});
  const size_t firstRow = (items.size() + 1) / 2;  // two rows: the first half of the columns on top
  int x = 0, y = 0, widest = 0;
  for (size_t i = 0; i < items.size(); ++i) {
    auto& it = items[i];
    if (two && i == firstRow) { widest = juce::jmax(widest, x); x = 0; y = h; }  // the second row
    if (it.add) {  // Add track on top, Remove track under it
      const auto col = juce::Rectangle<int>(x + 8, y + 8, it.w - 16, h - 16);
      const int third = (col.getHeight() - 16) / 3;  // Add track, Add MIDI track, Remove track
      add_.setBounds(col.withHeight(third));
      addMidi_.setBounds(col.withTrimmedTop(third + 8).withHeight(third));
      remove_.setBounds(col.withTrimmedTop(2 * third + 16));
    } else it.c->setBounds(x, y, it.w, h);
    x += it.w;
  }
  content_.setSize(juce::jmax(widest, x), two ? 2 * h : h);
}

void Mixer::resized() {
  auto r = getLocalBounds();
  full_.setVisible(!listen_);
  if (listen_) { master_.setBounds(r); return; }
  master_.setBounds(r.removeFromRight(MasterStrip::kWidth));
  full_.setBounds(master_.getRight() - 34, master_.getY() + 8, 24, 22);
  view_.setBounds(r);
  relayout();
  // Re-run once the scrollbar visibility is known (it changes the usable height).
  relayout();
}

int Mixer::claimTrack() {
  for (int t = 0; t < shown_; ++t)
    if (removed_[(size_t)t]) { removed_[(size_t)t] = false; relayout(); if (onRemovedChanged) onRemovedChanged(); return t; }
  if (shown_ < airdaw::kMaxTracks) { ++shown_; relayout(); return shown_ - 1; }
  return -1;
}

void Mixer::removeTrack(int t) {
  if (t < 0 || t >= airdaw::kMaxTracks || removed_[(size_t)t]) return;
  removed_[(size_t)t] = true;
  relayout();
  if (onRemovedChanged) onRemovedChanged();
}

void Mixer::setRemovedTracks(const juce::var& list) {
  removed_.fill(false);
  if (auto* a = list.getArray())
    for (auto& v : *a) { const int t = (int)v; if (t >= 0 && t < airdaw::kMaxTracks) removed_[(size_t)t] = true; }
  relayout();
}

// Remove track: the highest-numbered shown track that has no recorded takes (one always stays).
void Mixer::removeEmptyTrack() {
  auto* e = ctx_.engine(); if (!e) return;
  int shownNow = 0; for (int t = 0; t < shown_; ++t) shownNow += !removed_[(size_t)t];
  if (shownNow <= 1) { ctx_.note("The last track stays"); return; }
  for (int t = shown_ - 1; t >= 0; --t)
    if (!removed_[(size_t)t] && e->numTakes(t) == 0) {
      if (e->transport().recording.load() && e->track(t).armed.load()) continue;  // never one that is recording
      if (ctx_.clearTrack) ctx_.clearTrack(t);
      return;
    }
  ctx_.note("Every track has recorded takes: remove one from its name's right-click menu instead");
}

int Mixer::claimMidi() {
  for (int m = 0; m < airdaw::kMidiTracks; ++m)
    if (!midiShown_[(size_t)m]) { midiShown_[(size_t)m] = true; relayout(); if (onMidiChanged) onMidiChanged(); return m; }
  return -1;
}
void Mixer::hideMidi(int m) {
  if (m < 0 || m >= airdaw::kMidiTracks || !midiShown_[(size_t)m]) return;
  midiShown_[(size_t)m] = false; relayout();
  if (onMidiChanged) onMidiChanged();
}
void Mixer::setMidiTracks(const juce::var& list) {
  midiShown_.fill(false);
  if (auto* a = list.getArray()) for (auto& v : *a) { const int m = (int)v; if (m >= 0 && m < airdaw::kMidiTracks) midiShown_[(size_t)m] = true; }
  relayout();
}
juce::var Mixer::midiTracks() const {
  juce::Array<juce::var> a;
  for (int m = 0; m < airdaw::kMidiTracks; ++m) if (midiShown_[(size_t)m]) a.add(m);
  return a;
}

juce::var Mixer::removedTracks() const {
  juce::Array<juce::var> a;
  for (int t = 0; t < airdaw::kMaxTracks; ++t) if (removed_[(size_t)t]) a.add(t);
  return a;
}

void Mixer::resetOrder() {
  order_.clear(); busOrder_.clear();
  for (int t = 0; t < airdaw::kMaxTracks; ++t) order_.push_back(t);
  for (int b = 0; b < airdaw::kNumBuses; ++b) busOrder_.push_back(100 + b);
}

void Mixer::moveStrip(int moving, int onto, bool after) {
  auto& v = isBus(moving) ? busOrder_ : order_;
  auto from = std::find(v.begin(), v.end(), moving);
  if (from == v.end() || moving == onto || isBus(moving) != isBus(onto)) return;
  v.erase(from);
  auto at = std::find(v.begin(), v.end(), onto);
  if (at == v.end()) v.push_back(moving); else v.insert(after ? at + 1 : at, moving);
  relayout();
  if (onOrderChanged) onOrderChanged();
}

// A saved order: a list of track ids then bus ids. Anything missing or unknown is put right (a project from before
// has no list: the plain order).
void Mixer::setStripOrder(const juce::var& list) {
  resetOrder();
  if (auto* a = list.getArray()) {
    std::vector<int> t, b;
    for (auto& v : *a) {
      const int id = (int)v;
      if (isTrack(id) && std::find(t.begin(), t.end(), id) == t.end()) t.push_back(id);
      if (isBus(id) && std::find(b.begin(), b.end(), id) == b.end()) b.push_back(id);
    }
    for (int id : order_) if (std::find(t.begin(), t.end(), id) == t.end()) t.push_back(id);
    for (int id : busOrder_) if (std::find(b.begin(), b.end(), id) == b.end()) b.push_back(id);
    order_ = t; busOrder_ = b;
  }
  relayout();
}

juce::var Mixer::stripOrder() const {
  juce::Array<juce::var> a;
  for (int id : order_) a.add(id);
  for (int id : busOrder_) a.add(id);
  return a;
}

void Mixer::paint(juce::Graphics& g) { g.fillAll(T().pb()); }
void Mixer::paintOverChildren(juce::Graphics& g) {
  g.setColour(juce::Colours::black); g.drawRoundedRectangle(getLocalBounds().toFloat().reduced(0.5f), T().rad(6.f), 1.f);
}

}  // namespace ui

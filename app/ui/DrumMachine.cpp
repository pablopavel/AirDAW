#include "DrumMachine.h"
#include <algorithm>
#include <map>
#include <set>
#include "../Import.h"
#include "../SystemCapture.h"
#include "../PluginCatalog.h"
#include "../Vst3Insert.h"
#include "airdaw/render.h"
#include "airdaw/session.h"
#include "airdaw/wav_io.h"

namespace ui {

using airdaw::DrumNote;
using airdaw::kDrumPads;

static juce::String noteName(int n) {
  if (n < 0) return "none";
  static const char* names[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
  return juce::String(names[n % 12]) + juce::String(n / 12 - 2) + " (" + juce::String(n) + ")";
}
static juce::Colour padColour(int pad) {  // four colour families, one per row of pads
  static const juce::uint32 c[4] = {0xffe0803a, 0xffd9b54a, 0xff5fb4a8, 0xff9a86d8};
  return juce::Colour(c[(pad / 4) % 4]);
}

// Where a recorded note goes: the timeline, or (Patterns) the pattern placed at that bar (the current pattern is placed
// there first when the bar is empty). Returns the note's place: pattern -1 = the timeline.
struct NotePlace { int pattern = -1; size_t index = 0; double start = 0.0; };
static NotePlace addRecordedNote(airdaw::Engine& e, airdaw::DrumSong& song, double beat, airdaw::DrumNote n, int curPattern) {
  NotePlace at;
  if (song.mode == airdaw::DrumSong::Timeline) {
    n.beat = juce::jmax(0.0, beat); song.timeline.push_back(n);
    at.index = song.timeline.size() - 1; at.start = 0.0; return at;
  }
  if (song.patterns.empty()) { airdaw::DrumPattern p; p.name = "Pattern 1"; song.patterns.push_back(p); }
  curPattern = juce::jlimit(0, (int)song.patterns.size() - 1, curPattern);
  int pl = -1; double start = 0;
  for (int i = 0; i < (int)song.placements.size(); ++i) {
    const auto& x = song.placements[(size_t)i];
    if (x.pattern < 0 || x.pattern >= (int)song.patterns.size()) continue;
    const double s = e.beatAtBar(x.bar), l = song.patterns[(size_t)x.pattern].bars * (double)e.beatsPerBarAt(x.bar);
    if (beat >= s - 1e-9 && beat < s + l) { pl = i; start = s; }
  }
  if (pl < 0) {
    int bar = 0; while (e.beatAtBar(bar + 1) <= beat + 1e-9) ++bar;
    song.placements.push_back({bar, curPattern});
    pl = (int)song.placements.size() - 1; start = e.beatAtBar(bar);
  }
  auto& p = song.patterns[(size_t)song.placements[(size_t)pl].pattern];
  const double plen = p.bars * (double)e.beatsPerBarAt(song.placements[(size_t)pl].bar);
  double b = beat - start; if (b >= plen - 1e-9) b -= plen; if (b < 0) b = 0;
  start = beat - b;
  n.beat = b; p.notes.push_back(n);
  at.pattern = song.placements[(size_t)pl].pattern; at.index = p.notes.size() - 1; at.start = start;
  return at;
}

static bool recordingInto(airdaw::Engine& e, int m) {
  auto& tr = e.transport();
  return m >= 0 && m < airdaw::kMidiTracks && tr.recording.load() && !tr.countingIn() && e.midiChannel(m).armed.load();
}

bool recordDrumHit(airdaw::Engine& e, int m, int pad, float vel, juce::int64 pos, double grid, int curPattern) {
  if (!recordingInto(e, m) || pad < 0 || pad >= kDrumPads || vel <= 0.f) return false;
  auto song = e.drumSong(m);
  double beat = e.beatAtSample((double)pos);
  if (grid > 0) beat = std::round(beat / grid) * grid;
  addRecordedNote(e, song, beat, {0.0, grid > 0 ? grid : 0.25, pad, vel}, curPattern);
  e.setDrumSong(m, std::move(song));
  return true;
}

// Instrument keys held while recording: (track, note) -> where its note went, so the release can set its length.
static std::map<std::pair<int, int>, NotePlace> heldNotes;

bool recordMidiNote(airdaw::Engine& e, int m, int note, float vel, juce::int64 pos, double grid, int curPattern) {
  if (note < 0 || note > 127) return false;
  const auto key = std::make_pair(m, note);
  if (vel <= 0.f) {  // the release: the note gets its length
    auto it = heldNotes.find(key);
    if (it == heldNotes.end()) return false;
    const NotePlace at = it->second; heldNotes.erase(it);
    auto song = e.drumSong(m);
    auto& ns = at.pattern < 0 ? song.timeline : song.patterns[(size_t)juce::jlimit(0, juce::jmax(0, (int)song.patterns.size() - 1), at.pattern)].notes;
    if (at.index >= ns.size() || ns[at.index].pad != note) return false;
    double end = e.beatAtSample((double)pos) - at.start;
    if (grid > 0) end = std::round(end / grid) * grid;
    ns[at.index].len = juce::jmax(grid > 0 ? grid * 0.5 : 0.05, end - ns[at.index].beat);
    e.setDrumSong(m, std::move(song));
    return true;
  }
  if (!recordingInto(e, m)) return false;
  auto song = e.drumSong(m);
  double beat = e.beatAtSample((double)pos);
  if (grid > 0) beat = std::round(beat / grid) * grid;
  heldNotes[key] = addRecordedNote(e, song, beat, {0.0, grid > 0 ? grid : 0.25, note, vel}, curPattern);
  e.setDrumSong(m, std::move(song));
  return true;
}

// ---------------------------------------------------------------- pads
// Pad 1 is at the bottom left, like the classic machines (and most controllers' pad grids).
juce::Rectangle<float> DrumPads::cell(int pad) const {
  const float w = (float)getWidth() / 4.f, h = (float)getHeight() / 4.f;
  return {(float)(pad % 4) * w, (float)(3 - pad / 4) * h, w, h};
}
int DrumPads::padAt(juce::Point<int> p) const {
  for (int i = 0; i < kDrumPads; ++i) if (cell(i).contains(p.toFloat())) return i;
  return -1;
}
// Old-school sampler pads: grey rubber set into a dark panel, the name printed on the panel under each one. A hit
// lights the small LED above it; a pad held with the mouse is drawn pressed in.
void DrumPads::paint(juce::Graphics& g) {
  auto* e = owner_.ctx.engine();
  auto panel = getLocalBounds().toFloat();
  g.setGradientFill(juce::ColourGradient(juce::Colour(0xff2a2a2c), 0.f, 0.f, juce::Colour(0xff1d1d1f), 0.f, panel.getBottom(), false));
  g.fillRoundedRectangle(panel, 6.f);
  g.setColour(juce::Colour(0x18ffffff)); g.drawRoundedRectangle(panel.reduced(0.5f), 6.f, 1.f);
  for (int i = 0; i < kDrumPads; ++i) {
    auto c = cell(i).reduced(5.f, 3.f);
    auto label = c.removeFromBottom(14.f);
    c.removeFromTop(8.f);  // the LED row
    const float side = juce::jmin(c.getWidth(), c.getHeight());
    auto r = juce::Rectangle<float>(side, side).withCentre(c.getCentre());
    // LED
    const float lit = lit_[(size_t)i];
    const juce::Rectangle<float> led(r.getCentreX() - 3.f, c.getY() - 7.f, 6.f, 4.f);
    g.setColour(juce::Colour(0xff3a0d0b).interpolatedWith(juce::Colour(0xffff3b2f), lit)); g.fillRoundedRectangle(led, 1.5f);
    if (lit > 0.05f) T().drawGlow(g, led, juce::Colour(0xffff3b2f), 6.f, 0.7f * lit, 2.f);
    // the well the pad sits in
    g.setColour(juce::Colour(0xff0c0c0d)); g.fillRoundedRectangle(r.expanded(2.5f), 7.f);
    const bool pressed = i == down_ || lit > 0.85f;
    auto pad = pressed ? r.reduced(1.5f).translated(0.f, 1.f) : r;
    // rubber: soft top light falling off to the edges, a darker rim
    const juce::Colour base = i == owner_.selPad ? juce::Colour(0xff57575a) : juce::Colour(0xff4b4b4d);
    g.setGradientFill(juce::ColourGradient(base.brighter(pressed ? 0.f : 0.18f), pad.getCentreX(), pad.getY() + pad.getHeight() * 0.3f,
                                           base.darker(pressed ? 0.6f : 0.35f), pad.getX(), pad.getBottom(), true));
    g.fillRoundedRectangle(pad, 6.f);
    g.setColour(juce::Colours::black.withAlpha(0.45f)); g.drawRoundedRectangle(pad.reduced(0.5f), 6.f, 1.2f);
    // a faint texture of fine dots, like moulded rubber
    juce::Random rnd(1234 + i);
    g.setColour(juce::Colours::black.withAlpha(0.10f));
    for (int k = 0; k < 60; ++k) g.fillRect(pad.getX() + 4.f + rnd.nextFloat() * (pad.getWidth() - 8.f), pad.getY() + 4.f + rnd.nextFloat() * (pad.getHeight() - 8.f), 1.f, 1.f);
    if (i == owner_.selPad) { g.setColour(T().am().withAlpha(0.8f)); g.drawRoundedRectangle(r.expanded(2.5f), 7.f, 1.5f); }
    if (!e) continue;
    auto& p = e->pad(owner_.track, i);
    // printed on the panel: number + name, and the MIDI note
    g.setFont(Theme::spaced(Theme::uiFont(10.5f, true), 0.06f));
    g.setColour(p.mute.load() ? Theme::dim().withAlpha(0.6f) : juce::Colour(0xffd8d2c0));
    g.drawFittedText(juce::String(i + 1) + "  " + juce::String(p.name.empty() ? "EMPTY" : p.name).toUpperCase(), label.toNearestInt(),
                     juce::Justification::centred, 1, 0.7f);
    if (p.midiNote.load() >= 0) {
      g.setColour(juce::Colours::white.withAlpha(0.28f)); g.setFont(Theme::uiFont(9.5f));
      g.drawText(noteName(p.midiNote.load()).upToFirstOccurrenceOf(" ", false, false), pad.reduced(6.f, 4.f), juce::Justification::bottomRight);
    }
  }
}
void DrumPads::mouseDown(const juce::MouseEvent& ev) {
  const int p = padAt(ev.getPosition()); if (p < 0) return;
  const auto r = cell(p);
  const float vel = juce::jlimit(0.3f, 1.f, 1.f - 0.7f * (ev.position.y - r.getY()) / r.getHeight() + 0.1f);  // higher = louder
  down_ = p;
  owner_.selectPad(p);
  owner_.playPad(p, vel);
  repaint();
}
void DrumPads::timerCallback() {
  bool any = false;
  if (auto* e = owner_.ctx.engine())
    for (int i = 0; i < kDrumPads; ++i) {
      const unsigned h = e->pad(owner_.track, i).hits.load();
      if (h != seen_[(size_t)i]) { seen_[(size_t)i] = h; lit_[(size_t)i] = 1.f; }
    }
  for (auto& l : lit_) if (l > 0.f) { l = juce::jmax(0.f, l - 0.09f); any = true; }
  if (any) repaint();
}

// ---------------------------------------------------------------- piano roll
// One row per drum pad (16, all shown), or per MIDI note for an instrument (128, the highest on top, scrolled).
DrumRoll::DrumRoll(DrumContent& o) : o_(o) {
  setTooltip("Click to add a note, drag to move (Alt: off the grid), drag its right edge to lengthen, double-click or right-click "
             "to delete. Ctrl+drag selects. Ctrl+wheel zooms (instruments: the wheel scrolls the keys, Shift+wheel the time). "
             "Velocity: switch on the Velocity button (V), then drag a note up / down.");
  setWantsKeyboardFocus(true);
}
bool DrumRoll::inst() const { return o_.instrumentMode(); }
int DrumRoll::rows() const { return inst() ? 128 : kDrumPads; }
int DrumRoll::topRow() const { return inst() ? top_ : 0; }
int DrumRoll::rowOfPad(int pad) const { return inst() ? 127 - pad : pad; }
int DrumRoll::padOfRow(int row) const { return inst() ? 127 - row : row; }
float DrumRoll::rowY(int row) const { return (float)(kRuler + (row - topRow()) * kRowH); }
int DrumRoll::rowAt(float y) const { return (int)std::floor((y - kRuler) / kRowH) + topRow(); }
float DrumRoll::gridBottom() const { return inst() ? (float)getHeight() : (float)(kRuler + kDrumPads * kRowH); }
int DrumRoll::visibleRows() const { return juce::jmax(1, (getHeight() - kRuler) / kRowH); }
void DrumRoll::scrollRows(int d) { top_ = juce::jlimit(0, juce::jmax(0, 128 - visibleRows()), top_ + d); repaint(); }
void DrumRoll::resized() {
  kRowH = inst() ? 14 : juce::jlimit(16, 40, (getHeight() - kRuler - kVelH - 6) / kDrumPads);
  scrollRows(0);
}

int DrumRoll::noteAt(juce::Point<float> p, bool& edge) const {
  const int row = rowAt(p.y);
  auto& ns = o_.notes();
  for (int i = (int)ns.size() - 1; i >= 0; --i) {
    const auto& n = ns[(size_t)i];
    if (rowOfPad(n.pad) != row) continue;
    const float x0 = xAt(n.beat), x1 = juce::jmax(x0 + 6.f, xAt(n.beat + n.len));
    if (p.x >= x0 && p.x <= x1) { edge = p.x > x1 - 6.f; return i; }
  }
  return -1;
}

static bool blackKey(int note) { const int k = note % 12; return k == 1 || k == 3 || k == 6 || k == 8 || k == 10; }

void DrumRoll::paint(juce::Graphics& g) {
  auto* e = o_.ctx.engine();
  const bool keys = inst();
  const float W = (float)getWidth(), gb = gridBottom(), H = (float)getHeight();
  g.fillAll(juce::Colour(0xff101012));
  const double len = o_.lengthBeats(), grid = o_.gridBeats();
  const int bpb = o_.bpb();
  const int r0 = topRow(), r1 = juce::jmin(rows(), r0 + (int)std::ceil((gb - kRuler) / kRowH) + 1);
  // rows
  for (int r = r0; r < r1; ++r) {
    const float y = rowY(r);
    juce::Colour c = keys ? (blackKey(padOfRow(r)) ? juce::Colour(0xff121214) : juce::Colour(0xff18181b))
                          : (r == o_.selPad ? juce::Colour(0xff222016) : (r % 2 ? juce::Colour(0xff141416) : juce::Colour(0xff17171a)));
    g.setColour(c); g.fillRect((float)kNames, y, W - kNames, (float)kRowH);
    if (keys && padOfRow(r) % 12 == 0) { g.setColour(juce::Colour(0x22ffffff)); g.fillRect((float)kNames, y + kRowH - 1.f, W - kNames, 1.f); }  // octave line
  }
  // outside the pattern / song length
  const float xe = xAt(len);
  if (xe < W) { g.setColour(juce::Colour(0xff070708)); g.fillRect(juce::jmax((float)kNames, xe), (float)kRuler, W - juce::jmax((float)kNames, xe), gb - kRuler); }
  // grid (up to the end)
  const double b0 = juce::jmax(0.0, std::floor(scroll / grid) * grid), b1 = juce::jmin((double)beatAt(W), len);
  for (double b = b0; b <= b1; b += grid) {
    const float x = xAt(b); if (x < kNames) continue;
    const bool bar = std::fmod(b + 1e-9, (double)bpb) < 1e-6, beat = std::fmod(b + 1e-9, 1.0) < 1e-6;
    g.setColour(bar ? juce::Colour(0x40ffffff) : beat ? juce::Colour(0x1effffff) : juce::Colour(0x0cffffff));
    g.fillRect(x, (float)kRuler, 1.f, gb - kRuler);
    if (bar) {
      g.setColour(Theme::dim()); g.setFont(Theme::uiFont(11.f));
      g.drawText(juce::String((int)std::llround(b / bpb) + 1), (int)x + 3, 2, 40, kRuler - 4, juce::Justification::centredLeft);
    }
  }
  if (xe >= kNames && xe < W) { g.setColour(T().am().withAlpha(0.6f)); g.fillRect(xe, (float)kRuler, 1.5f, gb - kRuler); }  // the end
  // notes
  auto& ns = o_.notes();
  std::set<int> sel(o_.selected.begin(), o_.selected.end());
  for (int i = 0; i < (int)ns.size(); ++i) {
    const auto& n = ns[(size_t)i];
    const int row = rowOfPad(n.pad);
    if (row < r0 || row >= r1) continue;
    const float x0 = xAt(n.beat), x1 = juce::jmax(x0 + 6.f, xAt(n.beat + n.len));
    if (x1 < kNames || x0 > W) continue;
    juce::Rectangle<float> r(juce::jmax((float)kNames, x0), rowY(row) + (keys ? 1.f : 2.f), x1 - juce::jmax((float)kNames, x0) - 1.f, (float)kRowH - (keys ? 2.f : 4.f));
    const auto col = keys ? T().am() : padColour(n.pad);
    g.setColour(col.withAlpha(0.35f + 0.65f * n.vel)); g.fillRoundedRectangle(r, keys ? 2.f : 3.f);
    if (velocityMode) {  // how hard: a bright bar inside the note
      const float h = (r.getHeight() - 2.f) * n.vel;
      g.setColour(juce::Colours::white.withAlpha(0.75f));
      g.fillRect(r.getX() + 2.f, r.getBottom() - 1.f - h, juce::jmin(4.f, r.getWidth() - 3.f), h);
    }
    if (sel.count(i)) { g.setColour(T().amLight()); g.drawRoundedRectangle(r, keys ? 2.f : 3.f, 1.6f); }
  }
  // the names column: pad names, or a keyboard
  g.setColour(juce::Colour(0xff0c0c0e)); g.fillRect(0.f, 0.f, (float)kNames, H);
  for (int r = r0; r < r1; ++r) {
    const float y = rowY(r);
    if (keys) {
      const int note = padOfRow(r);
      const bool black = blackKey(note), down = note == keyDown_;
      // a keyboard on its side: white keys the full width, black keys a shorter dark bar from the left
      const float kw = (float)kNames - 8.f;
      g.setColour(down && !black ? T().am() : juce::Colour(0xffd8d4c8));
      g.fillRect(4.f, y, kw, (float)kRowH - (black ? 0.f : 1.f));
      if (black) { g.setColour(down ? T().am() : juce::Colour(0xff1c1c1e)); g.fillRect(4.f, y + 1.f, kw * 0.6f, (float)kRowH - 2.f); }
      if (note % 12 == 0 || down) {
        g.setColour(down ? juce::Colours::black : juce::Colour(0xff3a3a3a)); g.setFont(Theme::uiFont(10.5f, true));
        g.drawText(noteName(note).upToFirstOccurrenceOf(" ", false, false), 8, (int)y, kNames - 14, kRowH, juce::Justification::centredRight);
      }
      continue;
    }
    g.setColour(padColour(r)); g.fillRect(4.f, y + 5.f, 3.f, (float)kRowH - 10.f);
    g.setColour(r == o_.selPad ? T().amLight() : Theme::tx()); g.setFont(Theme::uiFont(12.f, r == o_.selPad));
    g.drawText(e ? juce::String(e->pad(o_.track, r).name) : juce::String(r + 1), 12, (int)y, kNames - 16, kRowH, juce::Justification::centredLeft, true);
  }
  // ruler
  g.setColour(juce::Colour(0xff0c0c0e)); g.fillRect(0.f, 0.f, W, (float)kRuler);
  g.setColour(Theme::dim()); g.setFont(Theme::uiFont(10.5f));
  g.drawText(o_.patterns() ? "PATTERN" : "BAR", 8, 2, kNames - 10, kRuler - 4, juce::Justification::centredLeft);
  for (double b = juce::jmax(0.0, std::floor(scroll / bpb) * bpb); b <= juce::jmin((double)beatAt(W), len); b += bpb) {
    const float x = xAt(b); if (x < kNames) continue;
    g.drawText(juce::String((int)std::llround(b / bpb) + 1), (int)x + 3, 2, 40, kRuler - 4, juce::Justification::centredLeft);
  }
  g.setColour(juce::Colour(0x22ffffff)); g.fillRect(0.f, (float)kRuler - 1.f, W, 1.f);
  if (velNote_ >= 0 && velNote_ < (int)ns.size() && drag_ == Vel) {  // the value being set
    const auto& n = ns[(size_t)velNote_];
    const juce::String t = "Velocity " + juce::String(juce::roundToInt(n.vel * 127.f));
    const float ny = rowY(rowOfPad(n.pad));
    juce::Rectangle<float> box(xAt(n.beat), ny - 22.f, 96.f, 19.f);
    if (box.getY() < (float)kRuler) box.setY(ny + kRowH + 2.f);
    g.setColour(juce::Colour(0xee000000)); g.fillRoundedRectangle(box, 3.f);
    g.setColour(T().amLight()); g.setFont(Theme::monoFont(12.f)); g.drawText(t, box, juce::Justification::centred);
  }
  // playhead
  const double ph = o_.playheadBeat();
  if (ph >= 0) {
    const float x = xAt(ph);
    if (x >= kNames && x <= W) { g.setColour(T().am()); g.fillRect(x, 0.f, 1.5f, gb); }
  }
  if (drag_ == Band) { g.setColour(T().am().withAlpha(0.15f)); g.fillRect(band_); g.setColour(T().am()); g.drawRect(band_, 1.f); }
}

void DrumRoll::mouseDown(const juce::MouseEvent& ev) {
  grabKeyboardFocus();
  const auto p = ev.position;
  auto* e = o_.ctx.engine(); if (!e) return;
  down_ = p; drag_ = None;
  auto& ns = o_.notes();
  const double grid = o_.gridBeats();
  if (p.y < kRuler) {  // the ruler: move the song position there (timeline)
    if (!o_.patterns() && p.x > kNames) e->transport().seek((juce::int64)e->sampleAtBeat(juce::jmax(0.0, beatAt(p.x))));
    return;
  }
  const int row = rowAt(p.y);
  if (row < 0 || row >= rows()) return;
  const int pad = padOfRow(row);
  if (p.x < kNames) {  // a pad name / a key: play it
    if (inst()) { keyDown_ = pad; o_.playKey(pad, 0.8f); repaint(); }
    else { o_.selectPad(pad); o_.playPad(pad, 0.9f); }
    return;
  }
  bool edge = false;
  const int hit = noteAt(p, edge);
  if (velocityMode && !ev.mods.isPopupMenu()) {  // velocity: grab a note and drag up / down
    if (hit < 0) return;
    const bool isSel = std::find(o_.selected.begin(), o_.selected.end(), hit) != o_.selected.end();
    if (!isSel) o_.selected = {hit};
    velIdx_ = o_.selected; velNote_ = hit;
    before_.clear(); for (int i : velIdx_) before_.push_back(ns[(size_t)i]);
    drag_ = Vel; repaint();
    return;
  }
  if (ev.mods.isPopupMenu()) {  // right-click: delete
    if (hit >= 0) { ns.erase(ns.begin() + hit); o_.selected.clear(); o_.publish(); repaint(); }
    return;
  }
  if (hit >= 0) {
    auto it = std::find(o_.selected.begin(), o_.selected.end(), hit);
    if (ev.mods.isShiftDown()) { if (it != o_.selected.end()) { o_.selected.erase(it); repaint(); return; } o_.selected.push_back(hit); }
    else if (it == o_.selected.end()) o_.selected = {hit};
    drag_ = edge ? Resize : Move;
    if (!inst()) o_.selectPad(pad);
  } else if (ev.mods.isCommandDown() || ev.mods.isShiftDown()) {
    drag_ = Band; band_ = {p, p};
    if (!ev.mods.isShiftDown()) o_.selected.clear();
    repaint(); return;
  } else {  // a new note on the grid
    const double b = juce::jlimit(0.0, juce::jmax(0.0, o_.lengthBeats() - grid), std::floor(beatAt(p.x) / grid + 1e-9) * grid);
    float vel = 0.8f; for (int i : o_.selected) if (i < (int)ns.size()) vel = ns[(size_t)i].vel;
    ns.push_back({b, grid, pad, vel});
    o_.selected = {(int)ns.size() - 1};
    if (!inst()) o_.selectPad(pad);
    if (!e->transport().playing.load()) o_.audition(pad, vel);
    o_.publish();
    drag_ = Move;
  }
  before_.clear(); for (int i : o_.selected) before_.push_back(ns[(size_t)i]);
  grab_ = beatAt(p.x); grabRow_ = row;
  repaint();
}

void DrumRoll::mouseDrag(const juce::MouseEvent& ev) {
  auto& ns = o_.notes();
  const auto p = ev.position;
  const double grid = o_.gridBeats(), len = o_.lengthBeats();
  if (drag_ == Vel) {  // up: harder, down: softer (150 px for the whole range; Shift: finer)
    const float dv = (down_.y - p.y) / (ev.mods.isShiftDown() ? 600.f : 150.f);
    for (size_t k = 0; k < velIdx_.size() && k < before_.size(); ++k)
      if (velIdx_[k] < (int)ns.size()) ns[(size_t)velIdx_[k]].vel = juce::jlimit(0.02f, 1.f, before_[k].vel + dv);
    o_.publish(); repaint();
    return;
  }
  if (drag_ == Band) {
    band_ = juce::Rectangle<float>(down_, p);
    o_.selected.clear();
    for (int i = 0; i < (int)ns.size(); ++i) {
      const auto& n = ns[(size_t)i];
      juce::Rectangle<float> r(xAt(n.beat), rowY(rowOfPad(n.pad)), juce::jmax(6.f, (float)(n.len * pxPerBeat)), (float)kRowH);
      if (r.intersects(band_)) o_.selected.push_back(i);
    }
    repaint(); return;
  }
  if (drag_ != Move && drag_ != Resize) return;
  double d = beatAt(p.x) - grab_;
  if (!ev.mods.isAltDown()) d = std::round(d / grid) * grid;
  const int drow = drag_ == Move ? rowAt(p.y) - grabRow_ : 0;
  for (size_t k = 0; k < o_.selected.size() && k < before_.size(); ++k) {
    auto& n = ns[(size_t)o_.selected[k]];
    const auto& b = before_[k];
    if (drag_ == Move) {
      n.beat = juce::jlimit(0.0, juce::jmax(0.0, len - 1e-6), b.beat + d);
      n.pad = padOfRow(juce::jlimit(0, rows() - 1, rowOfPad(b.pad) + drow));
    } else n.len = juce::jmax(ev.mods.isAltDown() ? 0.02 : grid * 0.5, b.len + d);
  }
  o_.publish();
  repaint();
}

void DrumRoll::mouseUp(const juce::MouseEvent&) {
  if (keyDown_ >= 0) { o_.playKey(keyDown_, 0.f); keyDown_ = -1; }
  drag_ = None; band_ = {}; velNote_ = -1; velIdx_.clear(); repaint();
}

void DrumRoll::mouseMove(const juce::MouseEvent& ev) {
  bool edge = false;
  const int hit = ev.position.y > kRuler && ev.position.y < gridBottom() && ev.position.x > kNames ? noteAt(ev.position, edge) : -1;
  setMouseCursor(hit >= 0 && velocityMode ? juce::MouseCursor::UpDownResizeCursor
                 : hit >= 0 && edge ? juce::MouseCursor::LeftRightResizeCursor : juce::MouseCursor::NormalCursor);
}

void DrumRoll::mouseDoubleClick(const juce::MouseEvent& ev) {
  bool edge = false;
  if (ev.position.x < kNames) return;
  const int hit = noteAt(ev.position, edge);
  if (hit < 0 || ev.position.y > gridBottom()) return;
  auto& ns = o_.notes();
  // the click before the double-click may have added a note on top: remove what is under the mouse
  ns.erase(ns.begin() + hit);
  o_.selected.clear(); o_.publish(); repaint();
}

void DrumRoll::mouseWheelMove(const juce::MouseEvent& ev, const juce::MouseWheelDetails& w) {
  if (ev.mods.isCommandDown()) {
    const double at = beatAt(ev.position.x);
    pxPerBeat = juce::jlimit(8.0, 400.0, pxPerBeat * (w.deltaY > 0 ? 1.2 : 1.0 / 1.2));
    scroll = juce::jmax(0.0, at - (ev.position.x - kNames) / pxPerBeat);
  } else if (inst() && !ev.mods.isShiftDown() && std::abs(w.deltaY) >= std::abs(w.deltaX)) {
    scrollRows(w.deltaY > 0 ? -3 : 3);  // the keys
    return;
  } else {
    const float d = std::abs(w.deltaX) > std::abs(w.deltaY) ? -w.deltaX : -w.deltaY;
    scroll = juce::jmax(0.0, scroll + d * 600.0 / pxPerBeat);
  }
  if (onScroll) onScroll();
  repaint();
}

// ---------------------------------------------------------------- song row (Patterns)
void DrumSongRow::paint(juce::Graphics& g) {
  g.fillAll(juce::Colour(0xff0d0d0f));
  auto* e = o_.ctx.engine();
  const int first = (int)scrollBars;
  g.setFont(Theme::uiFont(10.5f));
  for (int b = first; (b - first) * kBarW < getWidth(); ++b) {
    const int x = (b - first) * kBarW;
    g.setColour(juce::Colour(0x18ffffff)); g.fillRect(x, 0, 1, getHeight());
    g.setColour(Theme::dim()); g.drawText(juce::String(b + 1), x + 2, 0, kBarW - 4, 12, juce::Justification::centredLeft);
  }
  for (auto& pl : o_.song.placements) {
    if (pl.pattern < 0 || pl.pattern >= (int)o_.song.patterns.size()) continue;
    const auto& p = o_.song.patterns[(size_t)pl.pattern];
    juce::Rectangle<float> r((float)((pl.bar - first) * kBarW + 1), 13.f, (float)(p.bars * kBarW - 2), (float)getHeight() - 15.f);
    const bool cur = pl.pattern == o_.curPattern;
    g.setColour(cur ? T().am().withAlpha(0.8f) : juce::Colour(0xff5b6a74)); g.fillRoundedRectangle(r, 3.f);
    g.setColour(cur ? juce::Colours::black : Theme::cream());
    g.drawText(juce::String(pl.pattern + 1), r.toNearestInt().reduced(3, 0), juce::Justification::centredLeft, true);
  }
  if (e && e->transport().playing.load()) {  // where the song is
    const double beat = e->beatAtSample((double)e->transport().pos.load());
    int bar = 0; while (bar < 100000 && e->beatAtBar(bar + 1) <= beat) ++bar;
    const double frac = (beat - e->beatAtBar(bar)) / juce::jmax(1, e->beatsPerBarAt(bar));
    const float x = (float)((bar + frac - first) * kBarW);
    g.setColour(T().am()); g.fillRect(x, 0.f, 1.5f, (float)getHeight());
  }
}
void DrumSongRow::mouseDown(const juce::MouseEvent& ev) {
  const int bar = (int)scrollBars + (int)(ev.position.x / kBarW);
  auto& s = o_.song;
  // a placement covering this bar
  int at = -1;
  for (int i = 0; i < (int)s.placements.size(); ++i) {
    const auto& pl = s.placements[(size_t)i];
    const int bars = pl.pattern >= 0 && pl.pattern < (int)s.patterns.size() ? s.patterns[(size_t)pl.pattern].bars : 1;
    if (bar >= pl.bar && bar < pl.bar + bars) at = i;
  }
  if (ev.mods.isPopupMenu()) { if (at >= 0) s.placements.erase(s.placements.begin() + at); }
  else if (at >= 0 && !ev.mods.isCommandDown()) {  // a placed pattern: open it
    o_.openPattern(s.placements[(size_t)at].pattern);
    return;
  } else {
    if (s.patterns.empty()) return;
    const int bars = s.patterns[(size_t)o_.curPattern].bars;
    // the new one replaces whatever it overlaps
    s.placements.erase(std::remove_if(s.placements.begin(), s.placements.end(), [&](const airdaw::DrumPlacement& pl) {
      const int b2 = pl.pattern >= 0 && pl.pattern < (int)s.patterns.size() ? s.patterns[(size_t)pl.pattern].bars : 1;
      return pl.bar < bar + bars && bar < pl.bar + b2; }), s.placements.end());
    s.placements.push_back({bar, o_.curPattern});
  }
  o_.publish(); repaint();
}

// ---------------------------------------------------------------- the window's content
DrumContent::DrumContent(AppCtx& c, int t) : ctx(c), track(t) {
  addAndMakeVisible(pads); addAndMakeVisible(roll); addChildComponent(songRow);
  // the track's type: a drum machine or an instrument
  for (auto* b : {&typeDrums_, &typeInst_, &instOpen_, &instScan_}) { addAndMakeVisible(*b); b->getProperties().set("fontH", 11.5); }
  typeDrums_.setTooltip("A drum machine: 16 sample pads, kits, sampling");
  typeInst_.setTooltip("An instrument: a VST3 synth or sampler played by the notes");
  typeDrums_.onClick = [this] { setKind(airdaw::kMidiDrums); };
  typeInst_.onClick = [this] { setKind(airdaw::kMidiInstrument); };
  addChildComponent(instBox_); addChildComponent(instInfo_);
  instBox_.searchHint = "Search instruments";
  instBox_.setTextWhenNothingSelected(juce::String(juce::CharPointer_UTF8("Choose a VST3 instrument\xe2\x80\xa6")));
  instBox_.onChange = [this] { const int id = instBox_.getSelectedId(); if (id > 0) chooseInstrument(id - 1); };
  instOpen_.setTooltip("The instrument's own window (its sounds and settings)");
  instOpen_.onClick = [this] { if (ctx.openPluginWindow) ctx.openPluginWindow(airdaw::kMidiBase + track, -2); };
  instScan_.setTooltip("Look for VST3 plugins on this computer (in the background); the list fills when it is done");
  instScan_.onClick = [this] {
    if (PluginCatalog::get().scanning()) return;
    instInfo_.setText("Scanning for VST3 plugins...", juce::dontSendNotification);
    juce::Component::SafePointer<DrumContent> sp(this);
    PluginCatalog::get().scan([sp](int found, juce::StringArray) {
      if (!sp) return;
      sp->buildInstrumentBox();
      sp->instInfo_.setText(juce::String(found) + " VST3 plugins found, " + juce::String((int)sp->instList_.size()) + " of them instruments", juce::dontSendNotification);
    });
  };
  instInfo_.setFont(Theme::uiFont(12.5f)); instInfo_.setColour(juce::Label::textColourId, Theme::dim());
  instInfo_.setJustificationType(juce::Justification::topLeft);
  buildInstrumentBox();
  // top
  for (auto* b : {&saveKit_, &modeTimeline_, &modePatterns_, &arm_, &file_, &rec_, &learn_, &quant_, &dup_, &clear_, &zoomIn_, &zoomOut_,
                  &vel_, &copyPat_, &delPat_, &toTimeline_}) { addAndMakeVisible(*b); b->getProperties().set("fontH", 11.5); }
  for (auto* t : {&inputQ_, &mute_, &follow_}) addAndMakeVisible(*t);
  addAndMakeVisible(kit_); buildKitMenu();
  kit_.onChange = [this] { const int id = kit_.getSelectedId(); if (id > 0 && id <= (int)kitIds_.size()) loadKit(kitIds_[(size_t)id - 1]); };
  saveKit_.setTooltip("Save the 16 pads (sounds and settings) as a kit you can load in any project");
  saveKit_.onClick = [this] { saveKit(); };
  modeTimeline_.setTooltip("Timeline: one row of notes across the whole song");
  modePatterns_.setTooltip("Patterns: 1-8 bar loops, placed on bars of the song");
  for (auto* b : {&modeTimeline_, &modePatterns_}) b->setClickingTogglesState(false);
  modeTimeline_.onClick = [this] { song.mode = airdaw::DrumSong::Timeline; selected.clear(); publish(); resized(); repaint(); };
  modePatterns_.onClick = [this] {
    song.mode = airdaw::DrumSong::Patterns;
    const bool fresh = song.patterns.empty();
    ensurePatterns();
    if (fresh) song.placements.push_back({0, 0});
    selected.clear(); rebuildPatternBox(); publish(); resized(); repaint();
  };
  arm_.setTooltip("Arm the drum machine: pads you play (mouse or MIDI) while recording become notes");
  arm_.onClick = [this] { if (auto* e = ctx.engine()) { auto& c = e->midiChannel(track); c.armed = !c.armed.load(); } };
  inputQ_.setTooltip("Recorded hits land on the grid");
  inputQ_.setToggleState(ctx.props.getBoolValue("drums.inputQuantise", true), juce::dontSendNotification);
  inputQ_.onClick = [this] { ctx.props.setValue("drums.inputQuantise", inputQ_.getToggleState()); };
  // pad editor
  padName_.setEditable(true); padName_.setFont(Theme::uiFont(15.f, true)); padName_.setColour(juce::Label::textColourId, Theme::cream());
  padName_.setTooltip("The pad's name (click to rename)");
  padName_.onTextChange = [this] { if (auto* e = ctx.engine()) { e->pad(track, selPad).name = padName_.getText().toStdString(); pads.repaint(); roll.repaint(); } };
  addAndMakeVisible(padName_);
  addAndMakeVisible(sound_);
  sound_.onChange = [this] {
    const int id = sound_.getSelectedId(); auto* e = ctx.engine();
    if (!e || id <= 0 || id > (int)soundIds_.size()) return;
    const auto src = soundIds_[(size_t)id - 1];
    if (src == juce::String(e->pad(track, selPad).source)) return;
    const auto name = src.startsWith("synth:") ? src.fromLastOccurrenceOf("/", false, false) : juce::File(src).getFileNameWithoutExtension();
    if (e->setPadSound(track, selPad, src.toStdString(), name.toStdString())) { e->hitPad(track, selPad, 0.9f); refreshPadEditor(); pads.repaint(); roll.repaint(); }
  };
  file_.setTooltip("Load an audio file (WAV, AIFF, FLAC, Ogg, MP3) onto this pad; it is copied into the project");
  file_.onClick = [this] { chooseFile(); };
  rec_.setTooltip("Sample: record this pad's sound from an input (a mic, an instrument, or System audio). Press again to stop; silence is trimmed.");
  rec_.onClick = [this] { if (sampling_) stopSampling(true); else startSampling(); };
  addAndMakeVisible(sampleIn_);
  // Level, pan and tune knobs (drag up / down, Shift: fine, double-click: back to the middle)
  gain_.label = "Level"; gain_.setRange(-36.f, 12.f, 0.f);
  pan_.label = "Pan"; pan_.setRange(-1.f, 1.f, 0.f);
  tune_.label = "Tune"; tune_.setRange(-24.f, 24.f, 0.f);
  for (auto* k : {&gain_, &pan_, &tune_}) addAndMakeVisible(*k);
  gain_.onChange = [this](float v) { if (auto* e = ctx.engine()) e->pad(track, selPad).gainDb = v; setKnobText(); };
  pan_.onChange = [this](float v) { if (auto* e = ctx.engine()) e->pad(track, selPad).pan = v; setKnobText(); };
  tune_.onChange = [this](float v) { if (auto* e = ctx.engine()) e->pad(track, selPad).tune = v; setKnobText(); };
  choke_.addItem("No choke", 1); for (int i = 1; i <= 4; ++i) choke_.addItem("Choke " + juce::String(i), 1 + i);
  choke_.setTooltip("Pads in the same group cut each other off (a closed hi-hat stops the open one)");
  choke_.onChange = [this] { if (auto* e = ctx.engine()) e->pad(track, selPad).choke = juce::jmax(0, choke_.getSelectedId() - 1); };
  addAndMakeVisible(choke_);
  mute_.onClick = [this] { if (auto* e = ctx.engine()) { e->pad(track, selPad).mute = mute_.getToggleState(); pads.repaint(); } };
  learn_.setTooltip("Then hit a pad or key on your MIDI controller: that note plays this pad");
  learn_.onClick = [this] { learning_ = !learning_; learn_.setToggleState(learning_, juce::dontSendNotification); };
  for (auto* l : {&midiLbl_, &info_}) { l->setFont(Theme::uiFont(12.f)); l->setColour(juce::Label::textColourId, Theme::dim()); addAndMakeVisible(*l); }
  info_.setJustificationType(juce::Justification::topLeft);
  // roll toolbar
  const char* grids[] = {"1/4", "1/8", "1/16", "1/32", "1/8 triplet", "1/16 triplet"};
  for (int i = 0; i < 6; ++i) grid_.addItem(juce::String("Grid ") + grids[i], i + 1);
  grid_.setSelectedId(ctx.props.getIntValue("drums.grid", 3), juce::dontSendNotification);
  grid_.onChange = [this] { ctx.props.setValue("drums.grid", grid_.getSelectedId()); roll.repaint(); };
  addAndMakeVisible(grid_);
  quant_.setTooltip("Move the selected notes (or all of them) onto the grid, with the swing below (Q)");
  quant_.onClick = [this] { quantize(); };
  swing_.setSliderStyle(juce::Slider::LinearHorizontal); swing_.setRange(0.0, 100.0, 1.0); swing_.setTextValueSuffix("% swing");
  swing_.setTextBoxStyle(juce::Slider::TextBoxRight, false, 86, 20); swing_.setValue(ctx.props.getDoubleValue("drums.swing", 0.0), juce::dontSendNotification);
  swing_.onValueChange = [this] { ctx.props.setValue("drums.swing", swing_.getValue()); };
  swing_.setTooltip("Quantise with swing: every second grid step comes later (100% = a triplet feel)");
  addAndMakeVisible(swing_);
  vel_.setTooltip("Velocity mode: click and hold a note, then drag up / down to set how hard it plays (the selected notes move "
                  "together when you grab one of them). V switches it.");
  vel_.setClickingTogglesState(true);
  vel_.onClick = [this] { roll.velocityMode = vel_.getToggleState(); roll.repaint(); };
  dup_.setTooltip("Repeat the selected notes right after themselves (Ctrl+D)"); dup_.onClick = [this] { duplicateSel(); };
  clear_.setTooltip("Delete the selected notes, or every note here when none are selected");
  clear_.onClick = [this] { if (selected.empty()) { for (int i = 0; i < (int)notes().size(); ++i) selected.push_back(i); } deleteSel(); };
  zoomIn_.onClick = [this] { roll.pxPerBeat = juce::jmin(400.0, roll.pxPerBeat * 1.25); resized(); roll.repaint(); };
  zoomOut_.onClick = [this] { roll.pxPerBeat = juce::jmax(8.0, roll.pxPerBeat / 1.25); resized(); roll.repaint(); };
  follow_.setToggleState(true, juce::dontSendNotification); follow_.setTooltip("Keep the playhead in view while the song plays");
  // patterns
  for (int b : {1, 2, 4, 8}) bars_.addItem(juce::String(b) + (b == 1 ? " bar" : " bars"), b);
  bars_.onChange = [this] { if (patterns() && !song.patterns.empty()) { song.patterns[(size_t)curPattern].bars = bars_.getSelectedId(); publish(); resized(); repaint(); } };
  addAndMakeVisible(bars_);
  for (int i = 0; i < kPatterns; ++i) {  // the pattern slots: click one to edit it (lit: it has notes)
    auto& b = patBtn_[(size_t)i];
    b.setButtonText(juce::String(i + 1)); b.getProperties().set("fontH", 11.0);
    b.setTooltip("Pattern " + juce::String(i + 1) + ": click to edit it, then click bars on the song row to place it");
    b.onClick = [this, i] { openPattern(i); };
    addChildComponent(b);
  }
  copyPat_.setTooltip("Copy this pattern's notes and length into the next empty slot, and open it");
  copyPat_.onClick = [this] {
    ensurePatterns();
    for (int i = 0; i < kPatterns; ++i) {
      const int k = (curPattern + 1 + i) % kPatterns;
      if (k != curPattern && song.patterns[(size_t)k].notes.empty()) {
        song.patterns[(size_t)k].notes = song.patterns[(size_t)curPattern].notes; song.patterns[(size_t)k].bars = song.patterns[(size_t)curPattern].bars;
        publish(); openPattern(k); ctx.note("Copied into pattern " + juce::String(k + 1)); return;
      }
    }
    ctx.note("Every pattern slot has notes: clear one first");
  };
  delPat_.setTooltip("Delete this pattern's notes (it stays placed on the song)");
  delPat_.onClick = [this] { ensurePatterns(); song.patterns[(size_t)curPattern].notes.clear(); selected.clear(); publish(); rebuildPatternBox(); repaint(); };
  toTimeline_.setTooltip("Write the patterns as they are placed into the timeline (replacing it) and switch to Timeline");
  toTimeline_.onClick = [this] {
    auto* e = ctx.engine(); if (!e) return;
    std::vector<double> beats; std::vector<int> bpbs;
    int last = 0; for (auto& pl : song.placements) last = juce::jmax(last, pl.bar + 9);
    for (int b = 0; b <= last; ++b) { beats.push_back(e->beatAtBar(b)); bpbs.push_back(e->beatsPerBarAt(b)); }
    auto flat = song.flatten(beats, bpbs);
    song.timeline = flat; song.mode = airdaw::DrumSong::Timeline; selected.clear(); publish(); resized(); repaint();
    ctx.note("The patterns are now in the timeline (" + juce::String((int)flat.size()) + " notes)");
  };
  hbar_.setAutoHide(false);
  hbar_.addListener(this);
  addAndMakeVisible(hbar_);
  roll.onScroll = [this] { hbar_.setCurrentRangeStart(roll.scroll, juce::dontSendNotification); };
  addKeyListener(this); roll.addKeyListener(this);
  syncFromEngine();
  refreshPadEditor();
  setSize(1240, 820);
  startTimerHz(30);
}

DrumContent::~DrumContent() { if (sampling_) stopSampling(false); }

void DrumContent::scrollBarMoved(juce::ScrollBar*, double start) { roll.scroll = start; roll.repaint(); }

std::vector<DrumNote>& DrumContent::notes() {
  if (!patterns()) return song.timeline;
  ensurePatterns();
  curPattern = juce::jlimit(0, (int)song.patterns.size() - 1, curPattern);
  return song.patterns[(size_t)curPattern].notes;
}
int DrumContent::bpb() const { auto* e = ctx.engine(); return e ? e->beatsPerBarAt(0) : 4; }
double DrumContent::lengthBeats() const {
  if (patterns()) return song.patterns.empty() ? bpb() : song.patterns[(size_t)juce::jlimit(0, (int)song.patterns.size() - 1, curPattern)].bars * (double)bpb();
  double end = 32.0 * bpb();
  if (auto* e = ctx.engine()) end = juce::jmax(end, e->beatAtSample((double)airdaw::songEnd(*e)) + 4.0 * bpb());
  for (auto& n : song.timeline) end = juce::jmax(end, n.beat + n.len + 4.0 * bpb());
  return std::ceil(end / bpb()) * bpb();
}
double DrumContent::gridBeats() const {
  switch (grid_.getSelectedId()) { case 1: return 1.0; case 2: return 0.5; case 4: return 0.125; case 5: return 1.0 / 3.0; case 6: return 1.0 / 6.0; default: return 0.25; }
}
double DrumContent::playheadBeat() const {
  auto* e = ctx.engine(); if (!e) return -1;
  const double beat = e->beatAtSample((double)e->transport().pos.load());
  if (!patterns()) return beat;
  for (auto& pl : song.placements) {
    if (pl.pattern != curPattern || pl.pattern >= (int)song.patterns.size()) continue;
    const double s = e->beatAtBar(pl.bar), l = song.patterns[(size_t)pl.pattern].bars * (double)e->beatsPerBarAt(pl.bar);
    if (beat >= s && beat < s + l) return beat - s;
  }
  return -1;
}

void DrumContent::publish() {
  auto* e = ctx.engine(); if (!e) return;
  e->setDrumSong(track, song);
  version_ = e->drumSongVersion(track);
  hbar_.setRangeLimits(0.0, lengthBeats(), juce::dontSendNotification);
}

void DrumContent::syncFromEngine() {
  auto* e = ctx.engine(); if (!e) return;
  if (e->drumSongVersion(track) == version_) return;
  song = e->drumSong(track); version_ = e->drumSongVersion(track);
  curPattern = juce::jlimit(0, juce::jmax(0, (int)song.patterns.size() - 1), curPattern);
  selected.erase(std::remove_if(selected.begin(), selected.end(), [this](int i) { return i >= (int)notes().size(); }), selected.end());
  rebuildPatternBox(); resized(); repaint();
}

void DrumContent::ensurePatterns() {
  while ((int)song.patterns.size() < kPatterns) { airdaw::DrumPattern p; p.name = "Pattern " + std::to_string(song.patterns.size() + 1); song.patterns.push_back(p); }
}

void DrumContent::openPattern(int p) {
  ensurePatterns();
  curPattern = juce::jlimit(0, kPatterns - 1, p);
  selected.clear(); rebuildPatternBox(); resized(); repaint();
}

void DrumContent::rebuildPatternBox() {
  for (int i = 0; i < kPatterns; ++i) {
    auto& b = patBtn_[(size_t)i];
    const bool has = i < (int)song.patterns.size() && !song.patterns[(size_t)i].notes.empty();
    b.setToggleState(i == curPattern, juce::dontSendNotification);
    b.setColour(juce::TextButton::textColourOffId, has ? T().am() : Theme::dim());
  }
  if (curPattern < (int)song.patterns.size()) bars_.setSelectedId(song.patterns[(size_t)curPattern].bars, juce::dontSendNotification);
}

void DrumContent::selectPad(int p) { if (p == selPad) return; selPad = p; refreshPadEditor(); pads.repaint(); roll.repaint(); }

void DrumContent::playPad(int pad, float vel) {
  auto* e = ctx.engine(); if (!e) return;
  e->hitPad(track, pad, vel);
  pads.flash(pad);
  recordHit(pad, vel, e->transport().pos.load());
}

void DrumContent::recordHit(int pad, float vel, juce::int64 pos) {
  auto* e = ctx.engine(); if (!e) return;
  if (recordDrumHit(*e, track, pad, vel, pos, inputQ_.getToggleState() ? gridBeats() : 0.0, curPattern)) syncFromEngine();
}

void DrumContent::midiEvent(int note, float vel) {
  auto* e = ctx.engine(); if (!e) return;
  if (instrumentMode()) { roll.repaint(); syncFromEngine(); return; }
  if (vel <= 0.f) return;
  if (learning_) {  // this note now plays the selected pad (and no other)
    for (int i = 0; i < kDrumPads; ++i) if (e->pad(track, i).midiNote.load() == note) e->pad(track, i).midiNote = -1;
    e->pad(track, selPad).midiNote = note;
    learning_ = false; learn_.setToggleState(false, juce::dontSendNotification);
    ctx.note("MIDI note " + noteName(note) + " plays pad " + juce::String(selPad + 1));
    refreshPadEditor(); pads.repaint();
    return;
  }
  for (int pad = 0; pad < kDrumPads; ++pad)
    if (e->pad(track, pad).midiNote.load() == note) {
      pads.flash(pad);
      if (pad != selPad && !e->transport().playing.load()) selectPad(pad);
    }
  syncFromEngine();
}

bool DrumContent::instrumentMode() const {
  auto* e = ctx.engine(); return e && e->midiKind(track) == airdaw::kMidiInstrument;
}

void DrumContent::playKey(int note, float vel) {
  auto* e = ctx.engine(); if (!e) return;
  e->hitPad(track, note, vel);
  if (recordMidiNote(*e, track, note, vel, e->transport().pos.load(), inputQ_.getToggleState() ? gridBeats() : 0.0, curPattern)) syncFromEngine();
}

void DrumContent::audition(int pad, float vel) {
  auto* e = ctx.engine(); if (!e) return;
  e->hitPad(track, pad, vel);
  if (!instrumentMode()) return;
  juce::Component::SafePointer<DrumContent> sp(this);
  juce::Timer::callAfterDelay(250, [sp, pad] { if (sp) if (auto* en = sp->ctx.engine()) en->hitPad(sp->track, pad, 0.f); });  // a short note
}

// Drum machine <-> instrument. A drum machine with no sounds yet gets the first built-in kit.
void DrumContent::setKind(int kind) {
  auto* e = ctx.engine(); if (!e || e->midiKind(track) == kind) return;
  e->setMidiKind(track, kind);
  if (kind == airdaw::kMidiDrums) {
    bool any = false; for (int i = 0; i < kDrumPads; ++i) any |= !e->pad(track, i).source.empty();
    if (!any) airdaw::loadDrumKit(*e, track, airdaw::synthKits().front().name);
  }
  selected.clear();
  kindShown_ = -1; resized(); repaint(); refreshPadEditor();
}

void DrumContent::buildInstrumentBox() {
  instList_ = PluginCatalog::get().instruments();
  instBox_.clear(juce::dontSendNotification); instBox_.groups.clear();
  CategoryGroup g; juce::String maker;
  auto flush = [&] { if (!g.items.empty()) instBox_.groups.push_back(std::move(g)); g = {}; };
  auto* e = ctx.engine();
  const juce::String cur = e && e->instrument(track) ? juce::String(e->instrument(track)->sessionId()) : juce::String();
  int sel = 0;
  for (int i = 0; i < (int)instList_.size(); ++i) {
    const auto& d = instList_[(size_t)i];
    const auto mk = d.manufacturerName.isEmpty() ? juce::String("Other") : d.manufacturerName;
    if (mk != maker) { flush(); maker = mk; g.name = mk; }
    instBox_.addItem(d.name, i + 1); g.items.push_back({i + 1, d.name});
    if (PluginCatalog::sessionId(d, PluginCatalog::get().severalInFile(d)) == cur) sel = i + 1;
  }
  flush();
  if (sel > 0) instBox_.setSelectedId(sel, juce::dontSendNotification);
  else if (e && e->instrument(track)) instBox_.setText(juce::String(e->instrument(track)->name()), juce::dontSendNotification);
  if (instList_.empty())
    instInfo_.setText(PluginCatalog::get().count() == 0 ? "No VST3 plugins known yet: scan this computer for them (below)."
                                                        : "No VST3 instruments found. Install one (e.g. Surge XT or Vital, both free) and scan again.",
                      juce::dontSendNotification);
}

void DrumContent::chooseInstrument(int index) {
  auto* e = ctx.engine(); if (!e || index < 0 || index >= (int)instList_.size()) return;
  const auto d = instList_[(size_t)index];
  juce::String err;
  auto p = Vst3Insert::load(juce::File(d.fileOrIdentifier), e->sampleRate(), e->maxBlock(), err, PluginCatalog::get().severalInFile(d) ? d.name : juce::String());
  if (!p || !p->isInstrument()) { ctx.note("Could not load " + d.name + (err.isNotEmpty() ? ": " + err : juce::String())); return; }
  if (!e->setInstrument(track, std::move(p))) { ctx.note("Could not load " + d.name); return; }
  ctx.note("MIDI " + juce::String(track + 1) + ": " + d.name);
  instInfo_.setText(d.name + " by " + d.manufacturerName + "\nPlay it from the keys at the left of the piano roll, or your MIDI controller (the armed MIDI track, or this window's, hears it).",
                    juce::dontSendNotification);
}

void DrumContent::refreshPadEditor() {
  auto* e = ctx.engine(); if (!e) return;
  auto& p = e->pad(track, selPad);
  padName_.setText(juce::String(p.name.empty() ? "Pad " + std::to_string(selPad + 1) : p.name), juce::dontSendNotification);
  buildSoundBox();
  gain_.setValue(p.gainDb.load()); pan_.setValue(p.pan.load()); tune_.setValue(p.tune.load());
  setKnobText();
  choke_.setSelectedId(p.choke.load() + 1, juce::dontSendNotification);
  mute_.setToggleState(p.mute.load(), juce::dontSendNotification);
  midiLbl_.setText("MIDI note: " + noteName(p.midiNote.load()), juce::dontSendNotification);
  juce::String info;
  if (auto* s = p.sample.load()) {
    info << juce::String((double)s->l.size() / e->sampleRate(), 2) << " s, " << (s->r.empty() ? "mono" : "stereo");
    if (!p.source.empty() && p.source.rfind("synth:", 0) != 0) info << "\n" << juce::File(juce::String(p.source)).getFileName();
  } else info = "No sound: choose one, load a file, or sample it";
  info_.setText(info, juce::dontSendNotification);
  // inputs to sample from
  const int keep = sampleIn_.getSelectedId();
  sampleIn_.clear(juce::dontSendNotification);
  int n = 2; if (auto* d = ctx.devices.getCurrentAudioDevice()) n = juce::jmax(1, d->getActiveInputChannels().countNumberOfSetBits());
  for (int i = 0; i < n; ++i) sampleIn_.addItem("In " + juce::String(i + 1), 1 + i);
  for (int i = 0; i + 1 < n; i += 2) sampleIn_.addItem("In " + juce::String(i + 1) + "+" + juce::String(i + 2) + " (stereo)", 100 + i);
  if (SystemCapture::supported()) sampleIn_.addItem("System audio", 500);
  sampleIn_.setSelectedId(keep > 0 ? keep : 1, juce::dontSendNotification);
}

// The kind of drum a built-in sound is, for the sound picker's categories.
static juce::String soundCategory(const juce::String& sound) {
  if (sound.contains("Kick")) return "Kicks";
  if (sound.contains("Snare")) return "Snares";
  if (sound.contains("Clap") || sound.contains("Snap")) return "Claps & snaps";
  if (sound.contains("Hat")) return "Hi-hats";
  if (sound.contains("Tom")) return "Toms";
  if (sound == "Crash" || sound == "Ride") return "Cymbals";
  if (sound == "Zap" || sound == "Laser") return "FX";
  return "Percussion";
}

// The sound picker: categories (kicks, snares, hats ...) across every kit, plus the files in this project's drums folder.
void DrumContent::setKnobText() {
  const float g = gain_.value(), pn = pan_.value(), t = tune_.value();
  gain_.valueText = (g > 0 ? "+" : "") + juce::String(g, 1) + " dB";
  pan_.valueText = std::abs(pn) < 0.005f ? juce::String("C") : (pn < 0 ? "L " : "R ") + juce::String(juce::roundToInt(std::abs(pn) * 100.f));
  tune_.valueText = (t > 0 ? "+" : "") + juce::String(t, 1) + " st";
  for (auto* k : {&gain_, &pan_, &tune_}) k->repaint();
}

void DrumContent::buildSoundBox() {
  auto* e = ctx.engine(); if (!e) return;
  sound_.clear(juce::dontSendNotification); soundIds_.clear();
  sound_.groups.clear(); sound_.searchHint = "Search sounds";
  const juce::String cur(e->pad(track, selPad).source);
  int sel = 0, selGroup = 0;
  auto add = [&](CategoryGroup& g, const juce::String& id, const juce::String& label) {
    soundIds_.push_back(id); const int k = (int)soundIds_.size();
    sound_.addItem(label, k); g.items.push_back({k, label});
    if (id == cur) { sel = k; selGroup = (int)sound_.groups.size(); }
  };
  const char* order[] = {"Kicks", "Snares", "Claps & snaps", "Hi-hats", "Toms", "Cymbals", "Percussion", "FX"};
  for (const char* cat : order) {
    CategoryGroup g{cat, {}};
    for (auto& k : airdaw::synthKits())
      for (auto& s : k.sounds)
        if (soundCategory(juce::String(s)) == cat) add(g, "synth:" + juce::String(k.name) + "/" + juce::String(s), juce::String(k.name) + " " + juce::String(s));
    sound_.groups.push_back(std::move(g));
  }
  CategoryGroup mine{"Your samples", {}};  // what this project has (loaded files, sampled pads)
  auto files = drumsFolder().findChildFiles(juce::File::findFiles, false, "*.wav");
  files.sort();
  if (cur.isNotEmpty() && !cur.startsWith("synth:") && !files.contains(juce::File(cur))) files.insert(0, juce::File(cur));
  for (auto& f : files) add(mine, f.getFullPathName(), f.getFileNameWithoutExtension());
  if (!mine.items.empty()) sound_.groups.push_back(std::move(mine));
  sound_.startGroup = selGroup;
  if (sel > 0) sound_.setSelectedId(sel, juce::dontSendNotification);
  else sound_.setText("No sound", juce::dontSendNotification);
}

// ---------------------------------------------------------------- kits
juce::File DrumContent::kitsFolder() {
  return juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("AirDAW").getChildFile("Drum Kits");
}
juce::File DrumContent::drumsFolder() const {
  auto d = (ctx.projectFolder ? ctx.projectFolder() : kitsFolder().getParentDirectory()).getChildFile("drums");
  d.createDirectory();
  return d;
}

void DrumContent::buildKitMenu() {
  kit_.clear(juce::dontSendNotification); kitIds_.clear();
  kit_.addSectionHeading("Built-in (synthesised)");
  for (auto& k : airdaw::synthKits()) { kitIds_.push_back("synth:" + juce::String(k.name)); kit_.addItem(juce::String(k.name), (int)kitIds_.size()); }
  auto user = kitsFolder().findChildFiles(juce::File::findDirectories, false);
  user.sort();
  bool head = false;
  for (auto& d : user)
    if (d.getChildFile("kit.json").existsAsFile()) {
      if (!head) { kit_.addSectionHeading("Your kits"); head = true; }
      kitIds_.push_back(d.getFullPathName()); kit_.addItem(d.getFileName(), (int)kitIds_.size());
    }
  kit_.setText("Load a kit", juce::dontSendNotification);
  kit_.setTooltip("Load a kit onto the 16 pads (their sounds and settings; the notes stay)");
}

void DrumContent::loadKit(const juce::String& id) {
  auto* e = ctx.engine(); if (!e) return;
  if (id.startsWith("synth:")) {
    airdaw::loadDrumKit(*e, track, id.fromFirstOccurrenceOf("synth:", false, false).toStdString());
    ctx.note("Kit loaded: " + id.fromFirstOccurrenceOf("synth:", false, false));
  } else {
    const juce::File dir(id);
    const auto v = juce::JSON::parse(dir.getChildFile("kit.json"));
    auto* pads2 = v["pads"].getArray();
    if (!pads2) { ctx.note("Not a drum kit: " + dir.getFullPathName()); return; }
    juce::StringArray missing;
    for (int i = 0; i < kDrumPads && i < pads2->size(); ++i) {
      const auto& q = (*pads2)[i];
      juce::String src = q["source"].toString();
      if (src.isNotEmpty() && !src.startsWith("synth:")) {  // a kit file: copied into the project
        const auto f = dir.getChildFile(src);
        auto dst = drumsFolder().getChildFile(f.getFileName());
        if (!dst.existsAsFile() || dst.getSize() != f.getSize()) { dst = dst.getNonexistentSibling(false); f.copyFileTo(dst); }
        src = dst.getFullPathName();
      }
      if (!e->setPadSound(track, i, src.toStdString(), q["name"].toString().toStdString())) { missing.add(q["name"].toString()); e->setPadSound(track, i, "", q["name"].toString().toStdString()); }
      auto& p = e->pad(track, i);
      p.gainDb = (float)(double)q["gainDb"]; p.pan = (float)(double)q["pan"]; p.tune = (float)(double)q["tune"];
      p.choke = (int)q["choke"]; p.mute = (bool)q["mute"];
      if (q.hasProperty("midi")) p.midiNote = (int)q["midi"];
    }
    ctx.note("Kit loaded: " + dir.getFileName() + (missing.isEmpty() ? juce::String() : " (missing: " + missing.joinIntoString(", ") + ")"));
  }
  kit_.setText("Kit: " + (id.startsWith("synth:") ? id.fromFirstOccurrenceOf("synth:", false, false) : juce::File(id).getFileName()), juce::dontSendNotification);
  refreshPadEditor(); pads.repaint(); roll.repaint();
}

void DrumContent::saveKit() {
  auto* w = new juce::AlertWindow("Save kit", "A name for this kit (its sounds are copied with it):", juce::MessageBoxIconType::NoIcon);
  w->addTextEditor("name", "My kit");
  w->addButton("Save", 1, juce::KeyPress(juce::KeyPress::returnKey)); w->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
  juce::Component::SafePointer<DrumContent> sp(this);
  w->enterModalState(true, juce::ModalCallbackFunction::create([sp, w](int r) {
    const auto name = juce::File::createLegalFileName(w->getTextEditorContents("name").trim());
    if (!sp || r != 1 || name.isEmpty()) return;
    auto* e = sp->ctx.engine(); if (!e) return;
    auto dir = kitsFolder().getChildFile(name);
    dir.createDirectory();
    juce::Array<juce::var> list;
    for (int i = 0; i < kDrumPads; ++i) {
      auto& p = e->pad(sp->track, i);
      juce::String src(p.source);
      if (src.isNotEmpty() && !src.startsWith("synth:")) {  // the file goes with the kit
        const juce::File f(src);
        const auto dst = dir.getChildFile(juce::String(i + 1).paddedLeft('0', 2) + " " + f.getFileName());
        f.copyFileTo(dst); src = dst.getFileName();
      }
      auto* o = new juce::DynamicObject();
      o->setProperty("source", src); o->setProperty("name", juce::String(p.name));
      o->setProperty("gainDb", p.gainDb.load()); o->setProperty("pan", p.pan.load()); o->setProperty("tune", p.tune.load());
      o->setProperty("choke", p.choke.load()); o->setProperty("mute", p.mute.load()); o->setProperty("midi", p.midiNote.load());
      list.add(juce::var(o));
    }
    auto* root = new juce::DynamicObject(); root->setProperty("airdawKit", 1); root->setProperty("pads", list);
    dir.getChildFile("kit.json").replaceWithText(juce::JSON::toString(juce::var(root)));
    sp->buildKitMenu();
    sp->ctx.note("Kit saved: " + name + " (Documents\\AirDAW\\Drum Kits)");
  }), true);
}

// ---------------------------------------------------------------- sounds from files and inputs
void DrumContent::chooseFile() {
  auto ch = std::make_shared<juce::FileChooser>("Load a sound onto pad " + juce::String(selPad + 1), juce::File(), importer::wildcard());
  juce::Component::SafePointer<DrumContent> sp(this);
  ch->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles, [sp, ch](const juce::FileChooser& c) {
    const auto f = c.getResult(); if (!sp || f == juce::File()) return;
    auto* e = sp->ctx.engine(); if (!e) return;
    juce::AudioFormatManager fm; fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> r(fm.createReaderFor(f));
    if (!r) { sp->ctx.note("Cannot read " + f.getFileName()); return; }
    const int chn = juce::jmin(2, (int)r->numChannels);
    const auto frames = (int)juce::jmin<juce::int64>(r->lengthInSamples, (juce::int64)(r->sampleRate * 30.0));  // 30 s at most
    juce::AudioBuffer<float> buf((int)r->numChannels, frames);
    r->read(&buf, 0, frames, 0, true, true);
    std::vector<float> inter((size_t)frames * (size_t)chn);
    for (int i = 0; i < frames; ++i) for (int k = 0; k < chn; ++k) inter[(size_t)(i * chn + k)] = buf.getSample(k, i);
    const auto out = sp->drumsFolder().getChildFile(f.getFileNameWithoutExtension() + ".wav").getNonexistentSibling(false);
    airdaw::WavWriter w;
    if (!w.open(out.getFullPathName().toStdString(), chn, (int)std::lround(r->sampleRate), 32) || !w.write(inter.data(), (size_t)frames)) { sp->ctx.note("Cannot write " + out.getFullPathName()); return; }
    w.close();
    if (!e->setPadSound(sp->track, sp->selPad, out.getFullPathName().toStdString(), f.getFileNameWithoutExtension().toStdString())) { sp->ctx.note("Cannot load " + f.getFileName()); return; }
    e->hitPad(sp->track, sp->selPad, 0.9f);
    sp->refreshPadEditor(); sp->pads.repaint(); sp->roll.repaint();
    sp->ctx.note("Pad " + juce::String(sp->selPad + 1) + ": " + f.getFileName());
  });
}

void DrumContent::startSampling() {
  auto* e = ctx.engine(); if (!e) return;
  const int id = sampleIn_.getSelectedId();
  int l = 0, r = -1;
  if (id == 500) { l = kSystemInL; r = kSystemInR; ctx.samplingSystem = true; }
  else if (id >= 100) { l = id - 100; r = l + 1; }
  else l = id - 1;
  std::vector<float> junk(8192); while (e->readSamplerTap(junk.data(), 4096) > 0) {}  // anything left from before
  take_.clear(); sampLevel_ = 0.f;
  e->setSamplerInput(l, r);
  sampling_ = true;
  rec_.setButtonText("Stop"); rec_.setToggleState(true, juce::dontSendNotification);
  ctx.note("Sampling pad " + juce::String(selPad + 1) + ": play the sound, then press Stop (20 s at most)");
}

void DrumContent::stopSampling(bool keep) {
  auto* e = ctx.engine();
  if (e) e->setSamplerInput(-1, -1);
  ctx.samplingSystem = false;
  sampling_ = false;
  rec_.setButtonText("Sample"); rec_.setToggleState(false, juce::dontSendNotification);
  if (!keep || !e) return;
  // trim the silence before and after (a little room kept before the start)
  const size_t frames = take_.size() / 2;
  size_t a = frames, b = 0;
  for (size_t i = 0; i < frames; ++i) if (std::abs(take_[i * 2]) > 0.01f || std::abs(take_[i * 2 + 1]) > 0.01f) { a = i; break; }
  for (size_t i = frames; i-- > 0;) if (std::abs(take_[i * 2]) > 0.002f || std::abs(take_[i * 2 + 1]) > 0.002f) { b = i + 1; break; }
  if (a >= b) { ctx.note("Nothing was heard on that input: nothing sampled"); return; }
  a = a > (size_t)(e->sampleRate() * 0.003) ? a - (size_t)(e->sampleRate() * 0.003) : 0;
  bool stereo = false;
  for (size_t i = a; i < b && !stereo; ++i) stereo = std::abs(take_[i * 2] - take_[i * 2 + 1]) > 1e-4f;
  std::vector<float> out;
  for (size_t i = a; i < b; ++i) { out.push_back(take_[i * 2]); if (stereo) out.push_back(take_[i * 2 + 1]); }
  const size_t n = b - a, fade = juce::jmin(n / 4, (size_t)(e->sampleRate() * 0.005));  // a short fade at the end
  for (size_t i = 0; i < fade; ++i) for (int c = 0; c < (stereo ? 2 : 1); ++c) out[(n - 1 - i) * (stereo ? 2 : 1) + (size_t)c] *= (float)i / (float)fade;
  const auto name = juce::String(e->pad(track, selPad).name.empty() ? "Pad" : e->pad(track, selPad).name) + " sample";
  const auto file = drumsFolder().getChildFile(juce::File::createLegalFileName(name) + ".wav").getNonexistentSibling(false);
  airdaw::WavWriter w;
  if (!w.open(file.getFullPathName().toStdString(), stereo ? 2 : 1, (int)std::lround(e->sampleRate()), 32) || !w.write(out.data(), n)) { ctx.note("Cannot write " + file.getFullPathName()); return; }
  w.close();
  if (!e->setPadSound(track, selPad, file.getFullPathName().toStdString(), name.toStdString())) { ctx.note("Cannot load the sample"); return; }
  refreshPadEditor(); pads.repaint(); roll.repaint();
  ctx.note("Pad " + juce::String(selPad + 1) + " sampled: " + juce::String((double)n / e->sampleRate(), 2) + " s (in the project's drums folder)");
}

// ---------------------------------------------------------------- editing
void DrumContent::quantize() {
  auto& ns = notes();
  const double g = gridBeats(), sw = swing_.getValue() / 100.0;
  std::vector<int> which = selected;
  if (which.empty()) for (int i = 0; i < (int)ns.size(); ++i) which.push_back(i);
  for (int i : which) {
    auto& n = ns[(size_t)i];
    const double k = std::round(n.beat / g);
    n.beat = juce::jmax(0.0, k * g + (((long long)k % 2 != 0) ? sw * g / 3.0 : 0.0));
  }
  publish(); roll.repaint();
  ctx.note("Quantised " + juce::String((int)which.size()) + " notes to " + grid_.getText().fromFirstOccurrenceOf("Grid ", false, false)
           + (sw > 0 ? " with " + juce::String((int)swing_.getValue()) + "% swing" : juce::String()));
}

void DrumContent::copySel() {
  clip_.clear(); auto& ns = notes();
  for (int i : selected) if (i < (int)ns.size()) clip_.push_back(ns[(size_t)i]);
}
void DrumContent::paste() {  // after the copied notes (whole bars on), like repeating them
  if (clip_.empty()) return;
  auto& ns = notes();
  double lo = 1e18, hi = 0; for (auto& n : clip_) { lo = juce::jmin(lo, n.beat); hi = juce::jmax(hi, n.beat + n.len); }
  const double bar = (double)bpb(), span = juce::jmax(bar, std::ceil((hi - std::floor(lo / bar) * bar) / bar - 1e-9) * bar);
  selected.clear();
  for (auto& n : clip_) { auto m = n; m.beat += span; if (m.beat < lengthBeats() || !patterns()) { ns.push_back(m); selected.push_back((int)ns.size() - 1); } }
  clip_.clear(); for (int i : selected) clip_.push_back(ns[(size_t)i]);  // the next paste goes after this one
  publish(); roll.repaint();
}
void DrumContent::duplicateSel() {
  if (selected.empty()) { ctx.note("Select some notes first (Ctrl+drag, or Ctrl+A)"); return; }
  copySel(); paste();
}
void DrumContent::deleteSel() {
  auto& ns = notes();
  std::vector<int> s = selected; std::sort(s.rbegin(), s.rend());
  for (int i : s) if (i < (int)ns.size()) ns.erase(ns.begin() + i);
  selected.clear(); publish(); roll.repaint();
}

bool DrumContent::keyPressed(const juce::KeyPress& k, juce::Component*) {
  const auto m = k.getModifiers();
  if (m.isCommandDown() && k.getKeyCode() == 'S') { if (ctx.save) ctx.save(m.isShiftDown()); return true; }
  if (m.isCommandDown() && k.getKeyCode() == 'Z') { if (ctx.undoStep) ctx.undoStep(m.isShiftDown()); return true; }
  if (m.isCommandDown() && k.getKeyCode() == 'Y') { if (ctx.undoStep) ctx.undoStep(true); return true; }
  if (m.isCommandDown() && k.getKeyCode() == 'A') { selected.clear(); for (int i = 0; i < (int)notes().size(); ++i) selected.push_back(i); roll.repaint(); return true; }
  if (m.isCommandDown() && k.getKeyCode() == 'C') { copySel(); return true; }
  if (m.isCommandDown() && k.getKeyCode() == 'V') { paste(); return true; }
  if (m.isCommandDown() && k.getKeyCode() == 'D') { duplicateSel(); return true; }
  if (k == juce::KeyPress::deleteKey || k == juce::KeyPress::backspaceKey) { deleteSel(); return true; }
  if (!m.isAnyModifierKeyDown() && k.getKeyCode() == 'Q') { quantize(); return true; }
  if (!m.isAnyModifierKeyDown() && k.getKeyCode() == 'V') { vel_.setToggleState(!vel_.getToggleState(), juce::sendNotificationSync); return true; }
  return false;
}

void DrumContent::timerCallback() {
  auto* e = ctx.engine(); if (!e) return;
  syncFromEngine();
  if ((instrumentMode() ? 1 : 0) != kindShown_) { resized(); repaint(); }  // changed elsewhere (undo, a loaded project)
  if (e->instrument(track) != instShown_) {  // the instrument changed (chosen here, undo, a loaded project)
    instShown_ = e->instrument(track);
    buildInstrumentBox();
    if (instShown_) instInfo_.setText(juce::String(instShown_->name()) + (instShown_->latencySamples() > 0 ? ", " + juce::String(instShown_->latencySamples()) + " samples of delay (compensated)" : juce::String())
                                      + "\nPlay it from the keys at the left of the piano roll, or your MIDI controller (armed MIDI tracks hear it; with none armed, the track whose window is open).",
                                      juce::dontSendNotification);
  }
  arm_.setToggleState(e->midiChannel(track).armed.load(), juce::dontSendNotification);
  modeTimeline_.setToggleState(!patterns(), juce::dontSendNotification);
  modePatterns_.setToggleState(patterns(), juce::dontSendNotification);
  if (sampling_) {
    float buf[8192];
    size_t got;
    while ((got = e->readSamplerTap(buf, 4096)) > 0) {
      take_.insert(take_.end(), buf, buf + got * 2);
      for (size_t i = 0; i < got * 2; ++i) sampLevel_ = juce::jmax(sampLevel_, std::abs(buf[i]));
    }
    rec_.setButtonText("Stop  " + juce::String(juce::jmax(-60.f, juce::Decibels::gainToDecibels(sampLevel_)), 0) + " dB");
    sampLevel_ *= 0.8f;
    if ((double)take_.size() / 2.0 > e->sampleRate() * 20.0) stopSampling(true);
  }
  if (e->transport().playing.load()) {
    const double ph = playheadBeat();
    if (follow_.getToggleState() && ph >= 0) {
      const double vis = (roll.getWidth() - DrumRoll::kNames) / roll.pxPerBeat;
      if (ph < roll.scroll || ph > roll.scroll + vis * 0.9) { roll.scrollTo(juce::jmax(0.0, ph - vis * 0.1)); hbar_.setCurrentRangeStart(roll.scroll, juce::dontSendNotification); }
    }
    roll.repaint();
    if (patterns()) songRow.repaint();
  }
}

void DrumContent::paint(juce::Graphics& g) {
  g.fillAll(juce::Colour(0xff0b0b0c));
  g.setColour(Theme::dim()); g.setFont(Theme::uiFont(12.f));
  g.setColour(juce::Colour(0x14ffffff)); g.fillRect(pads.getRight() + 9, 44, 1, getHeight() - 56);
}

void DrumContent::resized() {
  const bool inst = instrumentMode();
  kindShown_ = inst ? 1 : 0;
  for (juce::Component* c : std::initializer_list<juce::Component*>{&pads, &kit_, &saveKit_, &padName_, &sound_, &file_, &rec_, &sampleIn_, &gain_, &pan_,
                                                                    &tune_, &choke_, &mute_, &midiLbl_, &learn_, &info_})
    c->setVisible(!inst);
  for (juce::Component* c : std::initializer_list<juce::Component*>{&instBox_, &instOpen_, &instScan_, &instInfo_}) c->setVisible(inst);
  typeDrums_.setToggleState(!inst, juce::dontSendNotification); typeInst_.setToggleState(inst, juce::dontSendNotification);
  if (auto* w = findParentComponentOfClass<juce::DocumentWindow>())
    if (auto* e = ctx.engine()) w->setName("AirDAW - " + juce::String(e->midiChannel(track).name) + (inst ? " (instrument)" : " (drum machine)"));
  auto r = getLocalBounds().reduced(12);
  auto top = r.removeFromTop(30);
  typeDrums_.setBounds(top.removeFromLeft(120)); typeInst_.setBounds(top.removeFromLeft(110)); top.removeFromLeft(16);
  if (!inst) { kit_.setBounds(top.removeFromLeft(180)); top.removeFromLeft(6); saveKit_.setBounds(top.removeFromLeft(90)); }
  top.removeFromLeft(24);
  modeTimeline_.setBounds(top.removeFromLeft(90)); modePatterns_.setBounds(top.removeFromLeft(90)); top.removeFromLeft(24);
  arm_.setBounds(top.removeFromLeft(90)); top.removeFromLeft(8);
  inputQ_.setBounds(top.removeFromLeft(220));
  r.removeFromTop(12);
  // left: pads and the pad editor (an instrument: its choice and its window)
  auto left = r.removeFromLeft(380); r.removeFromLeft(20);
  if (inst) {
    instBox_.setBounds(left.removeFromTop(30)); left.removeFromTop(8);
    instOpen_.setBounds(left.removeFromTop(30)); left.removeFromTop(8);
    instScan_.setBounds(left.removeFromTop(28)); left.removeFromTop(12);
    instInfo_.setBounds(left.removeFromTop(160));
    left = {};
  }
  pads.setBounds(left.removeFromTop(juce::jlimit(300, 420, getHeight() - 400))); left.removeFromTop(10);
  padName_.setBounds(left.removeFromTop(26)); left.removeFromTop(6);
  sound_.setBounds(left.removeFromTop(26)); left.removeFromTop(6);
  { auto row = left.removeFromTop(26); file_.setBounds(row.removeFromLeft(120)); row.removeFromLeft(8); rec_.setBounds(row.removeFromLeft(110)); row.removeFromLeft(8); sampleIn_.setBounds(row); }
  left.removeFromTop(8);
  {
    auto row = left.removeFromTop(96);
    for (auto* k : {&gain_, &pan_, &tune_}) k->setBounds(row.removeFromLeft(86));
    row.removeFromLeft(8);
    choke_.setBounds(row.removeFromTop(26).withY(row.getY() + 14)); mute_.setBounds(row.getX(), row.getY() + 50, row.getWidth(), 24);
  }
  left.removeFromTop(6);
  { auto row = left.removeFromTop(24); midiLbl_.setBounds(row.removeFromLeft(230)); learn_.setBounds(row.removeFromLeft(80)); }
  info_.setBounds(left.removeFromTop(40));
  // right: toolbar, patterns, the roll
  auto bar = r.removeFromTop(28);
  grid_.setBounds(bar.removeFromLeft(140)); bar.removeFromLeft(6);
  quant_.setBounds(bar.removeFromLeft(86)); bar.removeFromLeft(6);
  swing_.setBounds(bar.removeFromLeft(160)); bar.removeFromLeft(8);
  dup_.setBounds(bar.removeFromLeft(86)); bar.removeFromLeft(6);
  clear_.setBounds(bar.removeFromLeft(70)); bar.removeFromLeft(10);
  vel_.setBounds(bar.removeFromLeft(86)); bar.removeFromLeft(10);
  zoomIn_.setBounds(bar.removeFromRight(30)); zoomOut_.setBounds(bar.removeFromRight(30)); bar.removeFromRight(8);
  follow_.setBounds(bar.removeFromRight(80));
  r.removeFromTop(8);
  const bool pm = patterns();
  for (juce::Component* c : std::initializer_list<juce::Component*>{&bars_, &copyPat_, &delPat_, &toTimeline_, &songRow}) c->setVisible(pm);
  for (auto& b : patBtn_) b.setVisible(pm);
  if (pm) {
    auto area = r.removeFromTop(54);
    auto side = area.removeFromRight(300);
    { auto row = side.removeFromTop(25); bars_.setBounds(row.removeFromLeft(90)); row.removeFromLeft(6); toTimeline_.setBounds(row); }
    side.removeFromTop(4);
    { auto row = side.removeFromTop(25); copyPat_.setBounds(row.removeFromLeft(150)); row.removeFromLeft(6); delPat_.setBounds(row); }
    area.removeFromRight(10);
    const int bw = juce::jmin(40, area.getWidth() / 16);
    for (int i = 0; i < kPatterns; ++i) patBtn_[(size_t)i].setBounds(area.getX() + (i % 16) * bw, area.getY() + (i / 16) * 27, bw - 2, 25);
    r.removeFromTop(6);
    songRow.setBounds(r.removeFromTop(34).withTrimmedLeft(DrumRoll::kNames));
    r.removeFromTop(6);
  }
  hbar_.setBounds(r.removeFromBottom(12).withTrimmedLeft(DrumRoll::kNames));
  roll.setBounds(r);
  const double vis = juce::jmax(1.0, (roll.getWidth() - DrumRoll::kNames) / roll.pxPerBeat);
  hbar_.setRangeLimits(0.0, juce::jmax(lengthBeats(), vis), juce::dontSendNotification);
  hbar_.setCurrentRange(roll.scroll, vis, juce::dontSendNotification);
  roll.resized();  // its row height follows the kind
}

}  // namespace ui

#include "ExportDialog.h"

namespace ui {

static juce::String timeText(double s) {
  s = juce::jmax(0.0, s);
  const int ms = (int)std::llround(s * 1000.0);
  return juce::String::formatted("%d:%02d.%03d", ms / 60000, (ms / 1000) % 60, ms % 1000);
}
static double parseTime(const juce::String& t) {  // "m:ss.mmm", "ss.mmm" or "h:mm:ss"
  auto parts = juce::StringArray::fromTokens(t.trim(), ":", "");
  double s = 0.0;
  for (auto& p : parts) s = s * 60.0 + p.getDoubleValue();
  return s;
}

// ---------------------------------------------------------------- waveform
void ExportWave::build(airdaw::Engine& e, juce::int64 songEnd) {
  sr = e.sampleRate();
  len_ = juce::jmax(1.0, (double)songEnd + sr * 2.0);  // room for the tail after the song
  const int nb = 1400;
  peaks_.assign((size_t)nb, 0.f);
  for (int t = 0; t < airdaw::kMaxTracks; ++t) {
    if (e.track(t).mute.load()) continue;
    if (e.comp(t)) {
      const auto tEnd = e.trackEnd(t);
      for (juce::int64 p = 0; p < tEnd; p += 16) {
        float l, r; if (!e.trackFrameAt(t, p, l, r)) continue;
        auto& v = peaks_[(size_t)juce::jlimit(0, nb - 1, (int)((double)p / len_ * nb))]; v = juce::jmax(v, juce::jmax(std::abs(l), std::abs(r)));
      }
      continue;
    }
    auto* tk = e.track(t).take.load(); if (!tk) continue;
    const bool st = !tk->r.empty();
    for (size_t i = 0; i < tk->l.size(); i += 16) {
      const double s = (double)tk->start + (double)i;
      auto& v = peaks_[(size_t)juce::jlimit(0, nb - 1, (int)(s / len_ * nb))];
      v = juce::jmax(v, juce::jmax(std::abs(tk->l[i]), st ? std::abs(tk->r[i]) : 0.f));
    }
  }
}

int ExportWave::handleAt(float x) const {
  const float ds = std::abs(x - xAt((double)start)), de = std::abs(x - xAt((double)end));
  if (juce::jmin(ds, de) > 9.f) return -1;
  return ds <= de ? 0 : 1;
}

void ExportWave::paint(juce::Graphics& g) {
  auto& t = T();
  auto a = area();
  g.setColour(juce::Colour(0xff050506)); g.fillRoundedRectangle(getLocalBounds().toFloat(), 6.f);
  g.setColour(juce::Colours::black); g.drawRoundedRectangle(getLocalBounds().toFloat().reduced(0.5f), 6.f, 1.f);
  // seconds ruler
  g.setFont(Theme::monoFont(9.5f));
  const double secs = len_ / sr;
  const double stepS = secs > 600 ? 60 : secs > 240 ? 30 : secs > 90 ? 10 : secs > 30 ? 5 : 1;
  for (double s = 0; s < secs; s += stepS) {
    const float x = xAt(s * sr);
    g.setColour(juce::Colours::white.withAlpha(0.07f)); g.drawVerticalLine((int)x, a.getY(), a.getBottom());
    g.setColour(Theme::dim()); g.drawText(timeText(s).upToLastOccurrenceOf(".", false, false), (int)x + 2, 1, 50, 12, juce::Justification::centredLeft);
  }
  // waveform: brighter inside the range
  const float mid = a.getCentreY(), hh = a.getHeight() * 0.48f;
  const int nb = (int)peaks_.size();
  for (int px = 0; px < (int)a.getWidth(); ++px) {
    const double s0 = (double)px / a.getWidth() * len_, s1 = (double)(px + 1) / a.getWidth() * len_;
    const int b0 = juce::jlimit(0, nb - 1, (int)(s0 / len_ * nb)), b1 = juce::jlimit(0, nb - 1, (int)(s1 / len_ * nb));
    float v = 0.f; for (int b = b0; b <= b1; ++b) v = juce::jmax(v, peaks_[(size_t)b]);
    const float h = juce::jmax(0.5f, std::sqrt(juce::jmin(1.f, v)) * hh);
    const bool in = s0 >= (double)start && s0 <= (double)end;
    g.setColour(in ? t.am().withAlpha(0.85f) : t.am().withAlpha(0.22f));
    g.fillRect(a.getX() + (float)px, mid - h, 1.f, 2.f * h);
  }
  // the tail after the end
  const float xe = xAt((double)end), xt = xAt((double)end + tail * sr);
  if (xt > xe + 1.f) {
    g.setColour(t.am().withAlpha(0.10f)); g.fillRect(juce::Rectangle<float>(xe, a.getY(), xt - xe, a.getHeight()));
    g.setColour(Theme::dim()); g.setFont(Theme::uiFont(10.f));
    if (xt - xe > 26.f) g.drawText("tail", juce::Rectangle<float>(xe, a.getBottom() - 14.f, xt - xe, 12.f), juce::Justification::centred);
  }
  // the handles
  for (int h = 0; h < 2; ++h) {
    const float x = xAt((double)(h == 0 ? start : end));
    g.setColour(Theme::cream()); g.fillRect(x - 1.f, a.getY(), 2.f, a.getHeight());
    juce::Path tab; const float w = 9.f;
    if (h == 0) tab.addTriangle(x, a.getY(), x + w, a.getY(), x, a.getY() + w * 1.4f);
    else tab.addTriangle(x, a.getY(), x - w, a.getY(), x, a.getY() + w * 1.4f);
    g.fillPath(tab);
  }
  if (playhead >= 0) { g.setColour(juce::Colours::white); g.fillRect(xAt((double)playhead) - 0.5f, a.getY(), 1.f, a.getHeight()); }
}

void ExportWave::mouseMove(const juce::MouseEvent& e) {
  setMouseCursor(handleAt((float)e.x) >= 0 ? juce::MouseCursor::LeftRightResizeCursor : juce::MouseCursor::NormalCursor);
}

void ExportWave::mouseDown(const juce::MouseEvent& e) {
  drag_ = handleAt((float)e.x);
  if (drag_ >= 0) { dragFrom_ = (double)(drag_ == 0 ? start : end); dragX_ = e.x; return; }
  if (onClick) onClick((juce::int64)sampleAt((float)e.x));
}

void ExportWave::mouseDrag(const juce::MouseEvent& e) {
  if (drag_ < 0) return;
  const double perPx = len_ / area().getWidth() * (e.mods.isShiftDown() ? 0.05 : 1.0);
  double s = dragFrom_ + ((double)e.x - dragX_) * perPx;
  if (e.mods.isShiftDown()) { dragFrom_ = s; dragX_ = e.x; }  // fine: keep moving from here
  const auto minLen = (juce::int64)(sr * 0.1);
  if (drag_ == 0) start = (juce::int64)juce::jlimit(0.0, (double)(end - minLen), s);
  else end = (juce::int64)juce::jlimit((double)(start + minLen), len_, s);
  repaint();
  if (onChange) onChange();
}

void ExportWave::mouseUp(const juce::MouseEvent&) {
  if (drag_ >= 0 && onReleased) onReleased(drag_);
  drag_ = -1;
}

// ---------------------------------------------------------------- the window's content
ExportContent::ExportContent(AppCtx& ctx, const exporter::Settings& s, juce::int64 songEnd, juce::String warning)
    : ctx_(ctx), s_(s), songEnd_(songEnd), warning_(std::move(warning)) {
  auto* e = ctx_.engine();
  if (e) {
    sr_ = e->sampleRate();
    loopIn_ = e->transport().loopIn.load(); loopOut_ = e->transport().loopOut.load();
    wave_.build(*e, songEnd_);
  }
  if (s_.end <= s_.start) { s_.start = 0; s_.end = songEnd_; }
  wave_.start = s_.start; wave_.end = s_.end; wave_.tail = s_.tail;
  for (juce::Component* c : std::initializer_list<juce::Component*>{&wave_, &startT_, &endT_, &length_, &notes_, &startL_, &startR_, &endL_, &endR_,
                                                                    &playStart_, &playEnd_, &stop_, &whole_, &loop_, &export_, &cancel_,
                                                                    &what_, &format_, &quality_, &rate_, &norm_, &tail_, &stemsMaster_})
    addAndMakeVisible(c);
  wave_.onChange = [this] { s_.start = wave_.start; s_.end = wave_.end; refresh(); };
  wave_.onReleased = [this](int which) {  // let go of a handle: hear it
    if (which == 0) listenFrom(s_.start, -1); else listenFrom(juce::jmax(s_.start, s_.end - (juce::int64)(sr_ * 3.0)), s_.end);
  };
  wave_.onClick = [this](juce::int64 p) { listenFrom(p, -1); };
  for (auto* l : {&startT_, &endT_}) {
    l->setEditable(true); l->setJustificationType(juce::Justification::centred);
    l->setColour(juce::Label::backgroundColourId, juce::Colour(0xff050506)); l->setColour(juce::Label::outlineColourId, juce::Colour(0xff2a2a2c));
    l->setColour(juce::Label::textColourId, Theme::cream()); l->setFont(Theme::monoFont(13.f));
    l->setTooltip("Type a time (m:ss.mmm)");
  }
  startT_.onTextChange = [this] {
    s_.start = juce::jlimit<juce::int64>(0, s_.end - (juce::int64)(sr_ * 0.1), (juce::int64)(parseTime(startT_.getText()) * sr_));
    refresh(); listenFrom(s_.start, -1);
  };
  endT_.onTextChange = [this] {
    s_.end = juce::jmax<juce::int64>(s_.start + (juce::int64)(sr_ * 0.1), (juce::int64)(parseTime(endT_.getText()) * sr_));
    refresh(); listenFrom(juce::jmax(s_.start, s_.end - (juce::int64)(sr_ * 3.0)), s_.end);
  };
  startL_.onClick = [this] { nudge(0, -0.01); }; startR_.onClick = [this] { nudge(0, 0.01); };
  endL_.onClick = [this] { nudge(1, -0.01); }; endR_.onClick = [this] { nudge(1, 0.01); };
  for (auto* b : {&startL_, &startR_, &endL_, &endR_}) b->setTooltip("Move 10 ms");
  playStart_.setButtonText(juce::String(juce::CharPointer_UTF8("\xe2\x96\xb6 From start")));
  playStart_.setTooltip("Play from the start handle");
  playStart_.onClick = [this] { listenFrom(s_.start, -1); };
  playEnd_.setButtonText(juce::String(juce::CharPointer_UTF8("\xe2\x96\xb6 To end")));
  playEnd_.setTooltip("Play the last 3 seconds and stop where the export stops (before the tail)");
  playEnd_.onClick = [this] { listenFrom(juce::jmax(s_.start, s_.end - (juce::int64)(sr_ * 3.0)), s_.end); };
  stop_.setButtonText(juce::String(juce::CharPointer_UTF8("\xe2\x96\xa0 Stop")));
  stop_.onClick = [this] { stopListening(); };
  whole_.setButtonText("Whole song");
  whole_.onClick = [this] { s_.start = 0; s_.end = songEnd_; refresh(); };
  loop_.setButtonText("Loop region");
  loop_.setEnabled(loopOut_ > loopIn_);
  loop_.onClick = [this] { if (loopOut_ > loopIn_) { s_.start = loopIn_; s_.end = loopOut_; refresh(); } };

  what_.addItem("The mix", exporter::Mix + 1);
  what_.addItem("The mix and track stems", exporter::MixTrackStems + 1);
  what_.addItem("The mix and bus stems", exporter::MixBusStems + 1);
  what_.addItem("Track stems only", exporter::TrackStems + 1);
  what_.addItem("Bus stems only", exporter::BusStems + 1);
  what_.setSelectedId(s_.what + 1, juce::dontSendNotification);
  for (int f = 0; f < exporter::kNumFormats; ++f) {
    format_.addItem(exporter::formatName(f) + (exporter::formatAvailable(f) ? "" : "  (no encoder on this PC)"), f + 1);
    format_.setItemEnabled(f + 1, exporter::formatAvailable(f));
  }
  format_.setSelectedId(s_.format + 1, juce::dontSendNotification);
  rate_.addItem("Project rate (" + juce::String(sr_ / 1000.0, std::fmod(sr_, 1000.0) != 0.0 ? 1 : 0) + " kHz)", 1);
  for (int r : {44100, 48000, 88200, 96000, 192000}) rate_.addItem(juce::String(r / 1000.0, r % 1000 ? 1 : 0) + " kHz", r);
  rate_.setSelectedId(s_.rate > 0 ? s_.rate : 1, juce::dontSendNotification);
  for (int n = 0; n <= exporter::Lufs23; ++n) norm_.addItem(exporter::normName(n), n + 1);
  norm_.setSelectedId(s_.norm + 1, juce::dontSendNotification);
  for (double t : {0.0, 1.0, 2.0, 4.0, 8.0}) tail_.addItem(t == 0.0 ? juce::String("No tail") : juce::String((int)t) + " s", (int)(t * 10) + 1);
  tail_.setSelectedId((int)(s_.tail * 10) + 1, juce::dontSendNotification);
  if (tail_.getSelectedId() == 0) tail_.setSelectedId(21, juce::dontSendNotification);
  tail_.setTooltip("Keeps rendering after the end so reverb and delay tails ring out");
  stemsMaster_.setButtonText("Master inserts on stems");
  stemsMaster_.setToggleState(s_.stemsMaster, juce::dontSendNotification);
  stemsMaster_.setTooltip("On: stems go through the master's plugins too (as heard). Off: the master's plugins are left out of the stems.");
  rebuildQuality();
  for (auto* c : {&what_, &format_, &quality_, &rate_, &norm_, &tail_}) c->onChange = [this, c] { if (c == &format_) rebuildQuality(); readControls(); };
  stemsMaster_.onClick = [this] { readControls(); };
  notes_.setColour(juce::Label::textColourId, Theme::dim());
  notes_.setJustificationType(juce::Justification::topLeft);
  length_.setColour(juce::Label::textColourId, Theme::cream());
  export_.setButtonText(juce::String(juce::CharPointer_UTF8("Export\xe2\x80\xa6")));
  export_.onClick = [this] { readControls(); stopListening(); if (onExport) onExport(s_); };
  cancel_.setButtonText("Cancel");
  cancel_.onClick = [this] { stopListening(); if (onCancel) onCancel(); };
  readControls();
  setSize(780, 600);
  startTimerHz(30);
}

ExportContent::~ExportContent() { stopListening(); }

void ExportContent::rebuildQuality() {
  const int f = format_.getSelectedId() - 1;
  quality_.clear(juce::dontSendNotification);
  auto bitsItems = [&](bool f32) {
    quality_.addItem("16-bit (dithered)", 16); quality_.addItem("24-bit", 24);
    if (f32) quality_.addItem("32-bit float", 32);
    quality_.setSelectedId(s_.bits == 32 && !f32 ? 24 : s_.bits, juce::dontSendNotification);
  };
  auto kbpsItems = [&](std::initializer_list<int> l, int def) {
    bool has = false; for (int k : l) { quality_.addItem(juce::String(k) + " kbps", 1000 + k); has |= k == s_.kbps; }
    quality_.setSelectedId(1000 + (has ? s_.kbps : def), juce::dontSendNotification);
  };
  if (f == exporter::Wav) bitsItems(true);
  else if (f == exporter::Flac) bitsItems(false);
  else if (f == exporter::Aac) kbpsItems({192, 160, 128, 96}, 192);
  else kbpsItems({320, 256, 192, 160, 128}, 320);
}

void ExportContent::readControls() {
  s_.what = juce::jmax(0, what_.getSelectedId() - 1);
  s_.format = juce::jmax(0, format_.getSelectedId() - 1);
  const int q = quality_.getSelectedId();
  if (q >= 1000) s_.kbps = q - 1000; else if (q > 0) s_.bits = q;
  s_.rate = rate_.getSelectedId() > 1 ? rate_.getSelectedId() : 0;
  s_.norm = juce::jmax(0, norm_.getSelectedId() - 1);
  s_.tail = (tail_.getSelectedId() - 1) / 10.0;
  s_.stemsMaster = stemsMaster_.getToggleState();
  stemsMaster_.setVisible(s_.stems());
  norm_.setEnabled(s_.mix());
  refresh();
}

void ExportContent::refresh() {
  wave_.start = s_.start; wave_.end = s_.end; wave_.tail = s_.tail; wave_.repaint();
  startT_.setText(timeText((double)s_.start / sr_), juce::dontSendNotification);
  endT_.setText(timeText((double)s_.end / sr_), juce::dontSendNotification);
  juce::String len = "Length " + timeText((double)(s_.end - s_.start) / sr_);
  if (s_.tail > 0) len << " + " << juce::String((int)s_.tail) << " s tail";
  length_.setText(len, juce::dontSendNotification);
  juce::StringArray n;
  if (warning_.isNotEmpty()) n.add(warning_);
  const int outRate = exporter::outputRate(s_, sr_);
  if ((s_.format == exporter::Mp3 || s_.format == exporter::Aac) && outRate != (s_.rate > 0 ? s_.rate : (int)std::lround(sr_)))
    n.add(exporter::formatName(s_.format) + " is made at " + juce::String(outRate / 1000.0, 1) + " kHz (it allows 44.1 or 48 kHz only).");
  if (s_.stems() && !s_.mix()) n.add("Stems keep their levels (normalising is for the mix).");
  else if (s_.stems() && s_.norm != exporter::NormOff) n.add("The stems get the mix's normalising gain, so they still add up to the mix.");
  if (s_.stems()) n.add(s_.what == exporter::TrackStems || s_.what == exporter::MixTrackStems
                            ? "Track stems: one file per playing track, as heard through its bus."
                            : "Bus stems: one file per bus with its tracks, plus each track that goes straight to the master.");
  if (s_.norm >= exporter::Lufs14 && s_.mix()) n.add("Loudness targets never push the peak above -1 dBTP (no limiter is added).");
  notes_.setText(n.joinIntoString("\n"), juce::dontSendNotification);
}

void ExportContent::nudge(int which, double seconds) {
  const auto d = (juce::int64)std::llround(seconds * sr_), minLen = (juce::int64)(sr_ * 0.1);
  if (which == 0) { s_.start = juce::jlimit<juce::int64>(0, s_.end - minLen, s_.start + d); refresh(); listenFrom(s_.start, -1); }
  else { s_.end = juce::jmax<juce::int64>(s_.start + minLen, s_.end + d); refresh(); listenFrom(juce::jmax(s_.start, s_.end - (juce::int64)(sr_ * 3.0)), s_.end); }
}

// Plays the live session from pos (and stops at stopAt). The loop is switched off while listening and put back after.
void ExportContent::listenFrom(juce::int64 pos, juce::int64 stopAt) {
  auto* e = ctx_.engine(); if (!e) return;
  auto& tr = e->transport();
  if (tr.recording.load()) return;
  if (!listening_) { savedLoop_ = tr.loopOn.load(); listening_ = true; }
  tr.loopOn = false;
  tr.seek(pos);
  tr.play();
  stopAt_ = stopAt;
  ctx_.requireAudio("Listening");
}

void ExportContent::stopListening() {
  auto* e = ctx_.engine();
  if (listening_ && e) { e->transport().stop(); e->transport().loopOn = savedLoop_; }
  listening_ = false; stopAt_ = -1;
  wave_.playhead = -1; wave_.repaint();
}

void ExportContent::timerCallback() {
  auto* e = ctx_.engine(); if (!e) return;
  auto& tr = e->transport();
  const bool playing = tr.playing.load();
  const auto pos = tr.pos.load();
  if (listening_ && stopAt_ >= 0 && playing && tr.seekReq.load() < 0 && pos >= stopAt_) { stopListening(); return; }
  if (listening_ && !playing) { stopListening(); return; }
  const auto ph = playing ? pos : -1;
  if (ph != wave_.playhead) { wave_.playhead = ph; wave_.repaint(); }
}

void ExportContent::paint(juce::Graphics& g) {
  g.fillAll(juce::Colour(0xff0b0b0c));
  auto head = [&](int y, const char* s) {
    g.setColour(juce::Colour(0x14ffffff)); g.fillRect(16, y - 6, getWidth() - 32, 1);
    g.setColour(Theme::cream()); g.setFont(Theme::spaced(Theme::uiFont(11.5f, true), 0.18f));
    g.drawText(s, 16, y, getWidth() - 32, 20, juce::Justification::centredLeft);
  };
  head(12, "RANGE");
  head(what_.getY() - 34, "WHAT AND HOW");
  g.setColour(Theme::dim()); g.setFont(Theme::uiFont(13.f));
  auto lbl = [&](juce::Component& c, const char* s) { g.drawText(s, c.getX() - 112, c.getY(), 104, c.getHeight(), juce::Justification::centredRight); };
  lbl(what_, "Export"); lbl(format_, "Format"); lbl(quality_, "Quality"); lbl(rate_, "Sample rate"); lbl(norm_, "Normalise"); lbl(tail_, "Tail");
  g.drawText("Start", startT_.getX() - 46, startT_.getY(), 40, startT_.getHeight(), juce::Justification::centredRight);
  g.drawText("End", endT_.getX() - 40, endT_.getY(), 34, endT_.getHeight(), juce::Justification::centredRight);
}

void ExportContent::resized() {
  auto r = getLocalBounds().reduced(16);
  r.removeFromTop(26);
  wave_.setBounds(r.removeFromTop(130));
  r.removeFromTop(10);
  auto row = r.removeFromTop(28);
  row.removeFromLeft(48);
  startT_.setBounds(row.removeFromLeft(100)); row.removeFromLeft(4);
  startL_.setBounds(row.removeFromLeft(28)); startR_.setBounds(row.removeFromLeft(28));
  auto right = row.removeFromRight(214);
  endR_.setBounds(right.removeFromRight(28)); endL_.setBounds(right.removeFromRight(28)); right.removeFromRight(4);
  endT_.setBounds(right.removeFromRight(100));
  row.reduce(16, 0);
  const int bw = (row.getWidth() - 16) / 3;
  playStart_.setBounds(row.removeFromLeft(bw)); row.removeFromLeft(8);
  stop_.setBounds(row.removeFromLeft(bw)); row.removeFromLeft(8);
  playEnd_.setBounds(row.removeFromLeft(bw));
  r.removeFromTop(8);
  row = r.removeFromTop(28);
  whole_.setBounds(row.removeFromLeft(120)); row.removeFromLeft(8);
  loop_.setBounds(row.removeFromLeft(120)); row.removeFromLeft(16);
  length_.setBounds(row);
  r.removeFromTop(44);
  auto grid = [&](juce::Component& a, int wa, juce::Component* b, int wb) {
    auto rr = r.removeFromTop(28);
    a.setBounds(rr.withTrimmedLeft(120).withWidth(wa));
    if (b) b->setBounds(rr.withTrimmedLeft(120 + wa + 120).withWidth(wb));
    r.removeFromTop(10);
  };
  grid(what_, 240, nullptr, 0);
  stemsMaster_.setBounds(what_.getRight() + 24, what_.getY(), 240, 28);
  grid(format_, 240, &quality_, 160);
  grid(rate_, 240, &norm_, 260);
  grid(tail_, 120, nullptr, 0);
  auto bottom = r.removeFromBottom(32);
  cancel_.setBounds(bottom.removeFromRight(110)); bottom.removeFromRight(10);
  export_.setBounds(bottom.removeFromRight(130));
  r.removeFromBottom(8);
  notes_.setBounds(r.withTrimmedLeft(4));
}

}  // namespace ui

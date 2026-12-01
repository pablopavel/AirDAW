#include "Export.h"
#include "MfEncoder.h"
#include "airdaw/analysis.h"
#include "airdaw/render.h"
#include "airdaw/resample.h"
#include "airdaw/session.h"
#include "ui/Theme.h"

namespace exporter {

// ---------------------------------------------------------------- settings
void Settings::load(juce::PropertiesFile& p) {
  what = juce::jlimit(0, 4, p.getIntValue("export.what", Mix));
  format = juce::jlimit(0, kNumFormats - 1, p.getIntValue("export.format", Wav));
  bits = p.getIntValue("export.bits", 24); if (bits != 16 && bits != 24 && bits != 32) bits = 24;
  kbps = p.getIntValue("export.kbps", 320);
  rate = p.getIntValue("export.rate", 0);
  norm = juce::jlimit(0, 5, p.getIntValue("export.norm", NormOff));
  tail = juce::jlimit(0.0, 30.0, p.getDoubleValue("export.tail", 2.0));
  stemsMaster = p.getBoolValue("export.stemsMaster", false);
  if (!formatAvailable(format)) format = Wav;
}

void Settings::save(juce::PropertiesFile& p) const {
  p.setValue("export.what", what); p.setValue("export.format", format); p.setValue("export.bits", bits);
  p.setValue("export.kbps", kbps); p.setValue("export.rate", rate); p.setValue("export.norm", norm);
  p.setValue("export.tail", tail); p.setValue("export.stemsMaster", stemsMaster);
}

int Settings::fileBits() const {
  switch (format) {
    case Wav: return bits;
    case Flac: return juce::jmin(bits, 24);
    case Mp3: case Aac: return 16;
    default: return 32;  // Ogg Vorbis takes the float signal
  }
}

juce::String extension(int f) { const char* x[] = {".wav", ".flac", ".mp3", ".m4a", ".ogg"}; return x[juce::jlimit(0, kNumFormats - 1, f)]; }
juce::String formatName(int f) { const char* x[] = {"WAV", "FLAC", "MP3", "AAC (.m4a)", "Ogg Vorbis"}; return x[juce::jlimit(0, kNumFormats - 1, f)]; }
juce::String normName(int n) {
  const char* x[] = {"Off", "Peak to -1.0 dBTP", "Peak to -0.1 dBTP", "-14 LUFS (streaming)", "-16 LUFS (Apple Music, podcasts)", "-23 LUFS (broadcast)"};
  return x[juce::jlimit(0, 5, n)];
}

bool formatAvailable(int f) {
  if (f == Mp3) { static const bool ok = MfEncoder::available(false); return ok; }
  if (f == Aac) { static const bool ok = MfEncoder::available(true); return ok; }
  return f >= 0 && f < kNumFormats;
}

int outputRate(const Settings& s, double projectRate) {
  int r = s.rate > 0 ? s.rate : (int)std::lround(projectRate);
  if ((s.format == Mp3 || s.format == Aac) && r != 44100 && r != 48000) r = (r % 11025 == 0) ? 44100 : 48000;
  return r;
}

// ---------------------------------------------------------------- progress window
namespace {
class ProgressContent : public juce::Component, private juce::Timer {
 public:
  ProgressContent(double& p, std::function<juce::String()> status, std::function<void()> cancel) : bar_(p), status_(std::move(status)) {
    addAndMakeVisible(label_); addAndMakeVisible(bar_); addAndMakeVisible(cancel_);
    label_.setColour(juce::Label::textColourId, ui::Theme::cream());
    cancel_.setButtonText("Cancel"); cancel_.onClick = std::move(cancel);
    setSize(460, 120); startTimerHz(10); timerCallback();
  }
  void paint(juce::Graphics& g) override { g.fillAll(juce::Colour(0xff0b0b0c)); }
  void resized() override {
    auto r = getLocalBounds().reduced(16);
    label_.setBounds(r.removeFromTop(24)); r.removeFromTop(6);
    bar_.setBounds(r.removeFromTop(22)); r.removeFromTop(10);
    cancel_.setBounds(r.removeFromRight(100));
  }
 private:
  void timerCallback() override { label_.setText(status_(), juce::dontSendNotification); }
  juce::Label label_;
  juce::ProgressBar bar_;
  juce::TextButton cancel_;
  std::function<juce::String()> status_;
};

class ProgressWindow : public juce::DocumentWindow {
 public:
  ProgressWindow(juce::Component* c, std::function<void()> cancel)
      : DocumentWindow("AirDAW - Exporting", juce::Colour(0xff0b0b0c), DocumentWindow::closeButton), cancel_(std::move(cancel)) {
    setUsingNativeTitleBar(true);
    setContentOwned(c, true);
    centreWithSize(getWidth(), getHeight());
    setVisible(true);
  }
  void closeButtonPressed() override { if (cancel_) cancel_(); }
 private:
  std::function<void()> cancel_;
};

// TPDF dither to 16 bits: the value as an integer -32767..32767.
struct Dither {
  juce::Random rnd;
  int q(float x) { const float d = rnd.nextFloat() - rnd.nextFloat(); return juce::jlimit(-32767, 32767, juce::roundToInt(x * 32767.f + d)); }
};
}  // namespace

// ---------------------------------------------------------------- job
Job::Job(std::unique_ptr<airdaw::Engine> copy, const Settings& s, juce::File mixFile, juce::File stemDir,
         std::function<void(const juce::String&, bool, juce::File)> done)
    : juce::Thread("AirDAW export"), e_(std::move(copy)), s_(s), stemDir_(std::move(stemDir)), mixFile_(std::move(mixFile)), done_(std::move(done)) {
  auto& e = *e_;
  for (int t = 0; t < airdaw::kMaxTracks; ++t) { trackSolo_.push_back(e.track(t).solo.load()); trackMute_.push_back(e.track(t).mute.load()); }
  for (int b = 0; b < airdaw::kNumBuses; ++b) { busSolo_.push_back(e.bus(b).solo.load()); busMute_.push_back(e.bus(b).mute.load()); }
  for (int m = 0; m < airdaw::kMidiTracks; ++m) { midiSolo_.push_back(e.midiChannel(m).solo.load()); midiMute_.push_back(e.midiChannel(m).mute.load()); }
  std::vector<int> ids; for (int t = 0; t < airdaw::kMaxTracks; ++t) ids.push_back(t);
  for (int b = 0; b < airdaw::kNumBuses; ++b) ids.push_back(100 + b);
  ids.push_back(200);
  for (int m = 0; m < airdaw::kMidiTracks; ++m) ids.push_back(airdaw::kMidiBase + m);
  for (int id : ids) {
    bool any = false; for (int sl = 0; sl < airdaw::kMaxInserts; ++sl) any |= e.insertAt(id, sl) != nullptr;
    if (any) chains_.push_back({id, airdaw::chainToJson(e, id)});
  }
  bool anyTS = false, anyBS = false;
  for (bool b : trackSolo_) anyTS |= b;
  for (bool b : midiSolo_) anyTS |= b;
  for (bool b : busSolo_) anyBS |= b;
  auto audible = [&](int t) {
    if (!(e.track(t).take.load() || e.comp(t)) || trackMute_[(size_t)t] || (anyTS && !trackSolo_[(size_t)t])) return false;
    const int r = e.track(t).route.load(); if (r <= 0) return true;
    return !busMute_[(size_t)(r - 1)] && (!anyBS || busSolo_[(size_t)(r - 1)]);
  };
  auto midiOn = [&](int m) {  // a MIDI track that plays notes and is heard
    const auto& sg = e.drumSong(m);
    bool notes = !sg.timeline.empty(); for (auto& pl : sg.placements) notes |= pl.pattern >= 0 && pl.pattern < (int)sg.patterns.size() && !sg.patterns[(size_t)pl.pattern].notes.empty();
    if (sg.mode == airdaw::DrumSong::Timeline) notes = !sg.timeline.empty();
    if (!notes || midiMute_[(size_t)m] || (anyTS && !midiSolo_[(size_t)m])) return false;
    const int r = e.midiChannel(m).route.load(); if (r <= 0) return true;
    return !busMute_[(size_t)(r - 1)] && (!anyBS || busSolo_[(size_t)(r - 1)]);
  };
  const auto ext = extension(s_.format);
  int n = 0;
  auto stemFile = [&](const juce::String& name) {
    return stemDir_.getChildFile(juce::String::formatted("%02d ", ++n) + juce::File::createLegalFileName(name) + ext).getNonexistentSibling(false);
  };
  if (s_.mix()) items_.push_back({0, -1, mixFile_, "the mix"});
  if (s_.what == TrackStems || s_.what == MixTrackStems)
    for (int t = 0; t < airdaw::kMaxTracks; ++t) if (audible(t)) items_.push_back({1, t, stemFile(e.track(t).name), juce::String(e.track(t).name)});
  if (s_.what == TrackStems || s_.what == MixTrackStems)
    for (int m = 0; m < airdaw::kMidiTracks; ++m) if (midiOn(m)) items_.push_back({3, m, stemFile(e.midiChannel(m).name), juce::String(e.midiChannel(m).name)});
  if (s_.what == BusStems || s_.what == MixBusStems) {
    for (int b = 0; b < airdaw::kNumBuses; ++b) {
      bool any = false;
      for (int m = 0; m < airdaw::kMidiTracks; ++m) any |= midiOn(m) && e.midiChannel(m).route.load() == b + 1;
      for (int t = 0; t < airdaw::kMaxTracks; ++t) any |= audible(t) && e.track(t).route.load() == b + 1;
      if (any) items_.push_back({2, b, stemFile(e.bus(b).name), juce::String(e.bus(b).name)});
    }
    for (int t = 0; t < airdaw::kMaxTracks; ++t)
      if (audible(t) && e.track(t).route.load() == 0) items_.push_back({1, t, stemFile(e.track(t).name), juce::String(e.track(t).name)});
    for (int m = 0; m < airdaw::kMidiTracks; ++m)
      if (midiOn(m) && e.midiChannel(m).route.load() == 0) items_.push_back({3, m, stemFile(e.midiChannel(m).name), juce::String(e.midiChannel(m).name)});
  }
}

Job::~Job() {
  signalThreadShouldExit();
  stopThread(60000);
  window_.reset();
  e_.reset();  // hosted plugins go on the message thread
}

void Job::start() {
  auto* c = new ProgressContent(progress_, [this] { const juce::ScopedLock l(lock_); return status_; }, [this] { signalThreadShouldExit(); });
  window_ = std::make_unique<ProgressWindow>(c, [this] { signalThreadShouldExit(); });
  startThread(juce::Thread::Priority::normal);
}

void Job::setProgress(double p, const juce::String& what) {
  progress_ = juce::jlimit(0.0, 1.0, p);
  const juce::ScopedLock l(lock_); status_ = what;
}

// Runs fn on the message thread and waits for it (plugins are made there). Cancel stops the wait; fn still runs
// before the job's end message (messages run in order), so it never outlives the engine.
bool Job::onMessageThread(std::function<void()> fn) {
  auto ev = std::make_shared<juce::WaitableEvent>();
  juce::MessageManager::callAsync([fn, ev] { fn(); ev->signal(); });
  while (!ev->wait(50)) if (threadShouldExit()) return false;
  return true;
}

void Job::prepare(const Item& it, bool fresh) {
  auto& e = *e_;
  if (!fresh) {  // the plugins start over: no reverb tail or saturation state carries over from the last render
    e.collectGarbage();
    for (auto& [id, js] : chains_) airdaw::chainFromJson(e, id, js);
  }
  bool anyTS = false; for (bool b : trackSolo_) anyTS |= b; for (bool b : midiSolo_) anyTS |= b;
  for (int t = 0; t < airdaw::kMaxTracks; ++t) {
    auto& c = e.track(t);
    if (it.kind == 0) { c.solo = (bool)trackSolo_[(size_t)t]; c.mute = (bool)trackMute_[(size_t)t]; }
    else if (it.kind == 1) { c.solo = t == it.index; c.mute = (bool)trackMute_[(size_t)t]; }
    else if (it.kind == 3) { c.solo = false; c.mute = (bool)trackMute_[(size_t)t]; }
    else { c.solo = false; c.mute = trackMute_[(size_t)t] || c.route.load() != it.index + 1 || (anyTS && !trackSolo_[(size_t)t]); }
  }
  for (int m = 0; m < airdaw::kMidiTracks; ++m) {  // MIDI tracks: kind 3 (index m) is its own stem
    auto& d = e.midiChannel(m);
    const bool so = midiSolo_[(size_t)m], mu = midiMute_[(size_t)m];
    if (it.kind == 0) { d.solo = so; d.mute = mu; }
    else if (it.kind == 1) { d.solo = false; d.mute = mu; }
    else if (it.kind == 3) { d.solo = it.index == m; d.mute = mu; }
    else { d.solo = false; d.mute = mu || d.route.load() != it.index + 1 || (anyTS && !so); }
  }
  for (int b = 0; b < airdaw::kNumBuses; ++b) {
    auto& c = e.bus(b);
    c.mute = (bool)busMute_[(size_t)b];
    c.solo = it.kind == 2 ? b == it.index : (bool)busSolo_[(size_t)b];
  }
  if (it.kind != 0 && !s_.stemsMaster)
    for (int sl = 0; sl < airdaw::kMaxInserts; ++sl) if (auto* fx = e.insertAt(200, sl)) fx->setBypass(true);
}

void Job::run() {
  const int n = (int)items_.size();
  int stems = 0, clipped = 0;
  Stats mixStats;
  juce::String err;
  std::vector<juce::File> made;
  bool cancelled = false;
  if (n == 0) err = "nothing to export: no track with a take plays (muted, or another is soloed)";
  for (int i = 0; i < n && err.isEmpty(); ++i) {
    const auto& it = items_[(size_t)i];
    if (threadShouldExit() || !onMessageThread([this, it, i] { prepare(it, i == 0); })) { cancelled = true; break; }
    const auto label = juce::String(i + 1) + " of " + juce::String(n) + ": " + it.label;
    setProgress((double)i / n, "Rendering " + label);
    auto tmp = juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile("airdaw_export", ".wav", false);
    airdaw::RenderOptions o;
    o.start = s_.start; o.end = s_.end; o.tailSeconds = s_.tail; o.bits = 32; o.sampleRate = e_->sampleRate();
    const auto r = airdaw::renderMix(*e_, tmp.getFullPathName().toStdString(), o,
                                     [&](double f) { progress_ = (i + 0.6 * f) / n; return !threadShouldExit(); });
    if (!r.ok) { tmp.deleteFile(); if (r.error == "cancelled") cancelled = true; else err = juce::String(r.error); break; }
    setProgress((i + 0.6) / n, "Finishing " + label);
    Stats st;
    juce::String e2;
    const bool ok = finishFile(tmp, it, it.kind == 0 && s_.norm != NormOff, st, e2);
    tmp.deleteFile();
    if (!ok) { it.out.deleteFile(); if (threadShouldExit()) cancelled = true; else err = it.label + ": " + e2; break; }
    made.push_back(it.out);
    if (it.kind == 0) mixStats = st; else ++stems;
    clipped += st.clipped;
  }
  if (cancelled || err.isNotEmpty()) {
    for (auto& f : made) f.deleteFile();
    if (s_.stems() && stemDir_.isDirectory() && stemDir_.getNumberOfChildFiles(juce::File::findFilesAndDirectories) == 0) stemDir_.deleteFile();
    result_ = cancelled ? juce::String("Export cancelled") : "EXPORT FAILED: " + err;
    warn_ = !cancelled; failed_ = true;
  } else {
    const int rate = outputRate(s_, e_->sampleRate());
    juce::String fmt = formatName(s_.format) + ", " + juce::String(rate / 1000.0, rate % 1000 ? 1 : 0) + " kHz";
    if (s_.lossy() && s_.format != Ogg) fmt << ", " << s_.kbps << " kbps"; else if (s_.format == Ogg) fmt << ", ~" << s_.kbps << " kbps";
    else fmt << (s_.fileBits() == 32 ? ", 32-bit float" : ", " + juce::String(s_.fileBits()) + "-bit") << (s_.fileBits() == 16 ? " dithered" : "");
    result_ = "Exported " + (s_.mix() ? (stems ? "the mix and " + juce::String(stems) + " stems" : mixFile_.getFileName()) : juce::String(stems) + " stems");
    result_ << " (" << fmt;
    if (s_.mix()) {
      result_ << "; " << (mixStats.lufs > -199.f ? juce::String(mixStats.lufs + mixStats.gainDb, 1) + " LUFS, " : juce::String())
              << "peak " << juce::String(mixStats.peak + mixStats.gainDb, 1) << " dBTP";
      if (s_.norm != NormOff) result_ << ", gain " << (mixStats.gainDb >= 0 ? "+" : "") << juce::String(mixStats.gainDb, 1) << " dB";
    }
    result_ << ")";
    if (mixStats.capped) { result_ << ". Loudness target not reached: held at -1 dBTP"; warn_ = true; }
    if (clipped) { result_ << ". CLIPPING in " << clipped << " file(s): lower the master or normalise"; warn_ = true; }
  }
  const auto reveal = s_.stems() ? stemDir_ : mixFile_;
  juce::MessageManager::callAsync([this, reveal] {
    window_.reset();
    if (done_) done_(result_, warn_, failed_ ? juce::File() : reveal);
  });
}

bool Job::finishFile(const juce::File& tmp, const Item& it, bool computeGain, Stats& st, juce::String& err) {
  juce::WavAudioFormat wav;
  std::unique_ptr<juce::AudioFormatReader> rd(wav.createReaderFor(new juce::FileInputStream(tmp), true));
  if (!rd) { err = "cannot read the render"; return false; }
  const double inRate = rd->sampleRate;
  const int outRate = outputRate(s_, inRate);
  const int B = 16384;
  juce::AudioBuffer<float> buf(2, B);
  std::vector<float> inter((size_t)B * 2), out;
  airdaw::LoudnessMeter lm((double)outRate);
  const double base = (double)(&it - items_.data());
  const int n = (int)items_.size();
  auto prog = [&](double f) { progress_ = (base + 0.6 + 0.4 * f) / n; };

  // pass 1: the new rate (into a second temp file) and the measurement
  juce::File tmp2;
  std::unique_ptr<juce::AudioFormatReader> src;
  if (outRate != (int)std::lround(inRate)) {
    tmp2 = juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile("airdaw_export_sr", ".wav", false);
    std::unique_ptr<juce::OutputStream> os(tmp2.createOutputStream().release());
    auto w = wav.createWriterFor(os, juce::AudioFormatWriterOptions().withSampleRate(outRate).withNumChannels(2).withBitsPerSample(32)
                                         .withSampleFormat(juce::AudioFormatWriterOptions::SampleFormat::floatingPoint));
    if (!w) { err = "cannot write a temp file"; return false; }
    airdaw::Resampler rs(inRate, outRate, 2);
    auto emit = [&](std::vector<float>& o) {
      const int fr = (int)(o.size() / 2);
      if (fr == 0) return true;
      lm.process(o.data(), (size_t)fr, true);
      juce::AudioBuffer<float> ob(2, fr);
      for (int i = 0; i < fr; ++i) { ob.setSample(0, i, o[(size_t)(2 * i)]); ob.setSample(1, i, o[(size_t)(2 * i + 1)]); }
      return w->writeFromAudioSampleBuffer(ob, 0, fr);
    };
    for (juce::int64 pos = 0; pos < rd->lengthInSamples; pos += B) {
      if (threadShouldExit()) { w.reset(); tmp2.deleteFile(); return false; }
      const int fr = (int)juce::jmin<juce::int64>(B, rd->lengthInSamples - pos);
      rd->read(&buf, 0, fr, pos, true, true);
      for (int i = 0; i < fr; ++i) { inter[(size_t)(2 * i)] = buf.getSample(0, i); inter[(size_t)(2 * i + 1)] = buf.getSample(1, i); }
      out.clear(); rs.process(inter.data(), (size_t)fr, out);
      if (!emit(out)) { err = "disk full or write error"; w.reset(); tmp2.deleteFile(); return false; }
      prog(0.5 * (double)pos / (double)rd->lengthInSamples);
    }
    out.clear(); rs.finish(out); emit(out);
    w.reset();
    src.reset(wav.createReaderFor(new juce::FileInputStream(tmp2), true));
    if (!src) { tmp2.deleteFile(); err = "cannot read a temp file"; return false; }
  } else {
    for (juce::int64 pos = 0; pos < rd->lengthInSamples; pos += B) {
      if (threadShouldExit()) return false;
      const int fr = (int)juce::jmin<juce::int64>(B, rd->lengthInSamples - pos);
      rd->read(&buf, 0, fr, pos, true, true);
      for (int i = 0; i < fr; ++i) { inter[(size_t)(2 * i)] = buf.getSample(0, i); inter[(size_t)(2 * i + 1)] = buf.getSample(1, i); }
      lm.process(inter.data(), (size_t)fr, true);
      prog(0.5 * (double)pos / (double)rd->lengthInSamples);
    }
    src = std::move(rd);
  }
  const auto m = lm.read();
  st.lufs = m.integrated; st.peak = m.truePeak;

  // the gain: normalising (the mix), the mix's gain (stems with a normalised mix), else none
  double g = 0.0;
  if (computeGain && m.truePeak > -199.f) {
    switch (s_.norm) {
      case PeakM1: g = -1.0 - m.truePeak; break;
      case PeakM01: g = -0.1 - m.truePeak; break;
      default: {
        const double target = s_.norm == Lufs14 ? -14.0 : s_.norm == Lufs16 ? -16.0 : -23.0;
        if (m.integrated > -199.f) g = target - m.integrated;
        if (m.truePeak + g > -1.0) { g = -1.0 - m.truePeak; st.capped = true; }
      }
    }
    mixGainDb_ = g; haveMixGain_ = true;
  } else if (it.kind != 0 && haveMixGain_) g = mixGainDb_;
  st.gainDb = (float)g;
  const float gain = juce::Decibels::decibelsToGain((float)g, -1000.f);

  // pass 2: gain, dither, the file
  const int bits = s_.fileBits();
  const bool mf = s_.format == Mp3 || s_.format == Aac;
  MfEncoder enc;
  std::unique_ptr<juce::AudioFormatWriter> w;
  std::unique_ptr<juce::AudioFormat> fmt;
  it.out.getParentDirectory().createDirectory();
  if (mf) {
    if (!enc.open(it.out, s_.format == Aac, outRate, s_.kbps, err)) { if (tmp2 != juce::File()) tmp2.deleteFile(); return false; }
  } else {
    int q = 0;
    if (s_.format == Wav) fmt = std::make_unique<juce::WavAudioFormat>();
    else if (s_.format == Flac) { fmt = std::make_unique<juce::FlacAudioFormat>(); q = 5; }
    else {
      fmt = std::make_unique<juce::OggVorbisAudioFormat>();
      const int kb[] = {64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 500};
      for (int i = 0; i < 11; ++i) if (kb[i] <= s_.kbps) q = i;
    }
    it.out.deleteFile();
    std::unique_ptr<juce::OutputStream> os(it.out.createOutputStream().release());
    if (!os) { err = "cannot create " + it.out.getFullPathName(); if (tmp2 != juce::File()) tmp2.deleteFile(); return false; }
    w = fmt->createWriterFor(os, juce::AudioFormatWriterOptions().withSampleRate(outRate).withNumChannels(2)
                                     .withBitsPerSample(s_.format == Ogg ? 16 : bits).withQualityOptionIndex(q)
                                     .withSampleFormat(bits == 32 && s_.format == Wav ? juce::AudioFormatWriterOptions::SampleFormat::floatingPoint
                                                                                       : juce::AudioFormatWriterOptions::SampleFormat::integral));
    if (!w) { err = "the " + formatName(s_.format) + " writer refused these settings"; if (tmp2 != juce::File()) tmp2.deleteFile(); return false; }
  }
  Dither dither;
  std::vector<int16_t> pcm((size_t)B * 2);
  bool ok = true;
  for (juce::int64 pos = 0; pos < src->lengthInSamples && ok; pos += B) {
    if (threadShouldExit()) { ok = false; break; }
    const int fr = (int)juce::jmin<juce::int64>(B, src->lengthInSamples - pos);
    src->read(&buf, 0, fr, pos, true, true);
    for (int c = 0; c < 2; ++c) {
      auto* d = buf.getWritePointer(c);
      for (int i = 0; i < fr; ++i) {
        float x = d[i] * gain;
        if (std::fabs(x) > 1.f && bits != 32) st.clipped = true;
        if (bits == 16) {
          const int q = dither.q(x);
          if (mf) pcm[(size_t)(2 * i + c)] = (int16_t)q; else d[i] = (float)q / 32767.f;
        } else d[i] = x;
      }
    }
    ok = mf ? enc.write(pcm.data(), fr) : w->writeFromAudioSampleBuffer(buf, 0, fr);
    if (!ok && !threadShouldExit()) err = "disk full or write error";
    prog(0.5 + 0.5 * (double)pos / (double)src->lengthInSamples);
  }
  src.reset();
  if (tmp2 != juce::File()) tmp2.deleteFile();
  if (mf) { juce::String e2; if (!enc.close(e2) && ok) { err = e2; ok = false; } }
  else w.reset();
  return ok;
}

}  // namespace exporter

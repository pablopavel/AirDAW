#include "Import.h"
#include <regex>
#include "airdaw/resample.h"
#include "airdaw/wav_io.h"

namespace importer {

static juce::AudioFormatManager& formats() {
  static juce::AudioFormatManager fm;
  static bool init = false;
  if (!init) { fm.registerBasicFormats(); init = true; }
  return fm;
}

bool isAudioFile(const juce::File& f) {
  return f.hasFileExtension("wav;wave;bwf;aif;aiff;flac;ogg;mp3");
}
juce::String wildcard() { return "*.wav;*.wave;*.bwf;*.aif;*.aiff;*.flac;*.ogg;*.mp3"; }

double bpmFromName(const juce::String& name) {
  static const std::regex re(R"((\d{2,3}(?:[.,]\d+)?)\s*[-_ ]?\s*bpm|bpm\s*[-_ ]?\s*(\d{2,3}(?:[.,]\d+)?))", std::regex::icase);
  const std::string s = name.toStdString();
  std::smatch m;
  if (!std::regex_search(s, m, re)) return 0.0;
  std::string v = m[1].matched ? m[1].str() : m[2].str();
  for (auto& c : v) if (c == ',') c = '.';
  const double b = std::atof(v.c_str());
  return b >= 30.0 && b <= 400.0 ? b : 0.0;
}

FileInfo probe(const juce::File& f) {
  FileInfo i; i.file = f;
  std::unique_ptr<juce::AudioFormatReader> r(formats().createReaderFor(f));
  if (!r) { i.error = "not an audio file AirDAW can read"; return i; }
  i.ok = true; i.channels = (int)r->numChannels; i.rate = r->sampleRate; i.frames = r->lengthInSamples;
  const auto& md = r->metadataValues;
  const double acid = md.getValue(juce::WavAudioFormat::acidTempo, "0").getDoubleValue();
  const bool oneShot = md.getValue(juce::WavAudioFormat::acidOneShot, "0").getIntValue() != 0;
  if (acid >= 30.0 && acid <= 400.0 && !oneShot) {
    i.bpm = acid; i.bpmFrom = "ACID chunk";
    const int num = md.getValue(juce::WavAudioFormat::acidNumerator, "0").getIntValue();
    if (num >= 1 && num <= 16) i.beatsPerBar = num;
  } else if (const double b = bpmFromName(f.getFileNameWithoutExtension()); b > 0.0) {
    i.bpm = b; i.bpmFrom = "file name";
  }
  if (md.containsKey(juce::WavAudioFormat::bwavTimeReference))
    i.timeRef = md.getValue(juce::WavAudioFormat::bwavTimeReference, "-1").getLargeIntValue();
  if (i.channels < 1 || i.frames <= 0 || i.rate <= 0) { i.ok = false; i.error = "the file is empty"; }
  return i;
}

Job::Job(std::vector<Item> items, double projectRate, std::function<void(std::vector<Done>, juce::String)> done)
    : juce::ThreadWithProgressWindow("Importing audio", true, true), items_(std::move(items)), rate_(projectRate), done_(std::move(done)) {}

void Job::run() {
  juce::int64 total = 0, doneFrames = 0;
  for (auto& it : items_) total += it.info.frames;
  constexpr int kBlock = 32768;
  for (auto& it : items_) {
    if (threadShouldExit()) return;
    setStatusMessage("Importing " + it.info.file.getFileName());
    std::unique_ptr<juce::AudioFormatReader> r(formats().createReaderFor(it.info.file));
    if (!r) { error_ = "cannot read " + it.info.file.getFileName(); return; }
    const int chIn = (int)r->numChannels, chOut = juce::jmin(2, chIn);
    const bool convert = std::abs(r->sampleRate - rate_) > 0.5;
    airdaw::WavWriter w;
    if (!w.open(it.out.getFullPathName().toStdString(), chOut, (int)std::lround(rate_), 32)) { error_ = "cannot write " + it.out.getFullPathName(); return; }
    made_.push_back({it.info.file, it.out, chOut});
    std::unique_ptr<airdaw::Resampler> rs;
    if (convert) rs = std::make_unique<airdaw::Resampler>(r->sampleRate, rate_, chOut);
    juce::AudioBuffer<float> buf(chIn, kBlock);
    std::vector<float> inter((size_t)kBlock * (size_t)chOut), out;
    for (juce::int64 pos = 0; pos < r->lengthInSamples; pos += kBlock) {
      if (threadShouldExit()) return;
      const int n = (int)juce::jmin<juce::int64>(kBlock, r->lengthInSamples - pos);
      r->read(&buf, 0, n, pos, true, true);
      for (int i = 0; i < n; ++i)
        for (int c = 0; c < chOut; ++c) inter[(size_t)(i * chOut + c)] = buf.getSample(c, i);
      if (rs) { out.clear(); rs->process(inter.data(), (size_t)n, out); w.write(out.data(), out.size() / (size_t)chOut); }
      else w.write(inter.data(), (size_t)n);
      doneFrames += n;
      setProgress(total > 0 ? (double)doneFrames / (double)total : 0.0);
    }
    if (rs) { out.clear(); rs->finish(out); w.write(out.data(), out.size() / (size_t)chOut); }
    w.close();
  }
}

void Job::threadComplete(bool cancelled) {
  if (cancelled || error_.isNotEmpty()) {
    for (auto& d : made_) d.out.deleteFile();
    made_.clear();
  }
  auto done = std::move(done_);
  auto made = std::move(made_);
  auto err = cancelled ? juce::String() : error_;
  delete this;  // launched with launchThread(): it owns itself
  if (done) done(std::move(made), err);
}

}  // namespace importer

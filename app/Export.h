// Export: the mix and / or stems, any range, to WAV, FLAC, MP3, AAC (.m4a) or Ogg Vorbis, at any sample rate,
// optionally normalised (peak or loudness), with TPDF dither for 16-bit.
//
// Each file is rendered by airdaw::renderMix on a copy of the session (never the live engine) to a 32-bit float
// temp file at the project's rate, then finished here: sample-rate conversion (airdaw::Resampler), loudness and
// true-peak measurement (airdaw::LoudnessMeter), gain, dither, encoding.
// Stems use the same copy: before each one its plugins are made again (so no tail carries over from the last
// render) and solo / mute pick what plays. A track stem is the track as heard (through its bus); a bus stem is
// the bus with the tracks routed to it. "Master inserts on stems" off: the master's plugins are bypassed for stems.
#pragma once
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>
#include <memory>
#include "airdaw/engine.h"

namespace exporter {

enum Format { Wav = 0, Flac, Mp3, Aac, Ogg, kNumFormats };
enum What { Mix = 0, TrackStems, BusStems, MixTrackStems, MixBusStems };
enum Norm { NormOff = 0, PeakM1, PeakM01, Lufs14, Lufs16, Lufs23 };

struct Settings {
  int what = Mix, format = Wav, bits = 24, kbps = 320, rate = 0 /* 0: the project's */, norm = NormOff;
  double tail = 2.0;
  bool stemsMaster = false;
  juce::int64 start = 0, end = 0;  // the range, in project samples (the tail follows `end`)
  void load(juce::PropertiesFile&);
  void save(juce::PropertiesFile&) const;
  bool mix() const { return what == Mix || what == MixTrackStems || what == MixBusStems; }
  bool stems() const { return what != Mix; }
  bool lossy() const { return format == Mp3 || format == Aac || format == Ogg; }
  int fileBits() const;  // what the file holds: 16 / 24 / 32 (float); lossy formats are made from 16-bit (MP3 / AAC)
};

juce::String extension(int format);
juce::String formatName(int format);
bool formatAvailable(int format);  // MP3 / AAC need Windows' Media Foundation encoders
int outputRate(const Settings&, double projectRate);  // MP3 / AAC: 44.1 or 48 kHz only
juce::String normName(int norm);

// Runs one export (a background thread and a small progress window with Cancel). `copy` is a fresh engine with the
// session loaded. `mixFile`: the mix's file; `stemDir`: the folder for stems (and the mix too when both).
class Job : private juce::Thread {
 public:
  Job(std::unique_ptr<airdaw::Engine> copy, const Settings& s, juce::File mixFile, juce::File stemDir,
      std::function<void(const juce::String& msg, bool warn, juce::File reveal)> done);
  ~Job() override;
  void start();
  bool running() const { return isThreadRunning(); }

 private:
  struct Item { int kind; int index; juce::File out; juce::String label; };  // kind: 0 mix, 1 track, 2 bus, 3 drum machine
  struct Stats { float lufs = -200.f, peak = -200.f, gainDb = 0.f; bool capped = false, clipped = false; };
  void run() override;
  bool onMessageThread(std::function<void()> fn);
  void prepare(const Item& it, bool fresh);  // message thread: plugins made again, solo / mute for this item
  bool finishFile(const juce::File& tmp, const Item& it, bool computeGain, Stats& st, juce::String& err);
  void setProgress(double p, const juce::String& what);
  std::shared_ptr<airdaw::Engine> e_;
  Settings s_;
  juce::File stemDir_, mixFile_;
  std::vector<Item> items_;
  std::vector<std::pair<int, std::string>> chains_;  // channel -> its insert chain (chain preset JSON)
  std::vector<bool> trackSolo_, trackMute_, busSolo_, busMute_;
  bool drumSolo_ = false, drumMute_ = false;
  std::function<void(const juce::String&, bool, juce::File)> done_;
  double mixGainDb_ = 0.0; bool haveMixGain_ = false;
  int step_ = 0;
  // progress window
  double progress_ = 0.0;
  juce::String status_;
  juce::CriticalSection lock_;
  std::unique_ptr<juce::DocumentWindow> window_;
  juce::String result_; bool warn_ = false, failed_ = false;
};

}  // namespace exporter

// Importing audio files (whole tracks or stems) as takes. Each file is read with JUCE (WAV, AIFF, FLAC, Ogg, MP3),
// converted to the project's sample rate and written as a 32-bit float WAV into the project's audio folder, so it
// plays like a recorded take. What a file says about itself is read too: its tempo and time signature (ACID chunk,
// or "120 BPM" in its name) and its time stamp (Broadcast WAV), which lines stems up the way they were exported.
#pragma once
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>
#include <vector>

namespace importer {

struct FileInfo {
  juce::File file;
  bool ok = false; juce::String error;
  int channels = 0; double rate = 0.0; juce::int64 frames = 0;
  double bpm = 0.0; juce::String bpmFrom;  // "ACID chunk", "file name"
  int beatsPerBar = 0;                       // ACID time signature numerator (0: none)
  juce::int64 timeRef = -1;                  // Broadcast WAV time reference, in samples at the file's rate (-1: none)
  double seconds() const { return rate > 0 ? (double)frames / rate : 0.0; }
};

bool isAudioFile(const juce::File& f);
juce::String wildcard();  // for the file chooser
FileInfo probe(const juce::File& f);
double bpmFromName(const juce::String& name);  // "Drums 120bpm", "bass_96 BPM" ... (0: none)

struct Item { FileInfo info; juce::File out; };
struct Done { juce::File in, out; int channels = 0; };

// Converts the files on a background thread with a progress window (Cancel deletes what it wrote). `done` runs on the
// message thread with the files written (empty when cancelled) and an error text.
class Job : public juce::ThreadWithProgressWindow {
 public:
  Job(std::vector<Item> items, double projectRate, std::function<void(std::vector<Done>, juce::String error)> done);
  void run() override;
  void threadComplete(bool cancelled) override;
 private:
  std::vector<Item> items_;
  double rate_;
  std::function<void(std::vector<Done>, juce::String)> done_;
  std::vector<Done> made_;
  juce::String error_;
};

}  // namespace importer

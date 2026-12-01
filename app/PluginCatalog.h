// The VST3 plugins installed on this computer: found by a scan of the usual VST3 folders (and any you add), kept in
// %APPDATA%/AirDAW/vst3-plugins.xml so the next launch knows them without scanning. Each plugin file is read by a
// separate AirDAW process (--vst3-describe), so a plugin that crashes or hangs while being read cannot take AirDAW down:
// it is listed as failed. Files already known (same date) are not read again.
#pragma once
#include <juce_audio_processors/juce_audio_processors.h>
#include <atomic>
#include <functional>

class PluginCatalog : private juce::Thread {
 public:
  static PluginCatalog& get();
  ~PluginCatalog() override;
  // Message thread.
  std::vector<juce::PluginDescription> effects() const;      // VST3 effects (for insert slots)
  std::vector<juce::PluginDescription> instruments() const;  // VST3 instruments (for MIDI tracks)
  int count() const { return list_.getNumTypes(); }
  juce::FileSearchPath folders() const;                      // where the scan looks
  void addFolder(const juce::File& f);
  // Scans in the background; `done(found, failed)` on the message thread.
  void scan(std::function<void(int found, juce::StringArray failed)> done);
  bool scanning() const { return isThreadRunning(); }
  juce::String progress() const { const juce::ScopedLock l(lock_); return progress_; }
  juce::Time lastScan() const { return lastScan_; }
  // "vst3:<path>" / "vst3:<path>#<name>" for a description (what sessions store).
  static juce::String sessionId(const juce::PluginDescription& d, bool several);
  bool severalInFile(const juce::PluginDescription& d) const;
  // The helper run: describes the plugins in one .vst3 into an XML file. True when it found any.
  static bool describe(const juce::File& vst3, const juce::File& out);

 private:
  PluginCatalog();
  void run() override;
  void load();
  void save();
  static juce::File dir();
  juce::KnownPluginList list_;
  juce::StringArray extra_;
  std::function<void(int, juce::StringArray)> done_;
  juce::StringArray failed_;
  mutable juce::CriticalSection lock_;
  juce::String progress_;
  juce::Time lastScan_;
};

// The error log: a plain text file users can send to the developer (Project > Error log).
// It holds a line per session start (version, system, memory), the audio device, warnings shown in the status bar,
// out-of-memory events, audio dropouts and, if AirDAW crashes, a crash report (what failed, where, the call stack and
// the last lines logged before it). Windows: %APPDATA%\AirDAW\AirDAW-error-log.txt; macOS: ~/Library/Application Support/
// AirDAW; Linux: ~/.config/AirDAW. Kept under about 512 KB.
#pragma once
#include <juce_core/juce_core.h>

namespace errlog {

// Opens the log, writes the session's first line and installs the crash handlers. A test run (--snapshot) logs to
// a folder in the temp directory instead, so tests never touch the user's log.
void start(bool testRun, const juce::String& version);
// Message thread at exit: "closed normally".
void stop();

void line(const juce::String& text);                          // any thread except the audio thread
void setContext(const juce::String& key, const juce::String& value);  // shown in crash reports (e.g. "Audio")
void markAudioThread();                                       // audio thread, every callback (cheap)

juce::File file();
// True once after a run that crashed (its report is in the log). Message thread.
bool crashedLastTime();

}  // namespace errlog

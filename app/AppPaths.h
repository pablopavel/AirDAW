// Where AirDAW keeps its own files (plugin library builds, the VST3 list): %APPDATA%/AirDAW on Windows,
// ~/Library/Application Support/AirDAW on macOS, ~/.config/AirDAW on Linux.
#pragma once
#include <juce_core/juce_core.h>

inline juce::File airdawDataDir() {
  auto d = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory);
#if JUCE_MAC
  d = d.getChildFile("Application Support");
#endif
  return d.getChildFile("AirDAW");
}

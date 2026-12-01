// MP3 and AAC (.m4a) files. Windows: its own Media Foundation encoders (Windows 8 and later). macOS: afconvert (part
// of macOS) for AAC; lame or ffmpeg (Homebrew) for MP3. Linux: lame or ffmpeg if installed. 16-bit stereo PCM in.
#pragma once
#include <juce_core/juce_core.h>
#include <cstdint>
#include <memory>

class MfEncoder {
 public:
  MfEncoder();
  ~MfEncoder();
  // aac: AAC in an .m4a (MPEG-4) file, else MP3. kbps: MP3 128..320, AAC 96..192.
  bool open(const juce::File& out, bool aac, int sampleRate, int kbps, juce::String& error);
  bool write(const int16_t* interleaved, int frames);
  bool close(juce::String& error);  // finishes the file
  static bool available(bool aac);  // is the encoder there
 private:
  struct Impl;
  std::unique_ptr<Impl> d_;
};

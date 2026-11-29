// MP3 and AAC (.m4a) files through Windows' own Media Foundation encoders (Windows 8 and later); no extra
// software to install. 16-bit stereo PCM in; 44.1 or 48 kHz.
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

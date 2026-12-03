// Minimal WAV reader/writer. Writer produces 32-bit IEEE float WAV (format 3), 1 or 2 channels.
// (Standard RIFF: files are limited to 4 GB, about 3 h of stereo at 96 kHz. RF64 can come later.)
#pragma once
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace airdaw {

// fopen for UTF-8 paths. On Windows plain fopen reads paths in the ANSI code page, so names like
// "Café" would fail; this uses the wide-character API there.
std::FILE* openFile(const std::string& utf8Path, const char* mode);

class WavWriter {
 public:
  ~WavWriter() { close(); }
  // bits: 32 = IEEE float (takes), 24 = PCM (mix exports).
  bool open(const std::string& path, int channels, int sampleRate, int bits = 32);
  bool write(const float* interleaved, size_t frames);
  void close();  // patches header sizes
  bool isOpen() const { return f_ != nullptr; }
  uint64_t framesWritten() const { return frames_; }
 private:
  std::FILE* f_ = nullptr;
  int ch_ = 0, bytes_ = 4;
  uint64_t frames_ = 0;
};

struct WavData {
  int channels = 0, sampleRate = 0;
  std::vector<float> left, right;  // right empty for mono
};
// Reads float32, PCM16 and PCM24. Returns false on unsupported/invalid files. Throws std::bad_alloc when there is
// not enough memory for the samples.
bool readWav(const std::string& path, WavData& out);

class MappedFile;
// A float32 WAV (what AirDAW records) read in place from the file instead of copied into memory: `samples` points at
// the interleaved data inside the mapping. False for other formats (16/24-bit PCM: use readWav).
struct MappedWav {
  std::shared_ptr<MappedFile> file;
  const float* samples = nullptr;
  size_t frames = 0;
  int channels = 0, sampleRate = 0;
  size_t dataOffset = 0;  // where the samples start in the file
};
bool mapWav(const std::string& path, MappedWav& out);

}  // namespace airdaw

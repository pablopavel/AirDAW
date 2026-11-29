// Sample-rate conversion for exports (e.g. a 96 kHz project to a 44.1 kHz file). Windowed sinc (Kaiser), with the
// low-pass moved down when the rate goes down so nothing above the new Nyquist folds back as aliasing.
// Streams: feed interleaved input in blocks, collect interleaved output, then finish() lets the last samples out.
// Output frame k is the input at time k * inRate / outRate: no delay is added, the lengths match the durations.
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

namespace airdaw {

class Resampler {
 public:
  Resampler(double inRate, double outRate, int channels);
  void process(const float* interleaved, size_t frames, std::vector<float>& out);  // appends output
  void finish(std::vector<float>& out);                                           // the rest (call once, at the end)
  int64_t outputFrames(int64_t inFrames) const;  // how many frames a stream of inFrames gives

 private:
  void produce(std::vector<float>& out, bool final);
  float kernel(double d) const;  // the filter at distance d (input samples) from the output time
  double ratio_;   // input samples per output sample
  int ch_;
  int half_;       // taps on each side of the output time, in input samples
  static constexpr int kPhases = 1024;
  std::vector<float> table_;  // kernel at d = i / kPhases, i = 0 .. half_ * kPhases + 1
  std::vector<float> buf_;    // interleaved input, from frame base_
  std::vector<float> w_;      // the current output's weights
  int64_t base_ = 0, inTotal_ = 0, outK_ = 0;
};

}  // namespace airdaw

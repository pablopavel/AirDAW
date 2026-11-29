// System audio input: what Windows plays on the default output device (YouTube in a browser, any other app),
// captured with WASAPI loopback and handed to the audio callback as two extra inputs (kSystemInL / kSystemInR), so a
// track records it like a microphone. The capture runs on its own clock: a background thread converts it to the
// project's sample rate into a ring, and the audio thread reads the ring a hair faster or slower to keep about 30 ms
// buffered (the two clocks drift apart by up to a few hundred parts per million), so it never runs dry or piles up.
// A silent stream is played on the same device meanwhile, because loopback delivers nothing while nothing plays.
#pragma once
#include <juce_core/juce_core.h>
#include <atomic>
#include <memory>
#include <mutex>
#include <vector>

constexpr int kSystemInL = 60, kSystemInR = 61;  // input indices of the system audio pair (past any hardware input)
constexpr int kInputSlots = 62;
constexpr int kMaxHardwareIns = kSystemInL, kMaxHardwareOuts = 64;  // every channel of big interfaces (an 18i20 has 18 / 20)

class SystemCapture : private juce::Thread {
 public:
  SystemCapture();
  ~SystemCapture() override;
  static bool supported();
  void setActive(bool on);                 // message thread: start / stop capturing
  bool active() const { return active_.load(std::memory_order_acquire); }
  void setOutputRate(double sr) { outRate_.store(sr); }  // the project rate (audio stopped)
  // Audio thread: n frames at the output rate into l / r (silence while nothing has arrived yet).
  void read(float* l, float* r, int n);
  // Status for the UI
  juce::String deviceName() const { std::lock_guard<std::mutex> g(lock_); return device_; }
  juce::String error() const { std::lock_guard<std::mutex> g(lock_); return error_; }
  double captureRate() const { return inRate_.load(); }
  double fillMs() const;                   // what is buffered now
  double speed() const { return speed_.load(); }  // the reader's rate correction (1 = none)
  juce::uint64 underruns() const { return underruns_.load(); }
  float takePeak() { return peak_.exchange(0.f); }  // the loudest sample read since the last call

 private:
  void run() override;
  void push(const float* interleaved, size_t frames);  // capture thread: stereo at the output rate
  static constexpr size_t kRing = 1u << 17;            // frames
  std::vector<float> ring_;                             // stereo interleaved
  std::atomic<juce::int64> w_{0};                       // frames written
  double r_ = 0.0;                                      // audio thread: read position (frames, fractional)
  float spd_ = 1.f;                                     // audio thread: smoothed speed
  bool waiting_ = true;                                 // audio thread: filling up before playing
  std::atomic<bool> active_{false}, reset_{true};
  std::atomic<double> outRate_{48000.0}, inRate_{0.0}, speed_{1.0}, fill_{0.0};
  std::atomic<juce::uint64> underruns_{0};
  std::atomic<float> peak_{0.f};
  mutable std::mutex lock_;
  juce::String device_, error_;
};

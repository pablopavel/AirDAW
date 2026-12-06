// Connects JUCE's audio device callback to the AirDAW engine.
#pragma once
#include <juce_audio_devices/juce_audio_devices.h>
#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <vector>
#include <thread>
#include <chrono>
#include <filesystem>
#include "ErrorLog.h"
#include "airdaw/engine.h"
#include "airdaw/session.h"
#include "SystemCapture.h"

void raiseWorkerThreadPriority();  // Platform.cpp

class AudioBridge : public juce::AudioIODeviceCallback {
 public:
  AudioBridge() {
    // Mixer worker threads get raised priority so the OS does not starve them next to the audio thread.
    // (Windows: highest non-realtime priority. Linux/Mac: left at default for now; needs rtkit/entitlements.)
    airdaw::Engine::workerInit = &raiseWorkerThreadPriority;
    owned_ = std::make_unique<airdaw::Engine>(48000.0);
    owned_->setWorkerThreads(-1);
    engine_.store(owned_.get());
    sr_ = 48000.0;
  }
  airdaw::Engine* engine() { return engine_.load(std::memory_order_acquire); }

  // Built-in test signal into track 1 so the output path can be checked with no inputs connected.
  std::atomic<bool> testTone{false};
  // Counts device callbacks so the UI can tell "device open" from "device actually delivering audio".
  std::atomic<juce::uint32> callbacks{0};
  // What Windows plays, as inputs kSystemInL / kSystemInR (started while a track uses it).
  SystemCapture systemAudio;
  // Which pair of the enabled outputs the master plays on (0 = the first two); the others stay silent.
  std::atomic<int> masterPair{0};

  // How sessions recreate hosted plugins (VST3). Applied to the current and every future engine.
  void setInsertFactory(airdaw::InsertFactory f) { factory_ = std::move(f); if (owned_) owned_->setInsertFactory(factory_); }

  void audioDeviceAboutToStart(juce::AudioIODevice* d) override {
    // Called with audio stopped. Rebuild the engine if the device runs at a new sample rate or buffer size: plugins
    // are prepared for both (they are told the buffer size as their largest block, as other hosts do).
    const double sr = d->getCurrentSampleRate();
    const int buf = d->getCurrentBufferSizeSamples();
    const int maxBlock = buf > 0 ? juce::jlimit(16, airdaw::kMaxBlock, buf) : airdaw::kMaxBlock;
    if (!owned_ || owned_->sampleRate() != sr || owned_->maxBlock() != maxBlock) {
      // Carry the session over into a fresh engine (inserts are created for the rate and the block size).
      auto fresh = std::make_unique<airdaw::Engine>(sr, maxBlock);
      fresh->setInsertFactory(factory_);
      fresh->setWorkerThreads(-1);  // cores-1 workers; audio is stopped here
      if (owned_) {
        auto tmp = (std::filesystem::temp_directory_path() / "airdaw_device_change.airdaw").string();
        if (airdaw::saveSession(*owned_, tmp).ok) airdaw::loadSession(*fresh, tmp);
      }
      engine_.store(fresh.get(), std::memory_order_release);
      // Audio is stopped here, but the UI may still show the old engine's hosted plugins (the Hit Record Meter's
      // display in the dock, a plugin window): the old engine is kept until the UI has let go (releaseRetired()).
      std::lock_guard<std::mutex> lk(retiredLock_);
      if (owned_) retired_.push_back(std::move(owned_));
      owned_ = std::move(fresh);
    }
    sr_ = sr;
    phase_ = 0;
    tone_.assign(airdaw::kMaxBlock, 0.f);
    zero_.assign(airdaw::kMaxBlock, 0.f); sysL_.assign(airdaw::kMaxBlock, 0.f); sysR_.assign(airdaw::kMaxBlock, 0.f);
    systemAudio.setOutputRate(sr);
    bufferSize_ = buf;
    startedAtMs = juce::Time::getMillisecondCounterHiRes();
    latency_ = d->getInputLatencyInSamples() + d->getOutputLatencyInSamples();
  }
  void audioDeviceStopped() override {}

  void audioDeviceIOCallbackWithContext(const float* const* in, int nIn, float* const* out, int nOut,
                                        int n, const juce::AudioIODeviceCallbackContext&) override {
    callbacks.fetch_add(1, std::memory_order_relaxed);
    errlog::markAudioThread();  // crash reports say whether the audio thread crashed
    // A callback that takes longer than the audio it covers means the output ran dry: a dropout (a click).
    const auto t0 = juce::Time::getHighResolutionTicks();
    struct Overload {
      AudioBridge& b; juce::int64 t0; int n;
      ~Overload() {
        const double ms = juce::Time::highResolutionTicksToSeconds(juce::Time::getHighResolutionTicks() - t0) * 1000.0;
        const double budget = n * 1000.0 / b.sr_;
        if (ms > budget) b.overloads.fetch_add(1, std::memory_order_relaxed);
        b.busyPermille.store((int)juce::jmin(9999.0, ms / budget * 1000.0), std::memory_order_relaxed);
      }
    } overload{*this, t0, n};
    if (const int stall = testStallMs.load(std::memory_order_relaxed)) std::this_thread::sleep_for(std::chrono::milliseconds(stall));
    auto* e = engine();
    if (!e) { for (int c = 0; c < nOut; ++c) juce::FloatVectorOperations::clear(out[c], n); return; }
    const bool sys = systemAudio.active() && n <= airdaw::kMaxBlock && !sysL_.empty();
    if (sys) {  // the hardware inputs, silence up to the system pair, then the system audio
      systemAudio.read(sysL_.data(), sysR_.data(), n);
      const float* merged[kInputSlots];
      const int m = std::min(nIn, kSystemInL);
      for (int c = 0; c < kInputSlots; ++c) merged[c] = c < m ? in[c] : zero_.data();
      merged[kSystemInL] = sysL_.data(); merged[kSystemInR] = sysR_.data();
      if (toneOn_) { e->track(0).inputL = savedInput_; e->track(0).audition = false; toneOn_ = false; }
      e->process(merged, kInputSlots, routed(out, nOut), nOut, n);
    } else if (testTone.load(std::memory_order_relaxed) && n <= airdaw::kMaxBlock) {
      for (int i = 0; i < n; ++i) { tone_[i] = 0.25f * std::sin(phase_); phase_ += 2.0 * 3.14159265358979 * 440.0 / sr_; }
      if (phase_ > 6.283185307179586) phase_ -= 6.283185307179586;
      const int m = std::min(nIn, 32);
      const float* merged[33];
      for (int c = 0; c < m; ++c) merged[c] = in[c];
      merged[m] = tone_.data();               // virtual input just past the hardware channels
      if (!toneOn_) { savedInput_ = e->track(0).inputL.load(); toneOn_ = true; }
      e->track(0).inputL = m;
      e->track(0).audition = true;            // heard without arming track 1
      e->process(merged, m + 1, routed(out, nOut), nOut, n);
    } else {
      if (toneOn_) { e->track(0).inputL = savedInput_; e->track(0).audition = false; toneOn_ = false; }  // restore the user's input
      e->process(in, nIn, routed(out, nOut), nOut, n);
    }
  }

  // The output buffers with the master's pair first (the engine writes the master to the first two and silences the rest).
  float* const* routed(float* const* out, int nOut) {
    const int p = masterPair.load(std::memory_order_relaxed);
    if (p <= 0 || nOut < 2 * p + 2 || nOut > kMaxHardwareOuts) return out;
    routed_[0] = out[2 * p]; routed_[1] = out[2 * p + 1];
    int k = 2; for (int c = 0; c < nOut; ++c) if (c != 2 * p && c != 2 * p + 1) routed_[k++] = out[c];
    return routed_.data();
  }

  // The engine just replaced (message thread, before releaseRetired()), or null.
  airdaw::Engine* lastRetired() { std::lock_guard<std::mutex> lk(retiredLock_); return retired_.empty() ? nullptr : retired_.back().get(); }
  // Message thread, after the UI has dropped everything that belonged to replaced engines.
  void releaseRetired() {
    std::vector<std::unique_ptr<airdaw::Engine>> old;
    { std::lock_guard<std::mutex> lk(retiredLock_); old.swap(retired_); }
  }

  int bufferSamples() const { return bufferSize_; }
  // Dropouts: audio callbacks that took longer than the audio they cover (counted since the app started), and how
  // busy the last one was (permille of its time; over 1000 = too slow).
  std::atomic<juce::uint32> overloads{0};
  std::atomic<int> busyPermille{0};
  std::atomic<double> startedAtMs{0.0};  // when the device last started (the first moments are not counted)
  std::atomic<int> testStallMs{0};       // test hook "dropouts": each callback waits this long
  int deviceLatencySamples() const { return latency_; }
  double sampleRate() const { return sr_; }

 private:
  airdaw::InsertFactory factory_;
  std::unique_ptr<airdaw::Engine> owned_;
  std::atomic<airdaw::Engine*> engine_{nullptr};
  std::mutex retiredLock_;
  std::vector<std::unique_ptr<airdaw::Engine>> retired_;  // replaced engines, freed by releaseRetired()
  std::vector<float> tone_, zero_, sysL_, sysR_;
  std::array<float*, kMaxHardwareOuts> routed_{};
  bool toneOn_ = false;
  int savedInput_ = -1;
  double sr_ = 48000, phase_ = 0;
  int bufferSize_ = 0, latency_ = 0;
};

#include "SystemCapture.h"
#include <cmath>
#include "airdaw/resample.h"

#if JUCE_WINDOWS
#include <windows.h>
#include <initguid.h>
#include <mmreg.h>
#include <ks.h>
#include <ksmedia.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <propkeydef.h>
#include <functiondiscoverykeys_devpkey.h>
#endif

SystemCapture::SystemCapture() : juce::Thread("System audio capture"), ring_(kRing * 2, 0.f) {}
SystemCapture::~SystemCapture() { setActive(false); }

bool SystemCapture::supported() {
#if JUCE_WINDOWS
  return true;
#else
  return false;
#endif
}

void SystemCapture::setActive(bool on) {
  if (on == active()) return;
  if (on) {
    { std::lock_guard<std::mutex> g(lock_); error_.clear(); }
    reset_ = true;
    startThread(juce::Thread::Priority::high);
    active_.store(true, std::memory_order_release);
  } else {
    active_.store(false, std::memory_order_release);
    stopThread(2000);
  }
}

double SystemCapture::fillMs() const { return fill_.load() / juce::jmax(1.0, outRate_.load()) * 1000.0; }

void SystemCapture::push(const float* x, size_t frames) {
  juce::int64 w = w_.load(std::memory_order_relaxed);
  for (size_t i = 0; i < frames; ++i, ++w) {
    const size_t k = (size_t)(w & (juce::int64)(kRing - 1)) * 2;
    ring_[k] = x[i * 2]; ring_[k + 1] = x[i * 2 + 1];
  }
  w_.store(w, std::memory_order_release);
}

// Audio thread. Reads with cubic interpolation at a speed that holds the buffer near its target.
void SystemCapture::read(float* l, float* r, int n) {
  const double sr = outRate_.load(std::memory_order_relaxed);
  const double target = 0.030 * sr + n;   // ~30 ms plus one block
  const juce::int64 w = w_.load(std::memory_order_acquire);
  if (reset_.exchange(false)) { r_ = (double)w; spd_ = 1.f; waiting_ = true; }  // only what arrives from now on
  double avail = (double)w - r_;
  if (avail > target * 4.0 || avail > (double)kRing * 0.75) { r_ = (double)w - target; avail = target; }  // a stall: catch up
  auto silence = [&] { std::fill_n(l, n, 0.f); std::fill_n(r, n, 0.f); fill_.store(avail, std::memory_order_relaxed); };
  if (waiting_) {  // (re)starting: silence until the target is buffered
    if (avail < target) { silence(); return; }
    waiting_ = false;
  }
  // proportional correction, at most 0.5 % (clock drift is far smaller; this only settles the fill after a jump)
  const float want = (float)(1.0 + juce::jlimit(-0.005, 0.005, (avail - target) / target * 0.01));
  spd_ += (want - spd_) * 0.05f;
  if (avail < (double)n * spd_ + 3.0) {  // ran dry (the capture paused): silence, then refill to the target
    underruns_.fetch_add(1, std::memory_order_relaxed); waiting_ = true; silence(); return;
  }
  auto at = [&](juce::int64 f, int c) { return ring_[(size_t)(f & (juce::int64)(kRing - 1)) * 2 + (size_t)c]; };
  double pos = r_;
  for (int i = 0; i < n; ++i, pos += spd_) {
    const juce::int64 i1 = (juce::int64)std::floor(pos);
    const float t = (float)(pos - (double)i1);
    for (int c = 0; c < 2; ++c) {
      const float y0 = at(i1 - 1, c), y1 = at(i1, c), y2 = at(i1 + 1, c), y3 = at(i1 + 2, c);
      const float a = -0.5f * y0 + 1.5f * y1 - 1.5f * y2 + 0.5f * y3, b = y0 - 2.5f * y1 + 2.f * y2 - 0.5f * y3, cc = -0.5f * y0 + 0.5f * y2;
      (c == 0 ? l : r)[i] = ((a * t + b) * t + cc) * t + y1;
    }
  }
  r_ = pos;
  float pk = peak_.load(std::memory_order_relaxed);
  for (int i = 0; i < n; ++i) pk = juce::jmax(pk, std::abs(l[i]), std::abs(r[i]));
  peak_.store(pk, std::memory_order_relaxed);
  speed_.store(spd_, std::memory_order_relaxed);
  fill_.store((double)w - r_, std::memory_order_relaxed);
}

#if JUCE_WINDOWS
template <typename T> static void rel(T*& p) { if (p) { p->Release(); p = nullptr; } }

void SystemCapture::run() {
  const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
  auto fail = [this](const juce::String& what, HRESULT hr) {
    std::lock_guard<std::mutex> g(lock_);
    error_ = what + " (0x" + juce::String::toHexString((int)hr) + ")";
  };
  while (!threadShouldExit()) {
    IMMDeviceEnumerator* en = nullptr; IMMDevice* dev = nullptr; IAudioClient* cap = nullptr; IAudioClient* ren = nullptr;
    IAudioCaptureClient* cc = nullptr; IAudioRenderClient* rc = nullptr; WAVEFORMATEX* wf = nullptr; LPWSTR devId = nullptr;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**)&en);
    if (SUCCEEDED(hr)) hr = en->GetDefaultAudioEndpoint(eRender, eConsole, &dev);
    if (SUCCEEDED(hr)) {
      dev->GetId(&devId);
      IPropertyStore* ps = nullptr;
      if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &ps))) {
        PROPVARIANT v; PropVariantInit(&v);
        if (SUCCEEDED(ps->GetValue(PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR) { std::lock_guard<std::mutex> g(lock_); device_ = juce::String(v.pwszVal); }
        PropVariantClear(&v); ps->Release();
      }
    }
    if (SUCCEEDED(hr)) hr = dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&cap);
    if (SUCCEEDED(hr)) hr = cap->GetMixFormat(&wf);
    if (SUCCEEDED(hr)) hr = cap->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, 2000000, 0, wf, nullptr);
    if (SUCCEEDED(hr)) hr = cap->GetService(__uuidof(IAudioCaptureClient), (void**)&cc);
    // a silent stream on the same device keeps the loopback running while nothing else plays
    UINT32 renFrames = 0;
    if (SUCCEEDED(hr) && SUCCEEDED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&ren))
        && SUCCEEDED(ren->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 2000000, 0, wf, nullptr))
        && SUCCEEDED(ren->GetBufferSize(&renFrames)) && SUCCEEDED(ren->GetService(__uuidof(IAudioRenderClient), (void**)&rc))) {
      BYTE* d = nullptr; if (SUCCEEDED(rc->GetBuffer(renFrames, &d))) rc->ReleaseBuffer(renFrames, AUDCLNT_BUFFERFLAGS_SILENT);
      ren->Start();
    } else { rel(rc); rel(ren); }
    if (SUCCEEDED(hr)) hr = cap->Start();
    if (FAILED(hr)) {
      fail("System audio: cannot open the Windows output for capture", hr);
    } else {
      { std::lock_guard<std::mutex> g(lock_); error_.clear(); }
      // the format: float, or 16 / 24 / 32-bit integers
      bool isFloat = wf->wFormatTag == WAVE_FORMAT_IEEE_FLOAT;
      if (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE) isFloat = ((WAVEFORMATEXTENSIBLE*)wf)->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
      const int ch = wf->nChannels, bits = wf->wBitsPerSample, bytes = bits / 8;
      const double inRate = (double)wf->nSamplesPerSec;
      inRate_ = inRate;
      double outRate = outRate_.load();
      std::unique_ptr<airdaw::Resampler> rs;
      auto makeRs = [&] { rs.reset(); if (std::abs(inRate - outRate) > 0.5) rs = std::make_unique<airdaw::Resampler>(inRate, outRate, 2); };
      makeRs();
      std::vector<float> st, out;
      juce::uint32 lastCheck = juce::Time::getMillisecondCounter();
      bool reopen = false;
      while (!threadShouldExit() && !reopen) {
        Sleep(4);
        if (rc && ren) {  // keep the silent stream topped up
          UINT32 pad = 0;
          if (SUCCEEDED(ren->GetCurrentPadding(&pad)) && renFrames > pad) {
            BYTE* d = nullptr; if (SUCCEEDED(rc->GetBuffer(renFrames - pad, &d))) rc->ReleaseBuffer(renFrames - pad, AUDCLNT_BUFFERFLAGS_SILENT);
          }
        }
        if (outRate_.load() != outRate) { outRate = outRate_.load(); makeRs(); reset_ = true; }
        UINT32 pk = 0;
        while (SUCCEEDED(hr = cc->GetNextPacketSize(&pk)) && pk > 0) {
          BYTE* data = nullptr; UINT32 frames = 0; DWORD flags = 0;
          if (FAILED(hr = cc->GetBuffer(&data, &frames, &flags, nullptr, nullptr))) break;
          st.resize((size_t)frames * 2);
          const bool silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;
          for (UINT32 i = 0; i < frames; ++i)
            for (int c = 0; c < 2; ++c) {
              float v = 0.f;
              if (!silent) {
                const int sc = juce::jmin(c, ch - 1);
                const BYTE* p = data + ((size_t)i * (size_t)ch + (size_t)sc) * (size_t)bytes;
                if (isFloat && bits == 32) v = *(const float*)p;
                else if (bits == 16) v = (float)*(const int16_t*)p / 32768.f;
                else if (bits == 24) v = (float)((int32_t)((uint32_t)p[0] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 24) >> 8) / 8388608.f;
                else if (bits == 32) v = (float)((double)*(const int32_t*)p / 2147483648.0);
              }
              st[(size_t)i * 2 + (size_t)c] = v;
            }
          cc->ReleaseBuffer(frames);
          if (rs) { out.clear(); rs->process(st.data(), frames, out); push(out.data(), out.size() / 2); }
          else push(st.data(), frames);
        }
        if (FAILED(hr)) { reopen = true; break; }  // the device went away (e.g. unplugged): open the default one again
        if (juce::Time::getMillisecondCounter() - lastCheck > 1000) {  // the default output changed: follow it
          lastCheck = juce::Time::getMillisecondCounter();
          IMMDevice* now = nullptr; LPWSTR nowId = nullptr;
          if (SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, &now)) && SUCCEEDED(now->GetId(&nowId))) {
            if (devId && wcscmp(devId, nowId) != 0) reopen = true;
            CoTaskMemFree(nowId);
          }
          rel(now);
        }
      }
      cap->Stop(); if (ren) ren->Stop();
      reset_ = true;
    }
    if (wf) CoTaskMemFree(wf);
    if (devId) CoTaskMemFree(devId);
    rel(rc); rel(ren); rel(cc); rel(cap); rel(dev); rel(en);
    if (FAILED(hr) && !threadShouldExit()) wait(1000);  // try again in a moment
  }
  if (com) CoUninitialize();
}
#else
void SystemCapture::run() {}
#endif

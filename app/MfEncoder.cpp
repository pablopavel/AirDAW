#include "MfEncoder.h"

#if JUCE_WINDOWS
#include <windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>

template <typename T> static void releaseIt(T*& p) { if (p) { p->Release(); p = nullptr; } }

struct MfEncoder::Impl {
  IMFSinkWriter* w = nullptr;
  DWORD stream = 0;
  int rate = 0;
  int64_t frames = 0;
  bool com = false, mf = false;
  ~Impl() {
    releaseIt(w);
    if (mf) MFShutdown();
    if (com) CoUninitialize();
  }
};

MfEncoder::MfEncoder() : d_(std::make_unique<Impl>()) {}
MfEncoder::~MfEncoder() = default;

static juce::String hrText(const char* what, HRESULT hr) { return juce::String(what) + " failed (0x" + juce::String::toHexString((int)hr) + ")"; }

bool MfEncoder::open(const juce::File& out, bool aac, int sampleRate, int kbps, juce::String& error) {
  auto& d = *d_;
  const HRESULT c = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  d.com = SUCCEEDED(c);
  HRESULT hr = MFStartup(MF_VERSION);
  if (FAILED(hr)) { error = hrText("Media Foundation start", hr); return false; }
  d.mf = true;
  d.rate = sampleRate;
  out.deleteFile();

  IMFAttributes* attr = nullptr;
  MFCreateAttributes(&attr, 1);
  attr->SetGUID(MF_TRANSCODE_CONTAINERTYPE, aac ? MFTranscodeContainerType_MPEG4 : MFTranscodeContainerType_MP3);
  hr = MFCreateSinkWriterFromURL(out.getFullPathName().toWideCharPointer(), nullptr, attr, &d.w);
  releaseIt(attr);
  if (FAILED(hr)) { error = hrText("Creating the file", hr); return false; }

  IMFMediaType* o = nullptr;
  MFCreateMediaType(&o);
  o->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
  o->SetGUID(MF_MT_SUBTYPE, aac ? MFAudioFormat_AAC : MFAudioFormat_MP3);
  o->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, (UINT32)sampleRate);
  o->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
  o->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, (UINT32)(kbps * 125));
  if (aac) { o->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16); o->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE, 0); }
  else o->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 1);
  hr = d.w->AddStream(o, &d.stream);
  releaseIt(o);
  if (FAILED(hr)) { error = hrText(aac ? "AAC encoder (try 44.1 / 48 kHz, 96-192 kbps)" : "MP3 encoder", hr); return false; }

  IMFMediaType* in = nullptr;
  MFCreateMediaType(&in);
  in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
  in->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
  in->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, (UINT32)sampleRate);
  in->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
  in->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
  in->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 4);
  in->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, (UINT32)(sampleRate * 4));
  in->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE);
  hr = d.w->SetInputMediaType(d.stream, in, nullptr);
  releaseIt(in);
  if (FAILED(hr)) { error = hrText("Encoder input", hr); return false; }
  hr = d.w->BeginWriting();
  if (FAILED(hr)) { error = hrText("Starting the encoder", hr); return false; }
  return true;
}

bool MfEncoder::write(const int16_t* data, int frames) {
  auto& d = *d_;
  if (!d.w || frames <= 0) return d.w != nullptr;
  const DWORD bytes = (DWORD)frames * 4;
  IMFMediaBuffer* buf = nullptr;
  if (FAILED(MFCreateMemoryBuffer(bytes, &buf))) return false;
  BYTE* p = nullptr;
  buf->Lock(&p, nullptr, nullptr);
  memcpy(p, data, bytes);
  buf->Unlock();
  buf->SetCurrentLength(bytes);
  IMFSample* s = nullptr;
  MFCreateSample(&s);
  s->AddBuffer(buf);
  const LONGLONG t0 = d.frames * 10000000LL / d.rate, t1 = (d.frames + frames) * 10000000LL / d.rate;
  s->SetSampleTime(t0);
  s->SetSampleDuration(t1 - t0);
  const HRESULT hr = d.w->WriteSample(d.stream, s);
  releaseIt(s); releaseIt(buf);
  d.frames += frames;
  return SUCCEEDED(hr);
}

bool MfEncoder::close(juce::String& error) {
  auto& d = *d_;
  if (!d.w) return false;
  const HRESULT hr = d.w->Finalize();
  releaseIt(d.w);
  if (FAILED(hr)) { error = hrText("Finishing the file", hr); return false; }
  return true;
}

bool MfEncoder::available(bool aac) {
  MFT_REGISTER_TYPE_INFO info{MFMediaType_Audio, aac ? MFAudioFormat_AAC : MFAudioFormat_MP3};
  IMFActivate** acts = nullptr; UINT32 n = 0;
  const HRESULT hr = MFTEnumEx(MFT_CATEGORY_AUDIO_ENCODER, MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_ASYNCMFT | MFT_ENUM_FLAG_LOCALMFT |
                               MFT_ENUM_FLAG_SORTANDFILTER, nullptr, &info, &acts, &n);
  for (UINT32 i = 0; i < n; ++i) acts[i]->Release();
  CoTaskMemFree(acts);
  return SUCCEEDED(hr) && n > 0;
}

#else  // other systems: not available yet

struct MfEncoder::Impl {};
MfEncoder::MfEncoder() : d_(std::make_unique<Impl>()) {}
MfEncoder::~MfEncoder() = default;
bool MfEncoder::open(const juce::File&, bool, int, int, juce::String& e) { e = "MP3 / AAC export needs Windows"; return false; }
bool MfEncoder::write(const int16_t*, int) { return false; }
bool MfEncoder::close(juce::String&) { return false; }
bool MfEncoder::available(bool) { return false; }

#endif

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

#else  // macOS / Linux: the audio goes to a temporary WAV, then the system's encoder turns it into the file

namespace {
juce::File findTool(const char* name) {
  for (const char* dir : {"/opt/homebrew/bin", "/usr/local/bin", "/usr/bin", "/bin"}) {
    const juce::File f(juce::String(dir) + "/" + name);
    if (f.existsAsFile()) return f;
  }
  return {};
}
juce::File aacTool() {
#if JUCE_MAC
  if (auto f = findTool("afconvert"); f.existsAsFile()) return f;
#endif
  return findTool("ffmpeg");
}
juce::File mp3Tool() { if (auto f = findTool("lame"); f.existsAsFile()) return f; return findTool("ffmpeg"); }
void le32(juce::OutputStream& o, juce::uint32 v) { o.writeInt((int)v); }
}  // namespace

struct MfEncoder::Impl {
  juce::File out, tmp;
  bool aac = false;
  int sampleRate = 44100, kbps = 192;
  std::unique_ptr<juce::FileOutputStream> s;
  juce::int64 frames = 0;
};
MfEncoder::MfEncoder() : d_(std::make_unique<Impl>()) {}
MfEncoder::~MfEncoder() { if (d_->s) { d_->s.reset(); d_->tmp.deleteFile(); } }

bool MfEncoder::open(const juce::File& out, bool aac, int sampleRate, int kbps, juce::String& error) {
  if (!(aac ? aacTool() : mp3Tool()).existsAsFile()) {
#if JUCE_MAC
    error = aac ? "AAC export needs afconvert (part of macOS)" : "MP3 export needs lame or ffmpeg (Homebrew: brew install lame)";
#else
    error = aac ? "AAC export needs ffmpeg (install it with your package manager)" : "MP3 export needs lame or ffmpeg (install one with your package manager)";
#endif
    return false;
  }
  d_->out = out; d_->aac = aac; d_->sampleRate = sampleRate; d_->kbps = kbps; d_->frames = 0;
  d_->tmp = juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile("airdaw-encode", ".wav");
  d_->s = std::make_unique<juce::FileOutputStream>(d_->tmp);
  if (!d_->s->openedOk()) { error = "could not write " + d_->tmp.getFullPathName(); d_->s.reset(); return false; }
  auto& o = *d_->s;  // a 16-bit stereo WAV header; the sizes are filled in at close()
  o.write("RIFF", 4); le32(o, 0); o.write("WAVE", 4);
  o.write("fmt ", 4); le32(o, 16); o.writeShort(1); o.writeShort(2); le32(o, (juce::uint32)sampleRate);
  le32(o, (juce::uint32)sampleRate * 4u); o.writeShort(4); o.writeShort(16);
  o.write("data", 4); le32(o, 0);
  return true;
}

bool MfEncoder::write(const int16_t* interleaved, int frames) {
  if (!d_->s) return false;
  d_->frames += frames;
  return d_->s->write(interleaved, (size_t)frames * 4);  // the platforms here are all little-endian
}

bool MfEncoder::close(juce::String& error) {
  if (!d_->s) { error = "the encoder was not open"; return false; }
  const auto bytes = (juce::uint32)(d_->frames * 4);
  d_->s->setPosition(4); le32(*d_->s, 36u + bytes);
  d_->s->setPosition(40); le32(*d_->s, bytes);
  d_->s->flush(); d_->s.reset();
  const auto tool = d_->aac ? aacTool() : mp3Tool();
  const auto name = tool.getFileName();
  const auto in = d_->tmp.getFullPathName(), out = d_->out.getFullPathName(), k = juce::String(d_->kbps);
  juce::StringArray args{tool.getFullPathName()};
  if (name == "afconvert") args.addArray({"-f", "m4af", "-d", "aac", "-b", juce::String(d_->kbps * 1000), in, out});
  else if (name == "lame") args.addArray({"--quiet", "-b", k, in, out});
  else args.addArray({"-y", "-loglevel", "error", "-i", in, "-c:a", d_->aac ? "aac" : "libmp3lame", "-b:a", k + "k", out});
  d_->out.deleteFile();
  juce::ChildProcess p;
  bool ok = p.start(args, juce::ChildProcess::wantStdErr) && p.waitForProcessToFinish(30 * 60 * 1000) && p.getExitCode() == 0 && d_->out.existsAsFile();
  if (!ok) { const auto msg = p.readAllProcessOutput().trim(); error = name + " could not encode the file" + (msg.isNotEmpty() ? ": " + msg.substring(0, 200) : juce::String()); }
  d_->tmp.deleteFile();
  return ok;
}

bool MfEncoder::available(bool aac) { return (aac ? aacTool() : mp3Tool()).existsAsFile(); }

#endif

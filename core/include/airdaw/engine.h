// AirDAW mixing engine: 24 tracks (mono/stereo), 4 buses, master. All inserts are Airwindows.
// Threading model:
//   * UI thread calls the setters / insert commands. Nothing here blocks the audio thread.
//   * Audio thread calls process(). It never allocates, locks, or does I/O.
//   * Inserts are created on the UI thread, handed over via a lock-free queue, and handed back
//     the same way when removed so they are freed off the audio thread.
#pragma once
#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "airdaw/automation.h"
#include "airdaw/drums.h"
#include "airdaw/fx_host.h"
#include "airdaw/insert.h"
#include "airdaw/spsc.h"
#include "airdaw/transport.h"
#include "airdaw/disk_writer.h"
#include "airdaw/work_pool.h"

namespace airdaw {

constexpr int kMaxTracks = 24;
constexpr int kNumBuses = 4;
constexpr int kMaxInserts = 32;  // per channel (the UI shows one Inserts button, no slot count)
constexpr int kMaxBlock = 8192;  // the largest block an engine can be built for
// Channel ids: 0..23 tracks, 100..103 buses, 200 master, 300..307 MIDI tracks (kMidiBase, drums.h).
inline bool validChannelId(int id) {
  return (id >= 0 && id < kMaxTracks) || (id >= 100 && id < 100 + kNumBuses) || id == 200 || (id >= kMidiBase && id < kMidiBase + kMidiTracks);
}
inline bool isMidiId(int id) { return id >= kMidiBase && id < kMidiBase + kMidiTracks; }

enum class Route : int { Master = 0, Bus1, Bus2, Bus3, Bus4 };  // value-1 = bus index

// One channel of a take: samples in memory, or read in place from the take's file (memory-mapped, interleaved:
// `stride` floats apart). Read-only, like a vector: size(), empty(), [i].
struct SampleView {
  const float* p = nullptr; size_t n = 0, stride = 1;
  float operator[](size_t i) const { return p[i * stride]; }
  size_t size() const { return n; }
  bool empty() const { return n == 0; }
};
class MappedFile;

// A recorded take. Its samples are held in memory while the takes of all engines fit the memory budget
// (Engine::setTakeMemoryBudget); past it, a 32-bit float take is played straight from its file, which the OS loads
// as needed (a read-ahead thread loads the part about to play). The samples are the same either way.
// `keep` is the user's star in the takes bar (UI thread only; saved in sessions).
struct Take {
  SampleView l, r;  // r empty for mono
  int64_t start = 0; std::string path; bool keep = false;
  std::vector<float> ownL, ownR;       // the samples, when in memory
  std::shared_ptr<MappedFile> file;    // the mapped file, when played from disk
  size_t fileOffset = 0;               // where the samples start in it
  int64_t ramBytes = 0;                // counted against the budget
  Take() = default;
  Take(const Take&) = delete;
  Take& operator=(const Take&) = delete;
  ~Take();
  bool mapped() const { return file != nullptr; }
};

// Comping: parts of a track's timeline played from chosen takes (e.g. take 2 in the verse, take 4 in the chorus).
// Sections are sorted and never overlap. Outside them the track plays its active take, or silence.
// A Comp is immutable once published; changing it publishes a new one (the audio thread swaps in one step).
struct CompSection { const Take* take = nullptr; int64_t from = 0, to = 0; };  // timeline [from, to)
struct Comp { std::vector<CompSection> sections; bool silenceOutside = false; };

struct Meter {
  std::atomic<float> peakL{0}, peakR{0}, rmsL{0}, rmsR{0};
};

// Click track. Mixed into the hardware output after the master chain, so it is never recorded,
// never reaches master inserts (e.g. a meter), and is not affected by the master fader.
// Clicks are computed from the transport position, so they stay on the grid through loops and seeks.
struct Metronome {
  std::atomic<bool> enabled{false};   // click while playing / recording
  std::atomic<float> bpm{120.f};      // 20..400
  std::atomic<int> beatsPerBar{4};    // 1..16; beat 1 of each bar is accented
  std::atomic<float> levelDb{-6.f};   // click level at the output
  std::atomic<int> countInBars{0};    // 0..4 bars of click before recording starts (plays even if `enabled` is off)
  std::atomic<int> sound{0};          // click sound, see ClickSound
};
enum ClickSound { kClickBeep = 0, kClickWoodblock, kClickClave, kClickCowbell, kClickStick, kClickHat, kClickSoft, kNumClickSounds };
const char* clickSoundName(int sound);  // "Beep", "Woodblock", ...

// Tempo map: tempo / time-signature changes at the start of a bar. Bar 1 always plays the metronome's own tempo and
// beats per bar (so Tap and the Audio settings set it); each change takes over from its bar on. The click and the
// bar ruler follow it. Published whole (setTempoMap) and kept alive, like takes and comps.
struct TempoChange { int bar = 2; float bpm = 120.f; int beatsPerBar = 4; };  // bar: 1-based, >= 2
constexpr int kMaxTempoChanges = 64;
struct TempoMap { std::vector<TempoChange> changes; };  // sorted by bar, no duplicates, bars >= 2
// The map as sections: where each starts (sample), samples per beat, beats per bar, first bar (0-based). Section 0 is
// bar 1 with the metronome's tempo. `out` holds at least kMaxTempoChanges + 1; returns the number of sections.
struct TempoSection { double start, beat; int bpb, bar; };
int tempoSections(const TempoMap* m, double bpm0, int bpb0, double sampleRate, TempoSection* out);
double barAtSample(const TempoSection* s, int n, double sample);  // 0 = start of bar 1 (fractional)
double sampleAtBar(const TempoSection* s, int n, double bar);
double beatAtSample(const TempoSection* s, int n, double sample);  // beats from the start of the song
double sampleAtBeat(const TempoSection* s, int n, double beat);
double beatAtBar(const TempoSection* s, int n, double bar);         // bar: 0 = start of bar 1

// A reference track for A/B listening: decoded stereo audio at the engine's sample rate.
struct Reference {
  std::vector<float> l, r;
  std::string name;
  float lufs = -200.f;  // integrated loudness, measured once when loaded (for level matching)
};

// Monitor section: changes only what is heard at the hardware outputs. Applied after the master chain and
// both taps, so it never reaches recordings, exports or the meters.
struct Monitor {
  enum Solo { Stereo = 0, Left, Right, Mid, Side };
  std::atomic<bool> mono{false}, dim{false}, polarity{false};  // polarity: flips the right channel
  std::atomic<int> solo{Stereo};                               // L / R / Mid / Side to both speakers
  std::atomic<float> dimDb{-20.f};
  // Reference A/B. The reference has its own transport, independent of the song.
  std::atomic<bool> listenB{false};      // true: hear the reference instead of the mix
  std::atomic<bool> refPlaying{false};
  std::atomic<int64_t> refPos{0};        // audio thread owns; the UI seeks with refSeek
  std::atomic<int64_t> refSeek{-1};
  std::atomic<float> refGainDb{0.f};     // level match (UI computes it), ramped on the audio thread
  // Sync: the reference follows the song transport instead (plays/stops/seeks with it; reference 0 = song 0).
  std::atomic<bool> refSync{false};
  // Master insert slot that listens to what is heard (the Hit Record Meter), -1 none. On B it measures the
  // reference: the rest of the master chain runs on the mix, then this slot runs on the reference.
  std::atomic<int> listenSlot{-1};
};

// One mixer channel (track, bus or master).
struct Channel {
  std::atomic<float> gainDb{0.f};     // fader, -inf..+6
  std::atomic<float> trimDb{0.f};     // clean input gain knob
  std::atomic<float> pan{0.f};        // -1..1 (stereo: balance)
  std::atomic<bool> mute{false}, solo{false};
  // Polarity flip, after input and trim, before the inserts (ramped through zero, so no click).
  // Takes are still recorded as they came in (like the trim, this is a mix setting).
  std::atomic<bool> polarity{false};
  std::atomic<int> route{0};          // Route
  std::atomic<bool> stereo{false};    // tracks only
  std::atomic<bool> armed{false};
  // Live input is heard only on armed tracks with monitoring on (or while auditioning, e.g. the test tone).
  // Recording does not depend on monitoring: an armed track records its input either way.
  std::atomic<bool> monitor{true};
  std::atomic<bool> audition{false};
  std::atomic<int> inputL{-1}, inputR{-1};  // hardware input index, -1 none
  // Mono tracks only: true = inputL and inputR mixed into the one channel (e.g. "In 1+2", each at half level so a
  // source on both inputs keeps its level). Off: a mono track hears inputL alone (inputR is then ignored).
  std::atomic<bool> inputMix{false};
  Meter meter;
  std::array<InsertProcessor*, kMaxInserts> insert{};  // audio-thread-owned pointers
  std::atomic<float> chainMix{1.f};  // insert chain wet / dry: 1 = the chain's output only, 0 = the signal before it
  float smoothMix = 1.f;             // audio thread only
  std::atomic<const Take*> take{nullptr};         // active take for playback
  std::atomic<const Comp*> comp{nullptr};         // optional comp over the active take (see Comp)
  bool recActive = false;                          // audio thread only
  float smoothGain = 1.f, smoothTrim = 1.f;       // audio thread only
  std::string name;                                // UI thread only
};

class Engine {
 public:
  // maxBlock: the most samples inserts and plugins get in one process call (the audio device's buffer size; clamped
  // to 16..kMaxBlock). process() takes any length and cuts it into pieces no longer than this.
  explicit Engine(double sampleRate, int maxBlock = kMaxBlock);
  ~Engine();

  double sampleRate() const { return sr_; }
  int maxBlock() const { return maxBlock_; }
  Channel& track(int i) { return tracks_[i]; }
  Channel& bus(int i) { return buses_[i]; }
  Channel& master() { return master_; }
  // Dry master: the master bus as it arrives, before the master inserts (delayed by their latency so the two line up),
  // with its own fader (starts at -inf), mute and polarity (gainDb / mute / polarity / meter; nothing else is used).
  // masterOut picks what leaves the master: the wet master (the usual one), the dry master, or both summed. Each
  // strip's meter reads its own path; the master tap, the listening slot, the output and the export read what leaves.
  enum MasterOut { OutWet = 0, OutDry = 1, OutBoth = 2 };
  Channel& dryMaster() { return dry_; }
  std::atomic<int> masterOut{OutWet};
  Meter outMeter;  // what leaves the master (after masterOut): the master VU
  Channel& midiChannel(int m) { return midi_[(size_t)m]->ch; }  // MIDI track m's mixer channel (id kMidiBase + m)

  // --- UI thread ---
  // channelId: 0..23 tracks, 100..103 buses, 200 master.
  bool setInsert(int channelId, int slot, const std::string& effect);  // Airwindows by name; empty = remove
  // Installs a ready-made insert (e.g. a hosted VST3). The engine takes ownership.
  bool setInsertProcessor(int channelId, int slot, std::unique_ptr<InsertProcessor> p);
  // Moves the insert at `from` to position `to` of the same chain (the others shift), keeping the same
  // instance, so its settings and internal state survive. The audio thread sees the new order in one step.
  bool moveInsert(int channelId, int from, int to);
  // Used by session loading for ids that are not Airwindows names ("vst3:...").
  void setInsertFactory(InsertFactory f) { factory_ = std::move(f); }
  InsertFactory& insertFactory() { return factory_; }
  InsertProcessor* insertAt(int channelId, int slot);  // UI-side view (owned by the engine)
  void collectGarbage();                           // frees retired inserts

  // --- transport & recording (UI thread) ---
  Transport& transport() { return transport_; }
  Metronome& metronome() { return metro_; }
  // Replaces the tempo map (sorted and cleaned up here; empty = one tempo all the way). UI thread.
  void setTempoMap(std::vector<TempoChange> changes);
  const TempoMap* tempoMap() const { return tempo_.load(); }  // null: no changes
  Monitor& monitor() { return mon_; }
  // Installs a reference track (UI thread). The previous one stays in memory until the engine is destroyed,
  // because the audio thread may still be reading it. nullptr removes the reference.
  void setReference(std::unique_ptr<Reference> r);
  const Reference* reference() const { return ref_.load(); }
  // Records every armed track (post-input, pre-insert, i.e. the dry signal) into `folder`.
  // If the transport is stopped and a count-in is set, the click counts in first: the position is held
  // and nothing is recorded until the count-in ends, then recording starts on the exact sample.
  void startRecording(const std::string& folder);
  void stopRecording() { transport_.recording = false; }
  std::vector<FinishedTake> pollFinishedTakes() { return writer_->pollFinished(); }
  std::vector<std::string> pollRecordingErrors() { return writer_->pollErrors(); }  // takes that could not be written
  void flushRecording() { writer_->flushAndWait(); }
  uint64_t droppedFrames() const { return writer_->droppedFrames(); }
  // Loads a WAV as a take for a track; returns its index or -1 (takeError() says why). Takes live until the engine
  // is destroyed.
  int addTake(int track, const std::string& path, int64_t startSample);
  const std::string& takeError() const { return takeError_; }  // the last addTake failure ("" = file unreadable)
  // How much memory the takes of all engines may use (bytes); takes past it are played from their files.
  // Default: unlimited. The app sets a share of the computer's memory.
  static void setTakeMemoryBudget(int64_t bytes);
  static int64_t takeMemoryInUse();
  void setActiveTake(int track, int index);  // -1 = none
  // Take list of the current session. Indices are relative to the list (what sessions save).
  int numTakes(int track) const { return (int)takes_[track].size() - takeBase_[track]; }
  const Take* takeAt(int track, int i) const { return takes_[track][takeBase_[track] + i].get(); }
  // Starts an empty take list for a track (session load / new session) and deactivates its take.
  // Earlier takes stay in memory until the engine is destroyed (the audio thread may still be reading
  // one), but are no longer listed or saved. UI thread only.
  void clearTakeList(int track);
  // Records that a take's file moved (e.g. into a project folder on Save As). UI thread only:
  // the audio thread never reads `path`.
  void setTakePath(int track, int i, const std::string& path) { takes_[track][takeBase_[track] + i]->path = path; }
  void setTakeKeep(int track, int i, bool keep) { takes_[track][takeBase_[track] + i]->keep = keep; }
  // Removes a take from the track's list (deactivating it if it was playing). Its audio stays in memory until
  // the engine is destroyed, because the audio thread may still be reading it. UI thread only.
  void removeTake(int track, int i);

  // --- comping (UI thread) ---
  // Plays `take` in [from, to) of the track's timeline; overlapping parts of other sections are replaced.
  // take == nullptr removes [from, to) from the comp (the active take, or silence, plays there again).
  void setCompSection(int track, int64_t from, int64_t to, const Take* take);
  void setCompSilenceOutside(int track, bool silence);  // outside the sections: silence, or the active take
  void clearComp(int track);
  const Comp* comp(int track) const { return tracks_[track].comp.load(); }
  bool takeInComp(int track, const Take* t) const;
  std::atomic<float> compCrossfadeMs{5.f};  // 0..50 ms, equal-power, centred on every boundary of a comp
  // What a track plays at timeline position p, without crossfades (overview, song length). UI thread.
  bool trackFrameAt(int track, int64_t p, float& l, float& r) const;
  int64_t trackEnd(int track) const;  // end of everything the track plays (0 = nothing)

  // --- MIDI tracks (UI thread unless noted). m = 0..kMidiTracks-1. Each is a drum machine or an instrument. ---
  int midiKind(int m) const { return midi_[(size_t)m]->kind.load(); }
  void setMidiKind(int m, int kind);          // also silences what plays
  bool midiUsed(int m) const;                 // notes, sounds, an instrument or a changed channel
  void resetMidiTrack(int m);                 // back to a fresh drum machine with nothing on it (and no instrument)
  DrumPad& pad(int m, int i) { return midi_[(size_t)m]->pads[(size_t)i]; }
  // A sound for a pad: "synth:<kit>/<sound>" or a WAV file (converted to this rate). Kept for the engine's lifetime
  // and shared by every pad that uses the same source. nullptr: unknown sound or unreadable file.
  const DrumSample* drumSample(const std::string& source);
  bool setPadSound(int m, int pad, const std::string& source, const std::string& name);  // false: could not load it
  // Instrument tracks: the instrument (nullptr removes it; the engine owns it). Its inserts come after it.
  bool setInstrument(int m, std::unique_ptr<InsertProcessor> inst);
  InsertProcessor* instrument(int m) const { return midi_[(size_t)m]->instOwned.get(); }
  // The arrangement. Published as a flat note list (see DrumSong::flatten); republishDrums() after the tempo map or the
  // time signature changes (patterns are placed by bar).
  void setDrumSong(int m, DrumSong s);
  const DrumSong& drumSong(int m) const { return midi_[(size_t)m]->song; }
  int drumSongVersion(int m) const { return midi_[(size_t)m]->version; }  // changes with every setDrumSong (undo)
  void republishDrums();
  // Plays now: drum machine: pad `note` (vel > 0); instrument: MIDI note on (vel > 0) or off (vel 0). UI thread.
  void hitPad(int m, int note, float vel);
  // The MIDI input (MIDI thread): goes to the target tracks (setMidiTargets); drum machines map notes to pads.
  void midiInput(int note, float vel);
  void setMidiTargets(uint32_t mask) { midiTargets_.store(mask); }  // bit m: MIDI track m hears the MIDI input
  int64_t drumEnd();                    // the sample where the last MIDI track note has rung out (0: none)

  // --- plugin delay compensation ---
  // Hosted plugins can delay their sound (look-ahead, linear phase). Every path to the master is delayed to the
  // slowest one so all of them stay in time; the mix then comes out this many samples late, which recording, the
  // click, the synced reference and exports take into account. Updated every block (audio thread writes).
  int64_t pluginDelay() const { return delayTotal_.load(std::memory_order_relaxed); }
  static constexpr int kMaxDelay = 1 << 15;  // per path (0.34 s at 96 kHz); longer plugin delays are not compensated
  // Beats <-> samples with the current tempo map (UI helpers).
  double beatAtSample(double sample) const;
  double sampleAtBeat(double beat) const;
  double beatAtBar(int bar) const;
  int beatsPerBarAt(int bar) const;
  // Sampling a pad from an input: while on, the chosen inputs are copied into a ring the UI reads (stereo, interleaved).
  void setSamplerInput(int l, int r) { samplerR_.store(r); samplerL_.store(l); }
  size_t readSamplerTap(float* interleaved, size_t maxFrames);

  // --- automation (UI thread) ---
  // Publishes a new set of lanes (it replaces the old set). While the transport plays, the audio thread sets each lane's
  // control (the channel's gainDb / trimDb / pan / chainMix atomics, or the plugin's parameter) to the lane's value,
  // so the UI controls follow it. Lanes on a plugin follow that instance; removing the plugin drops its lanes.
  void setAutomation(Automation a);
  const Automation& automation() const { return *autoUi_; }  // what was last published

  // App-side per-project data (a JSON object as text; UI thread only). Sessions save it under "app" and restore it
  // on load ("" when the session predates it). The engine never reads it.
  std::string appData;

  // Master tap for metering/analysis: a copy of the master output (after the master chain, before the click),
  // interleaved stereo, in a lock-free ring. Off by default; if the reader falls behind, frames are dropped
  // (counted) rather than ever blocking the audio thread. UI thread reads.
  void setMasterTapEnabled(bool on) { tapOn_.store(on); }
  size_t readMasterTap(float* interleaved, size_t maxFrames);
  uint64_t masterTapDropped() const { return tapDropped_.load(); }
  // "Heard" tap: what the listener hears (the mix, or the reference while A/B is on B), before the monitor
  // section. Same rules as the master tap.
  size_t readHeardTap(float* interleaved, size_t maxFrames);
  // Reference tap: the reference as it plays (on A or B, without the level-match gain), for comparing levels.
  // Nothing is written while the reference is stopped.
  size_t readRefTap(float* interleaved, size_t maxFrames);

  // Worker threads for parallel track/bus processing (-1 = automatic: cores-1, max 7; 0 = single-threaded).
  // Not real-time safe: call while audio is stopped. Output is bit-identical for any thread count.
  void setWorkerThreads(int n);
  int workerThreads() const { return pool_.workers(); }
  // Runs on each worker when it starts (the app uses it to raise thread priority).
  static inline std::function<void()> workerInit;

  // --- audio thread ---
  // in: nIn hardware input buffers; out: nOut (>=2) hardware output buffers (stereo main out).
  void process(const float* const* in, int nIn, float* const* out, int nOut, int n);

  // Latency the engine adds: the plugin delay compensation (0 with Airwindows only).
  int latencySamples() const { return (int)pluginDelay(); }

 private:
  // slot >= 0: put `fx` in that slot (the old one is handed back to be freed).
  // slot == kChainCmd: a reorder, the insert in slot `from` moves to `to` and the ones between shift (the same move
  // the UI side made to its ownership map; same instances, nothing freed). Commands stay small whatever kMaxInserts is.
  static constexpr int kChainCmd = -1;
  struct Cmd { int channelId; int slot; InsertProcessor* fx; int from = 0, to = 0; };
  struct SegCtx;
  void processTrack(int ti, const SegCtx& c);
  bool applyAutomation(int64_t pos);  // audio thread; false: no lanes
  struct MidiTrackState;
  bool processMidi(int m, const SegCtx& c, bool anySolo);  // audio thread: voices or the instrument, then the channel
  void startVoice(MidiTrackState& t, int pad, float vel, int offset);  // audio thread
  void publishDrums(int m);
  int chainLatency(const Channel& c, const InsertProcessor* skip = nullptr) const;  // audio thread
  struct DelayLine;
  void delayInto(DelayLine& d, int delay, const float* l, const float* r, bool live, float* dl, float* dr, int n);
  void dropInsertLanes(const InsertProcessor* fx);  // UI thread
  void processBus(int bi, int n, bool anyBusSolo);
  Channel* resolve(int id);
  void applyCommands();
  // The channel's inserts in slot order (series, parallel groups averaged), then the chain wet / dry.
  // `buf`: the channel's chain buffers (chainBuf_); `skip`: an insert run elsewhere (the meter on the master).
  void runChain(Channel& c, int buf, float* l, float* r, int n, const InsertProcessor* skip = nullptr);
  void updateMeter(Meter& m, const float* l, const float* r, int n);
  double beatSamples() const;
  void addClick(float* l, float* r, int n, int64_t pos);

  double sr_;
  Transport transport_;
  Metronome metro_;
  std::atomic<const TempoMap*> tempo_{nullptr};
  std::vector<std::unique_ptr<TempoMap>> tempoMaps_;  // every map published (the audio thread may still read one)
  std::unique_ptr<DiskWriter> writer_;
  std::array<std::vector<std::unique_ptr<Take>>, kMaxTracks> takes_;
  std::array<int, kMaxTracks> takeBase_{};  // first take of the current session's list
  std::vector<std::unique_ptr<Take>> removedTakes_;  // kept alive until the engine is destroyed
  std::vector<std::unique_ptr<Comp>> comps_;         // every comp published (the audio thread may still read one)
  void publishComp(int track, std::vector<CompSection> sections, bool silenceOutside);
  void renderComp(const Comp& cp, const Take* base, int64_t pos, int n, float* l, float* r) const;
  FloatRing tap_{1u << 17};                          // master tap: ~0.68 s of stereo at 96 kHz
  FloatRing heardTap_{1u << 17};
  FloatRing refTap_{1u << 17};
  std::array<std::vector<float>, 2> refBuf_;         // the reference's samples for the current block
  std::atomic<bool> tapOn_{false};
  std::atomic<uint64_t> tapDropped_{0};
  Monitor mon_;
  std::atomic<const Reference*> ref_{nullptr};
  std::vector<std::unique_ptr<Reference>> refs_;     // every reference ever loaded (kept alive, see setReference)
  float refGain_ = 1.f;                              // audio thread: current (ramped) reference gain
  void writeTap(FloatRing& ring, const float* l, const float* r, int n);
  void applyMonitor(float* l, float* r, int n, int64_t refLen);
  std::array<Channel, kMaxTracks> tracks_;
  std::array<Channel, kNumBuses> buses_;
  Channel master_;
  // UI-side ownership map (what the UI believes is installed).
  std::array<std::array<std::unique_ptr<InsertProcessor>, kMaxInserts>, kMaxTracks + kNumBuses + 1 + kMidiTracks> owned_;  // + master, MIDI
  std::vector<std::unique_ptr<InsertProcessor>> retiring_;
  int maxBlock_ = kMaxBlock;
  std::string takeError_;
  // Read-ahead for takes played from their files: a thread that loads the next few seconds from the play position
  // (and the loop start) so the audio thread rarely waits for the disk. Started with the first such take.
  struct MappedRef { std::weak_ptr<MappedFile> file; int64_t start; size_t offset, frames, frameBytes; };
  std::mutex readMu_; std::vector<MappedRef> readList_;
  std::thread readTh_; std::atomic<bool> readRun_{false};
  void readAheadLoop();
  InsertFactory factory_;  // removed, awaiting return from audio thread
  Spsc<Cmd, 1024> toAudio_;
  Spsc<InsertProcessor*, 1024> fromAudio_;

  std::array<std::vector<float>, 2> busBuf_[kNumBuses];
  std::array<std::vector<float>, 2> masterBuf_;
  std::array<std::vector<float>, 2> work_;
  std::array<std::array<std::vector<float>, 2>, kMaxTracks> trackBuf_;
  // Per channel (tracks, buses, master): dry L/R for the wet / dry, a parallel group's input L/R and its sum L/R.
  std::array<std::array<std::vector<float>, 6>, kMaxTracks + kNumBuses + 1 + kMidiTracks> chainBuf_;
  std::array<char, kMaxTracks> trackLive_{};
  // MIDI tracks
  struct Hit { int pad; float vel; };  // vel 0: note off (instruments)
  struct Voice { const DrumSample* s = nullptr; double pos = 0, inc = 1; float gl = 0, gr = 0; int pad = -1, delay = 0, fadeAt = -1; float fade = 1.f; uint64_t age = 0; };
  static constexpr int kVoices = 64;
  struct MidiTrackState {
    Channel ch;
    std::atomic<int> kind{kMidiDrums};
    std::array<DrumPad, kDrumPads> pads;
    DrumSong song;            // UI thread
    int version = 0;
    std::atomic<const DrumSequence*> seq{nullptr}, hazard{nullptr};
    std::unique_ptr<DrumSequence> seqUi;
    std::vector<std::unique_ptr<DrumSequence>> retired;
    Spsc<Hit, 256> uiHits, midiHits;
    std::array<Voice, kVoices> voices;
    uint64_t voiceAge = 0;
    std::unique_ptr<InsertProcessor> instOwned;  // UI side
    InsertProcessor* inst = nullptr;             // audio thread
    std::array<uint8_t, 128> seqHeld{};          // audio thread: notes the arrangement started on the instrument
    bool wasPlaying = false; int64_t nextPos = -1;
    std::array<std::vector<float>, 2> buf;
  };
  std::array<std::unique_ptr<MidiTrackState>, kMidiTracks> midi_;
  std::vector<std::pair<std::string, std::unique_ptr<DrumSample>>> drumSamples_;  // loaded sounds, by source
  std::atomic<uint32_t> midiTargets_{1};
  static constexpr int kInstCmd = -2;  // a Cmd that installs a MIDI track's instrument
  // Plugin delay compensation: one delay line per path into a bus or the master (tracks, MIDI tracks, buses).
  struct DelayLine { std::vector<float> l, r; int pos = 0, delay = 0; };
  std::array<DelayLine, kMaxTracks + kMidiTracks + kNumBuses> delays_;
  Channel dry_;                                      // the dry master (see dryMaster)
  DelayLine dryDelay_;                               // lines it up with the master inserts
  std::array<std::vector<float>, 2> dryBuf_;
  float wetSm_ = 1.f, drySm_ = 0.f;                  // audio thread: masterOut, ramped (no click on a switch)
  std::atomic<int64_t> delayTotal_{0};
  std::atomic<int> samplerL_{-1}, samplerR_{-1};
  FloatRing samplerTap_{1u << 21};  // ~10 s of stereo at 96 kHz
  // Automation: the published set (audio thread reads), what the UI last published, and older sets waiting to be freed.
  // The audio thread marks the set it is reading in autoHazard_, so the UI frees only sets nobody can still be reading.
  std::atomic<const Automation*> auto_{nullptr};
  std::atomic<const Automation*> autoHazard_{nullptr};
  std::unique_ptr<Automation> autoUi_ = std::make_unique<Automation>();
  std::vector<std::unique_ptr<Automation>> autoRetired_;
  WorkPool pool_;
};

}  // namespace airdaw

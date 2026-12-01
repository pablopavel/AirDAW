// MIDI tracks: up to kMidiTracks mixer channels (ids kMidiBase + i). Each is a drum machine (16 sample pads, below) or
// an instrument (a hosted VST3 synth, see InsertProcessor::isInstrument). Notes are in beats (the
// metronome's beats from the start of the song), so they follow the tempo map. Two ways to arrange them:
//   * Timeline: one list of notes across the whole song.
//   * Patterns: short loops (1..8 bars) placed at bars of the song.
// The engine plays a flattened, sorted list of notes made from whichever mode is on (DrumSong::flatten).
// Sounds: built-in synthesised kits ("synth:<kit>/<sound>") or audio files, loaded at the engine's sample rate.
#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace airdaw {

constexpr int kDrumPads = 16;
constexpr int kMidiTracks = 8;
constexpr int kMidiBase = 300;          // channel ids 300..307
constexpr int kDrumChannel = kMidiBase; // sessions from before MIDI tracks had one drum machine here
enum MidiKind { kMidiDrums = 0, kMidiInstrument = 1 };

struct DrumSample {          // immutable once made; at the engine's sample rate
  std::vector<float> l, r;   // r empty: mono
  std::string source;        // "synth:Kit/Sound" or a file path
};

struct DrumPad {
  std::atomic<const DrumSample*> sample{nullptr};
  std::atomic<float> gainDb{0.f}, pan{0.f}, tune{0.f};  // tune: semitones (-24..24)
  std::atomic<int> choke{0};                             // 0 none; pads in the same group (1..4) cut each other off
  std::atomic<bool> mute{false};
  std::atomic<unsigned> hits{0};                         // counts every start (the UI lights the pad)
  std::atomic<int> midiNote{-1};                        // the MIDI note that plays it (read on the MIDI thread)
  // UI thread only
  std::string name, source;
};

struct DrumNote {
  double beat = 0.0;   // start (beats)
  double len = 0.25;   // length (beats); drums are one-shots (the length is for editing), instruments hold the note
  int pad = 0;         // drum machine: the pad (0..15); instrument: the MIDI note (0..127)
  float vel = 0.8f;    // 0..1
};

struct DrumPattern {
  std::string name;
  int bars = 1;                  // 1..8
  std::vector<DrumNote> notes;   // beats from the pattern's start
};

struct DrumPlacement { int bar = 0; int pattern = 0; };  // 0-based bar of the song

struct DrumSong {
  enum Mode { Timeline = 0, Patterns = 1 };
  int mode = Timeline;
  std::vector<DrumNote> timeline;
  std::vector<DrumPattern> patterns;
  std::vector<DrumPlacement> placements;
  // The notes that play, sorted by beat. Patterns are laid out with `beatsAtBar` (the tempo map's beats before a bar)
  // and `bpbAtBar` (its beats per bar), so a pattern placed in a 3/4 section is read in 3/4.
  std::vector<DrumNote> flatten(const std::vector<double>& beatsAtBar, const std::vector<int>& bpbAtBar) const;
};

// The sequence the audio thread plays: published whole (immutable).
struct DrumSequence {
  std::vector<DrumNote> notes;  // sorted by start
  std::vector<DrumNote> ends;   // the same notes sorted by end (beat + len): instruments' note-offs
  double endBeat = 0.0;
};

// Built-in kits (synthesised): each has 16 sounds in pad order.
struct SynthKit { std::string name; std::vector<std::string> sounds; };
const std::vector<SynthKit>& synthKits();
// Renders "synth:<kit>/<sound>" at `sampleRate`. False when unknown.
bool synthDrum(const std::string& kit, const std::string& sound, double sampleRate, DrumSample& out);
// General MIDI drum notes for the 16 pads of a built-in kit (kick 36, snare 38, ...).
int defaultDrumNote(int pad);

}  // namespace airdaw

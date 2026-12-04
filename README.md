# AirDAW (work in progress)
Lightweight open-source DAW built around the Airwindows effects. License: AGPLv3, Copyright (C) 2026 trashmannightcrawler (see NOTICE.md).

## Download (Windows)
[`dist/AirDAW-win64.zip`](dist/AirDAW-win64.zip): unzip anywhere and run `AirDAW.exe` (64-bit Windows 10/11; nothing to install,
ASIO and WASAPI built in). It is not code-signed, so Windows SmartScreen may ask once: "More info" > "Run anyway".

## Download (macOS, Linux)
From the [Releases page](https://github.com/pablopavel/AirDAW/releases) (newest AirDAW release, e.g. `v0.1.0`; the
"Airwindows plugin library" releases there are for the Plugins panel). Built by GitHub Actions
([`.github/workflows/build.yml`](.github/workflows/build.yml)); the Windows zip is attached there too.
- **macOS** 10.15 or later, Apple silicon and Intel (`AirDAW-macOS.zip`): unzip and move `AirDAW.app` to Applications. It
  is not signed with an Apple developer certificate, so macOS blocks the first launch: open it once, then System Settings >
  Privacy & Security > "Open Anyway" (or in Terminal: `xattr -dr com.apple.quarantine /Applications/AirDAW.app`). Allow
  the microphone when asked, or recordings are silent. AAC export uses macOS's own encoder; MP3 needs `brew install lame`.
- **Linux** x64 (`AirDAW-linux-x64.tar.gz`): unpack and run `AirDAW/AirDAW`. Needs ALSA (and JACK if you use it),
  FreeType and fontconfig, present on most desktops. MP3 / AAC export uses `lame` or `ffmpeg` if installed.
- Not on macOS / Linux yet: capturing system audio (use a loopback device such as BlackHole on macOS, or a PipeWire /
  PulseAudio monitor source on Linux, as an input instead); ASIO is Windows-only (macOS uses Core Audio, Linux ALSA / JACK).

## Problems and crash reports
AirDAW keeps an error log: Project > Error log shows the file (`AirDAW-error-log.txt`; Windows `%APPDATA%\AirDAW`, macOS
`~/Library/Application Support/AirDAW`, Linux `~/.config/AirDAW`). It notes the computer and audio device, warnings,
audio dropouts and, if AirDAW crashes, a crash report; after a crash AirDAW offers to show it on the next start. Send that
file with a short description of what you were doing (a [GitHub issue](https://github.com/pablopavel/AirDAW/issues) works).
It contains no audio and no project contents, only file and device names.

## Layout
- `core/`   audio engine, Airwindows host, sessions, recording, export, loudness analysis (no GUI / audio-driver dependency; builds and tests headless)
- `app/`    the JUCE application: deck, mixer, insert panel, meter dock / reference suite, Listen mode, Display and Plugins panels, MIDI Learn
- `tests/`  engine tests + full-load benchmark (`engine_tests`)
- `fxlib/`  standalone build of the Airwindows library as `AirwindowsFX.dll` (used by the release workflow in `.github/workflows/`)
- `docs/`   design mockup (`airdaw-v4.html`, `AIRDAW_DESIGN_HANDOFF.md`), Windows build guide, `TO_TEST.md` (features waiting for a hands-on test)
- `third_party/airwin2rack`  Airwindows Consolidated (MIT), 514 effects; `third_party/JUCE`  GUI, audio devices, file I/O

## Build
Windows (Visual Studio 2022 or newer, x64 Native Tools prompt): see [docs/WINDOWS_BUILD.md](docs/WINDOWS_BUILD.md).

    git clone --recursive https://github.com/pablopavel/AirDAW && cd AirDAW
    cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DAIRDAW_ASIO_SDK=C:\dev\asiosdk
    cmake --build build && build\engine_tests.exe

Without `--recursive`, `setup_third_party.sh` fetches airwin2rack and JUCE. The app is `build/AirDAW_artefacts/Release/AirDAW.exe`.

macOS (Xcode command line tools, CMake, Ninja) and Linux (GCC or Clang, CMake, Ninja, and the ALSA / JACK / X11 / FreeType /
fontconfig development packages listed in the workflow): the same commands without `-DAIRDAW_ASIO_SDK`.

## Status
Runs on Windows 11 with ASIO (tested with a Black Lion Revolution 2x2 at 96 kHz / 64 samples).

- **Engine:** 24 tracks (mono/stereo), 4 buses, master; up to 32 inserts per channel (Airwindows or VST3), reorderable,
  in series or parallel groups, with a chain wet / dry; fader, pan,
  gain, mute, solo, polarity; click-free ramps; lock-free insert changes; multi-core processing with bit-identical
  output for any thread count; metronome (never recorded) with count-in, tap tempo, seven click sounds and a
  tempo map (tempo / time-signature changes by bar, edited on a bar ruler or as a list).
  **MIDI tracks** (up to 8): each a drum machine or a VST3 instrument, with its own piano roll; played from the
  keys, the pads or a MIDI keyboard, recorded with note lengths. **VST3 plugins**: a background scan (each file read by a
  separate process, so a crashing plugin can't take AirDAW down), VST3 effects in the insert picker, and plugin delay
  compensation on every path (playback, recording, the click, exports).
  **Drum machine** (a MIDI track): 16 pads (mouse or MIDI, learnable notes), four synthesised kits, your own sounds
  from files or sampled from any input (incl. System audio), saved kits, choke groups, tune / level / pan per pad, and a
  piano roll with velocity lane, grid, quantise and swing; notes on one Timeline or as Patterns placed on bars, played
  sample-accurately through tempo changes, recorded from pad hits, included in exports and stems.
  **Automation** of faders, trim, pan, chain mix and every plugin knob: right-click a control > Record automation, then
  move it while the song plays (Latch: it keeps writing until you stop); the engine plays the lanes back every 256
  samples, exports include them, and a red dot marks a control that has automation.
- **Recording:** lock-free disk writer (32-bit float WAV), punch in/out, loop passes as separate takes, input monitoring on
  armed tracks. Takes bar: keep / delete unkept, and **comping** (pick a take per loop region, adjustable crossfades,
  outside the regions the track's take or silence; double-click a take to bring back its loop region).
- **Projects:** JSON `.airdaw` sessions, one folder per project (audio, autosave), timed auto-save with recovery, Save As, cloud backup (each save and auto-save copied into a synced folder such as Google Drive's My Drive, set in Audio settings)
  moves takes into the project, double-click a project file to open it. Export (Ctrl+E): the mix and / or track or bus stems, to WAV (16-bit dithered / 24 / 32 float), FLAC, MP3,
  AAC (.m4a, both through Windows' own encoders) or Ogg Vorbis, at any sample rate (windowed-sinc conversion), peak or
  loudness normalising (-14 / -16 / -23 LUFS, never above -1 dBTP), a chosen tail; the range is set on a small
  waveform with start / end handles you can listen to.
  System audio input (Windows): any track can record what Windows plays (YouTube, other apps) through WASAPI loopback,
  clock-drift corrected into the project's rate.
  Import (Ctrl+I or drag and drop): WAV, AIFF, FLAC, Ogg or MP3 files as new tracks or takes, converted to the
  project's rate, optionally lined up by Broadcast WAV time stamps and taking the project tempo from ACID info or the name.
  Undo / redo (Ctrl+Z, Ctrl+Y) for mixer, insert, track, take, tempo and loop edits.
- **Mixing UI:** the approved mockup ported to JUCE: deck, song overview, mixer strips (add, remove and drag to reorder,
  one Inserts button each), insert panel as cards or, as a Display option, a 500-series rack (faceplate finish by plugin category), with every plugin
  parameter, presets, favourites and Airwindows write-ups; whole insert chains saved and loaded as chain presets
  (`Documents/AirDAW/Chain Presets/*.airchain`). backlit transport keys and console-style menu keys in the
  deck; "Scope A" application icon (`AirDAW.exe --render-icon resources/icon`).
- **Listening:** Hit Record Meter (VST3) in the meter dock, always the last master insert, with a dark view (a port of
  its display, same measurements) and a plain-words guide (i), reference suite and Listen mode sharing 12 tools (stereo field,
  31-band RTA, loudness with EBU R128 / true peak, target loudness, tonal balance, spectrogram, loudness history, band
  phase/width, headroom, listening notes, ear-break timer, reference A/B). Monitor section (Mono, Dim, Pol, L/R/Mid/Side).
  Reference A/B with level matching, own transport or song sync, side-by-side levels; each project remembers its reference.
- **Display panel:** eras and classic looks, accent and glow, readout colours, faceplates, tints, corners, screws, buttons
  (console caps, bat-handle toggles, classic), knob / fader / VU materials, side trim (woods, rack ears, tolex, chrome),
  eight typefaces, OLED / standard, scale, pixel shift.
- **Plugins panel:** Airwindows can be updated without a new AirDAW: a weekly GitHub workflow builds the newest Airwindows as
  `AirwindowsFX.dll` and publishes it as a release; AirDAW checks, downloads and verifies (SHA-256) on request, activates it
  at the next launch and keeps older builds for roll back. The built-in copy is always the fallback.
- **MIDI Learn:** every control (and every plugin parameter) can be mapped; fixed knobs pick up, endless knobs are detected;
  DAW mappings are saved app-wide, plugin mappings per project.
- **Robustness:** the audio device reconnects after a dropout and a stuck driver never freezes the window; a log of startup,
  devices and MIDI is written to `%APPDATA%\AirDAW\AirDAW.log`.

Features built but not yet tried with real hardware are listed in [docs/TO_TEST.md](docs/TO_TEST.md).
Next: cable round-trip latency test and the lowest crackle-free buffer size.

## Decisions
- Hit Record Meter is not part of Consolidated; it is hosted as a VST3 via JUCE plugin hosting (download from
  github.com/airwindows/Meter/releases, then "Load Hit Record Meter..." in the meter dock).
- Airwindows effects run in-process from one table (`core/include/airdaw/fx_library.h`) whether they come from the
  built-in copy or `AirwindowsFX.dll`, so both behave identically (tested bit for bit).
- The engine never allocates, locks or does I/O on the audio thread; anything the audio thread reads (takes, comps, the
  reference) is replaced as a whole and kept alive, never edited in place.

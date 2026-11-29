# Features waiting for a hands-on test

Built and covered by the engine tests and snapshot checks, but not yet tried with real hardware and real recordings.
When something works, it is removed from this list; when it doesn't, it gets a note and a fix.

Last updated: 2026-11-27

## Mixer extras
- [ ] Channel polarity (⌀) on tracks and buses: flips the sound; takes recorded with ⌀ on play back normally.
- [ ] Tap tempo (deck button and Audio settings) with the click on.

## MIDI Learn
- [ ] Fixed knobs / faders (Samson, Korg): the control waits until the knob passes its value, then follows.
- [ ] Pads / buttons on the Samson and Korg (Play, mute, solo, arm, monitor buttons).
- [ ] A plugin knob mapping is saved with the project and comes back after reopening it.
- [ ] Mappings survive a restart of AirDAW; the Mappings window can change a mapping's mode and remove it.

## Plugins panel
The first plugin-library release exists (airwindows-2026.11.22-91b3343, the same build as the built-in copy), and a
check from AirDAW against GitHub answers "up to date". Installing can only be tried once Airwindows publishes something
newer (the workflow checks every Monday).
- [ ] When Plugins shows an amber dot / "Update available": Install update, restart AirDAW, the panel shows the new build.
- [ ] Roll back, restart: the previous build is back.

## Audio device
- [ ] If the interface drops out (USB), AirDAW reconnects by itself; if the driver is stuck, the footer says so and the window stays responsive.
- [ ] Switching the audio driver / sample rate with the Hit Record Meter loaded no longer crashes.

## Chain presets
- [ ] Insert panel → Chain presets → Save this chain as a preset: a track's plugins (with their settings, bypass, parallel and chain mix) are saved under a name.
- [ ] Chain presets → load it onto another track or bus: its old plugins are replaced, the chain sounds the same, and Ctrl+Z undoes it.
- [ ] On the master: saving leaves out the Hit Record Meter, and loading keeps it as the last insert.
- [ ] Delete preset and Show the presets folder work; a chain with a missing VST3 loads the rest with a warning.

## Projects
- [ ] Double-clicking a .airdaw file opens that project; with AirDAW already open, it opens in the running window.
- [ ] Cloud backup (Audio settings): Choose folder → My Drive (Google Drive for desktop running); Save → My Drive\AirDAW\<project> appears with the .airdaw, audio and autosave folders, and Drive uploads it.
- [ ] Cloud backup: an auto-save is copied too; only changed files copy again ("up to date" when nothing changed); a save during recording copies after you stop.
- [ ] Cloud backup: with Google Drive closed (or the folder gone) a save warns "Cloud backup failed"; the setting and folder are remembered after a restart.

## Deferred (not testing VST3 plugins for now)
- [ ] A hosted VST3 module: "Open plugin window" still opens it.

## To review later
- Hit Record Meter (i) guide: review the wording (app/ui/tools/HitMeterInfo.h).

## Not built yet (roadmap)
- Cable round-trip latency test and the lowest crackle-free buffer size (needs a patch cable from an output to an input).

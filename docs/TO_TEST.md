# Features waiting for a hands-on test

Built and covered by the engine tests and snapshot checks, but not yet tried with real hardware and real recordings.
When something works, it is removed from this list; when it doesn't, it gets a note and a fix.

Last updated: 2026-12-05

## Dry master (the master strip: second fader, Wet / Both / Dry)
- [ ] New project: Wet is lit, the dry fader is at -inf; playback sounds exactly as before.
- [ ] Put a plugin on the master (e.g. a compressor or a look-ahead limiter), raise the dry fader: its meter moves, the output does not change until Dry or Both is pressed.
- [ ] Dry: you hear the mix without the master inserts; Both: wet and dry together, in time (no flanging even with a look-ahead plugin on the master). Switching is click-free.
- [ ] The dry master's polarity button (bottom left of its fader): with Both and a polarity-flipping master plugin, flipping it fixes the thin sound.
- [ ] The VU meters, LUFS / true peak readouts, Hit Record Meter and Listen suite follow Wet / Both / Dry (they read what leaves the master); each fader's ladder reads its own path.
- [ ] Export renders what is selected (Both: wet + dry). Save, reopen: dry fader, polarity and Wet / Both / Dry come back. Ctrl+Z undoes them.
- [ ] The master's level ladders are wider; with the window short, the master strip still fits (VU and correlation give way first).

## Hit Record Meter
- [ ] The master's insert rack and its Inserts count no longer show the Hit Record Meter (so it can not be removed there); it still measures the master in the meter dock.
- [ ] Listen mode: Dark view off → the plugin's own display shows (no "Load Hit Record Meter" prompt); on again → the dark view. Same in the normal view.
- [ ] Open a project saved without the meter (or from before): the meter comes back by itself within a second, and the project does not count as changed.

## Low-memory and slow computers
- [ ] Big project on a low-memory laptop (or many long takes): it opens and plays without running out of memory; takes past a quarter of the computer's memory play straight from their files and sound the same; playing from a new position has no clicks after a moment.
- [ ] Save As of an Untitled project with many takes (files are moved while being played from): the project saves, every take plays afterwards.
- [ ] Recording: arm a track and record as usual; arm a second track while recording, it records from a moment after arming.
- [ ] Window down to 1024 x 600: everything still usable (the mixer scrolls, the meter dock folds away).
- [ ] Audio dropouts: on a slow computer or at a very small buffer, a status message says the computer could not keep up and suggests a larger buffer (at most once a minute).

## Error log (Project > Error log)
- [ ] Project > Error log shows AirDAW-error-log.txt in Explorer: a line per start (version, Windows, CPU, memory), the audio device, warnings shown in the status bar.
- [ ] After a crash (e.g. end AirDAW from Task Manager does not count; a real crash does), the next start says "AirDAW closed unexpectedly" and offers to show the log, which ends with a crash report.

## Mixer extras
- [ ] The small X at the top-left of a track's name removes it: straight away when it has no recorded takes, with a question when it does; on a MIDI track it asks when the track has notes, sounds or an instrument; the last audio track stays. The column now has just Add track and Add MIDI track; in Mixer full screen it is a full strip wide and the buses line up with the channels above.
- [ ] Mixer full screen (the corner button on the MASTER name plate): only the deck, the overview and the channels show, the strips in two rows (one row when the window is too short); the button again, METERS, or opening a channel's inserts goes back.
- [ ] Insert panel divider (between the panel and the mixer): drag to resize it, in normal and Listen mode; double-click returns it to its own height; the height is kept after a restart.
- [ ] Folding the mixer: drag the insert divider down (or the meter divider up) until the mixer is under ~200 px: it folds away and the panel you drag takes the room; dragging either divider back brings it out. Without dragging (opening the insert panel, a smaller window) the mixer never folds by itself.
- [ ] Display > Scale: 50-200 % in steps of 5; drag and let go, mouse wheel, click the value and type (e.g. 85), double-click the slider for 100 %; the whole window (and the drum, export, settings windows) follows and the choice is kept after a restart.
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
- [ ] A bigger interface (e.g. Focusrite 4i4 / 18i20, its "Focusrite USB ASIO" driver): every input and output can be turned on in Audio settings, each track's In menu lists all inputs, several armed tracks record at once.
- [ ] Audio settings > Master output: the mix plays on the chosen pair (e.g. Outputs 3 + 4) and the other outputs stay silent; the choice is kept after a restart.
- [ ] If the interface drops out (USB), AirDAW reconnects by itself; if the driver is stuck, the footer says so and the window stays responsive.
- [ ] Switching the audio driver / sample rate with the Hit Record Meter loaded no longer crashes.

## Export (Ctrl+E)
- [ ] Export window: drag the start / end handles (Shift: fine), type a time, the < > buttons; letting go of a handle plays from the start / plays the last 3 s and stops at the end. Click the waveform to listen from there. Whole song / Loop region set the range.
- [ ] Listening in the window switches the loop off and puts it back after; closing the window stops playback.
- [ ] The mix as WAV 16-bit (dithered), 24-bit, 32-bit float; FLAC; MP3; AAC (.m4a); Ogg: each opens and plays in another player, the length matches the range plus the tail.
- [ ] Sample rate: a 44.1 kHz export from a 96 kHz project sounds the same (no dullness, no harshness); MP3 / AAC from 96 kHz come out at 48 kHz.
- [ ] Normalise -14 LUFS: the file measures -14 LUFS in another meter; a loud mix stops at -1 dBTP and the note says so.
- [ ] Track stems / bus stems (with and without the mix): one numbered file per playing track or bus in the stems folder; together they sound like the mix; "Master inserts on stems" off leaves the master's plugins out.
- [ ] Cancel during an export removes its files; an export with a soloed track only has the soloed ones.

## macOS / Linux (the builds from GitHub Actions)
- [ ] macOS: AirDAW.app opens after "Open Anyway", asks for the microphone, plays and records through Core Audio (built-in and your interface), MIDI controllers work, the fonts look right, a VST3 scan finds your plugins, export WAV / AAC (and MP3 with lame installed), Plugins > Install update installs the Mac library.
- [ ] Linux: AirDAW runs from the tarball, plays and records through ALSA (and JACK), MIDI works, export WAV (MP3 / AAC with lame / ffmpeg installed).
- [ ] Both: it feels as light as on Windows.

## Hardware look (Display > Look > Classics > Hardware)
- [ ] It looks like old studio gear: worn warm-grey paint (chips, grime, scratches, a little rust), black fluted knobs whose ridges turn with the knob, worn black fader caps, zinc / brass / rusty screws, cream keys, red LED readouts; every other look is unchanged, and picking another look takes the Hardware keys away.
- [ ] Keys move: pressed they sink and spring back; latched ones (Mono, deck keys) stay a little lower and their lamp warms up and fades like a bulb; the transport keys (REC red, STOP blue, names printed under them) do the same.
- [ ] M / S / monitor / T / R are cream rocker switches: clicking tips the rocker over and lights its jewel lens (amber, blue, green, violet, red); a strip's Inserts lamp is a jewel too.
- [ ] Master VU (Listen mode): a dial meter with a white needle that sits at rest left of -20 when silent, reads 0 at -18 dBFS RMS (71 % of the scale, the real VU law) and goes into the red above 0.
- [ ] Its parts can be mixed with other looks from Surfaces / Hardware: Worn paint, Warm grey, Hardware buttons, Fluted knobs, Worn faders, Dial VU.
- [ ] Worn faders: each strip's cap is different (shade, how much of the white line is left, chips, scratches), now and then one sits crooked; they run in a real slot (no lit fill), and dragging one still works normally.
- [ ] Hardware II (Classics > Hardware II): navy worn enamel, black knobs with an oxblood fin pointer, dark keys whose legends light amber, chrome bat-handle toggles for M / S / monitor / T / R that flip over with a jewel lamp above each, a lamp-lit cream VU in Listen mode; switching between Hardware and Hardware II changes all of it.
- [ ] Garage Sale Find (Classics > Garage Sale Find): rust blooming from the edges, white paint splatter, dust, the odd hand-brushed teal replacement panel, masking-tape name labels in marker, mismatched knobs (one now and then just a bare shaft that still turns) and mismatched fader caps (one now and then missing: the bare tab still drags), lit red / orange / green / yellow rockers, odd-coloured keys, a dial + lamp-lit VU pair behind dusty glass (one cracked), a half-torn tour sticker and a $5 price dot on the deck, a cobweb in the corner, missing / green screws; nothing changes from one launch to the next.
- [ ] Speed: AirDAW feels as light as before the Hardware look (idle, playing, dragging faders, Listen mode), in every look.

## MIDI tracks (the mixer's column: + MIDI)
- [ ] + MIDI adds a MIDI track (up to 8): a drum machine with the Analog kit, its window opens; the strip's button opens / closes the window (lit while open); right-click the name > Remove MIDI track.
- [ ] An old project with the drum machine opens with it as MIDI 1 (pads, notes, settings kept); a new project has no MIDI tracks.
- [ ] Instrument: switch the window to Instrument, choose a VST3 synth (after a scan), Open instrument window shows its editor; the keys at the left of the piano roll play it; drawn notes play with their lengths, in time; Stop releases held notes.
- [ ] Your MIDI keyboard plays the armed MIDI track (or, with none armed, the one whose window is open, else the first); arm + Record: held keys become notes with their lengths (on the grid with "Quantise while recording"); several drum-machine tracks each play their own pads.
- [ ] Save, close, reopen: MIDI tracks come back with their kind, kit or instrument (and its sound settings), notes and patterns; Ctrl+Z undoes note edits; an export includes them and Track stems gives each its own stem.

## VST3 plugins (Plugins panel > VST3, or the insert picker's last category, "All Those Other Plug-ins…")
- [ ] Scan for VST3 plugins: it runs in the background and lists effects and instruments (a plugin that crashes while being read is skipped as failed, AirDAW keeps running); Add a folder adds another place to look.
- [ ] Insert picker: "All Those Other Plug-ins…" at the bottom of the categories lists every VST3 effect (name · maker, A to Z) and, last, Scan again; typing in the search finds them too; loading one puts it in the slot with its knobs, Open plugin window shows its editor; it saves and loads with the project and in chain presets.
- [ ] Plugin delay compensation: a plugin with delay (e.g. a linear-phase EQ or look-ahead limiter) on one track keeps it in time with the others; the deck's latency readout shows "pdc" and its tooltip the delay; recording a new take over it lines up; an export starts on time.
- [ ] Buffer size told to plugins: with VST3 effects and an instrument loaded, change the buffer size in Audio settings (e.g. 256, then 1024): the project carries over (plugin settings, open project, takes), plugins keep sounding right, nothing crackles more than before; IRPaul and other block-size-sensitive plugins sound right; an export with plugins sounds the same as playback.

## Drum machine (a MIDI track set to Drum machine)
- [ ] The window stays in front of AirDAW when you click the mixer, closes only with its close button or the strip's button (lit while open), and drags smoothly.
- [ ] Click the pads (grey rubber, pad 1 bottom left; the LED above lights on a hit): each sounds at once; the 4 built-in kits (Analog, Punch, Electro, Lo-Fi) load from "Load a kit"; the closed hat cuts off the open hat.
- [ ] MIDI: your controller's pads / keys play the pads (General MIDI notes by default); Learn assigns a note to the selected pad; a note mapped in MIDI Learn doesn't play a pad.
- [ ] Piano roll: click adds a note, drag moves (Alt: off the grid), drag the right edge lengthens, double-click / right-click deletes, Ctrl+drag selects, Ctrl+C / V / D, Delete, Q quantises (with swing); it plays in time and the playhead follows.
- [ ] Velocity button (V): click and hold a note, drag up / down (Shift: finer) to set its velocity; grabbing a selected note moves the selection together.
- [ ] Recording: arm (R on the strip or Rec arm), press Record, play pads (mouse or MIDI): the hits become notes (on the grid with "Quantise while recording"); loop passes add to them.
- [ ] Patterns: 32 slots (lit when they have notes); click a slot to edit it; click an empty bar on the song row to place it, click a placed pattern to open it, Ctrl+click replaces, right-click removes; Copy to next empty / Clear pattern; "Patterns to timeline"; a 3/4 tempo change reads a pattern in 3/4.
- [ ] Sound picker: categories (Kicks, Snares, Hi-hats, ...) open on hover, search works, Your samples lists the project's drum files; Level / Pan / Tune knobs (double-click resets).
- [ ] Sounds: Load file onto a pad (WAV / MP3 / FLAC...); Sample a pad from In 1 / a stereo pair / System audio (silence trimmed); Save kit, then load it in another project (its files come too).
- [ ] The MIDI track's channel: inserts, fader, pan, mute / solo, route to a bus, automation; Save As moves its sample files into the project.

## Loop region
- [ ] New project, Loop on: the left edge (at the very start) can be grabbed and dragged right away. Click and hold inside the region, drag: the whole region moves on bars (Shift: freely), keeping its length in bars, also across tempo / time-signature changes (into a slower part it gets longer); a plain click inside still moves the playhead.
- [ ] Dragging a loop edge on the overview snaps to bars; holding Shift places it freely. Ctrl+drag makes a new region on bars, Shift+drag anywhere. The Loop button's whole-song region ends on a bar line.

## System audio input (a track's In button > System audio)
- [ ] Pick System audio on a track, arm it, play a YouTube video and record: the take has the video's sound, clean (no clicks or dropouts), at the right pitch.
- [ ] A long capture (10+ minutes) stays clean; changing Windows' default output device while it runs switches to the new one.
- [ ] With AirDAW on ASIO, the take has only the other apps' sound; on Windows Audio with the same output, AirDAW's own playback is captured too (expected).
- [ ] Choosing another input (or None) on every such track stops the capture.

## Import (Project > Import audio, Ctrl+I, or drop files on the window)
- [ ] Import several stems: each lands on its own track (empty tracks first, then new ones), named after the file, stereo files on stereo tracks, all starting at 0:00 and in time with each other.
- [ ] A file at another sample rate (e.g. 44.1 kHz into a 96 kHz project) plays at the right pitch and speed; the copy is in the project's audio folder.
- [ ] Stems with Broadcast WAV time stamps (e.g. from Pro Tools / Logic / Reaper with time stamps on): "Line them up" keeps their offsets.
- [ ] A loop with tempo info (ACID, e.g. from a sample pack) or "120 BPM" in its name: the Tempo option sets the project tempo (and time signature from ACID); unticked leaves it alone.
- [ ] "New take on <track>" adds the file as a take on that track; "At the playhead" starts it there; Ctrl+Z undoes an import; Cancel during a long import leaves nothing behind.

## Automation (right-click a fader, trim, pan, chain mix or plugin knob)
- [ ] Right-click > Record automation: a red ring appears on the control; play, move it, let go: it keeps writing its value until you press Stop, and the red dot appears.
- [ ] Play it back: the control moves by itself and you hear the change; a second pass over part of it replaces only that stretch.
- [ ] Automation on (untick): the dot dims and the control stays where you put it; Clear automation removes the dot and the lane.
- [ ] Plugin knobs: automation follows the plugin when you drag it to another slot; removing the plugin removes its automation.
- [ ] With the loop on, each pass round the loop rewrites the loop region; recording stays armed after Stop until you untick Record automation.
- [ ] MIDI Learn: an armed control moved from the MIDI controller records automation too (fader, pan, trim, chain mix, plugin knobs).
- [ ] Save, close and reopen: the automation and dots come back; an export includes the automated moves; Ctrl+Z undoes a recorded pass.

## Loop and plugin picker
- [ ] With no loop region, the Loop button sets one over the whole song (4 bars in an empty project) and turns the loop on.
- [ ] The plugin picker (+ Load into slot): categories open as soon as the mouse is over them, no lag; typing searches all plugins; Enter loads the first match; Esc closes.

## Chain presets
- [ ] Insert panel → Chain presets → Save this chain as a preset: a track's plugins (with their settings, bypass, parallel and chain mix) are saved under a name.
- [ ] Chain presets → load it onto another track or bus: its old plugins are replaced, the chain sounds the same, and Ctrl+Z undoes it.
- [ ] On the master: saving leaves out the Hit Record Meter, and loading keeps it as the last insert.
- [ ] Delete preset and Show the presets folder work; a chain with a missing VST3 loads the rest with a warning.

## Projects
- [ ] Ctrl+S saves (Ctrl+Shift+S: Save As) after clicking any control, and from the drum machine window.
- [ ] Double-clicking a .airdaw file opens that project; with AirDAW already open, it opens in the running window.
- [ ] Auto-save "kept" number (Audio settings): type e.g. 3; after a 4th auto-save the project's autosave folder still has 3, the oldest gone; the number is remembered after a restart.
- [ ] Cloud backup (Audio settings): Choose folder → My Drive (Google Drive for desktop running); Save → My Drive\AirDAW\<project> appears with the .airdaw, audio and autosave folders, and Drive uploads it.
- [ ] Cloud backup: an auto-save is copied too; only changed files copy again ("up to date" when nothing changed); a save during recording copies after you stop.
- [ ] Cloud backup: with Google Drive closed (or the folder gone) a save warns "Cloud backup failed"; the setting and folder are remembered after a restart.
- [ ] Unsaved audio on close: new project, record a take, close the window (X, Alt+F4) → "Unsaved audio" asks Save as... / Quit without saving / Cancel. Save as... → choose a name → the project is saved and AirDAW closes; Cancel → stays open.
- [ ] Unsaved audio on close, saved project: record another take without saving, close → asks "Save" (saves in place, then closes). After Ctrl+S, closing asks nothing.
- [ ] Unsaved MIDI on close: new project, add notes on a MIDI track (drum machine or instrument, played in or drawn), close → "Unsaved MIDI" asks the same; after saving, closing asks nothing. Changing the audio device in between does not make it ask.
- [ ] Unsaved audio on close while recording: close during a take → recording stops, the take is kept, then the question appears.
- [ ] Unsaved changes on close: open a saved project, move a fader (or a pan, an insert, a plugin setting, the tempo), close → "Unsaved changes" asks Save / Quit without saving / Cancel. Open it, play it, switch Listen / Dark view, change the audio device, close → asks nothing.
- [ ] Unsaved changes on Open: with an unsaved change, Project > Open another project → asks "Save before opening …?" first (Save / Don't save / Cancel).

## Deferred (not testing VST3 plugins for now)
- [ ] A hosted VST3 module: "Open plugin window" still opens it.

## To review later
- Hit Record Meter (i) guide: review the wording (app/ui/tools/HitMeterInfo.h).

## Not built yet (roadmap)
- Cable round-trip latency test and the lowest crackle-free buffer size (needs a patch cable from an output to an input).
- A downloadable AirDAW.exe on the GitHub repo (a release by hand, or a workflow that builds one per version tag).
- A Linux version (build fixes, then MP3/AAC export, system audio capture, plugin-library .so, AppImage packaging).
- Real drum sample packs as kits (the user will look for packs).

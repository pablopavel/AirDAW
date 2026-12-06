#pragma once
#include <juce_audio_utils/juce_audio_utils.h>
#include <memory>
#include <set>
#include <vector>
#include <string>
#include "AudioBridge.h"
#include "AutomationRecorder.h"
#include "CloudBackup.h"
#include "Export.h"
#include "Import.h"
#include "ui/ImportDialog.h"
#include "ui/DrumMachine.h"
#include "ui/ExportDialog.h"
#include "PluginWindow.h"
#include "ui/AirLookAndFeel.h"
#include "ui/AppCtx.h"
#include "ui/Deck.h"
#include "ui/DisplayPanel.h"
#include "ui/InsertPanel.h"
#include "ui/MeterDock.h"
#include "ui/Mixer.h"
#include "ui/Overview.h"
#include "ui/PluginInfo.h"
#include "ui/PluginsPanel.h"
#include "ui/SettingsWindow.h"
#include "ui/TakesBar.h"
#include "ui/tools/AnalysisHub.h"
#include "ui/tools/ToolSet.h"
#include "ui/tools/ListenRow.h"
#include "midi/MidiControl.h"
#include "midi/MidiLearnOverlay.h"

// The AirDAW main window (layout and look from docs/airdaw-v4.html):
// deck | song overview | insert panel (when open) | mixer | meter dock | footer.
class MainComponent : public juce::Component, public juce::DragAndDropContainer, public juce::FileDragAndDropTarget,
                      private juce::Timer, private juce::ChangeListener, private juce::KeyListener {
 public:
  explicit MainComponent(bool snapshotMode = false);
  ~MainComponent() override;
  void paint(juce::Graphics&) override;
  void resized() override;

  // Test hook: set up a named UI state, save a PNG of the window, quit. Not used in normal runs.
  void takeSnapshot(const juce::File& png, const juce::String& scenario);
  void snapshotWhenDone(const juce::File& png, const juce::String& scenario, int waited);

 private:
  // --- app logic (projects, recording, devices) ---
  void timerCallback() override;
  void changeListenerCallback(juce::ChangeBroadcaster*) override;
  bool keyPressed(const juce::KeyPress&, juce::Component*) override;
  void transport(ui::TransportKeys::Key k);
  void showProjectMenu();
  void newSession();
  void openSession();
  void openSessionFile(const juce::File& f);
 public:
  // A project opened from Explorer (double-click / "Open with"): loaded once the audio engine is up.
  void openOnStart(const juce::File& f) { pendingOpen_ = f; }
  void openFromOtherInstance(const juce::File& f) {
    if (autoEngine_) askToSave("opening " + f.getFileNameWithoutExtension(), [this, f] { openSessionFile(f); });
    else pendingOpen_ = f;
  }
  // Closing the app: when takes were recorded since the last save (or the project was never saved), asks first:
  // Save / Quit without saving / Cancel. A take still recording is stopped and kept before asking.
  void requestQuit(std::function<void()> quit);
 private:
  juce::File pendingOpen_;
  // then: runs after a successful save (Save As: once the chosen folder is written; not when the dialog is cancelled).
  void saveSession(bool saveAs, std::function<void()> then = {});
  bool saveProjectAs(const juce::File& chosen);
  std::set<std::string> takePaths();  // every take file the session refers to
  std::vector<uint64_t> midiPrints();  // per MIDI track: a fingerprint of its notes (timeline, patterns, placements)
  // The project as last saved / opened: its take files, its MIDI notes and its whole state (the undo snapshot: mixer,
  // inserts and their settings, tracks, tempo, project data). unsaved(): anything differs from that.
  void markSaved();
  std::string projectState(airdaw::Engine& e);
  bool unsaved();
  std::set<std::string> savedTakes_;
  std::vector<uint64_t> savedMidi_;
  std::string savedState_;
  // Asks to save first when the project has unsaved changes (closing, opening another project); then runs `go`.
  // `action`: what happens next ("closing", "opening another project").
  void askToSave(const juce::String& action, std::function<void()> go);
  bool savedBaseline_ = false;
  bool quitAsked_ = false, askInSnapshot_ = false;  // askInSnapshot_: the "quit-ask" snapshot scenario
  void setSessionFile(const juce::File& f);
  void applyAutoSaveSettings();
  void checkRecovery();
  void collectTakes();
  void chooseMeterPlugin();
  void loadMeter(const juce::File& vst3, bool quiet = false);
  juce::String meterFailed_;  // a meter file that would not load (not retried until another is chosen)
  int findMeter(airdaw::Engine& e) const;  // the master slot holding the Hit Record Meter, -1: none
  void openPluginWindow(int channelId, int slot);
  void updateDeviceStatus();
  bool requireAudio(const char* what);
  void toggleDisplayPanel();
  // The "menus": the Display and Plugins panels and the Audio, MIDI mappings and About plugin windows. Opening one
  // closes the others; a click anywhere else in the main window closes them (ClickAway). A plugin's own editor stays.
  enum Menu { MenuNone, MenuDisplay, MenuPlugins, MenuSettings, MenuMidi, MenuInfo };
  void closeMenus(Menu keep = MenuNone);
  struct ClickAway : juce::MouseListener {
    std::function<void(const juce::MouseEvent&)> onDown;
    std::function<void()> onTouched;  // a mouse release or wheel move: something may have been edited
    void mouseDown(const juce::MouseEvent& e) override { if (onDown) onDown(e); }
    void mouseUp(const juce::MouseEvent&) override { if (onTouched) onTouched(); }
    void mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails&) override { if (onTouched) onTouched(); }
  } clickAway_;
  // Undo / redo (Ctrl+Z, Ctrl+Y or Ctrl+Shift+Z, and the Project menu). The project's state (airdaw::undoState) is
  // taken shortly after each mouse release, wheel move or key, and every few seconds (MIDI controllers); when it
  // differs from the last one, that one goes on the undo list. Undo puts back only what differs. A project opened or
  // started resets the history. Not while recording.
  std::vector<std::string> undo_, redo_;
  std::string undoCur_;
  double undoTouched_ = 0;  // when something was last touched (ms), 0 = nothing pending
  bool undoOn_ = false;
  void undoReset();
  void undoCapture();
  void undoStep(bool redo);
  void clickedSomewhere(const juce::MouseEvent& e);
  void showAudioSettings();
  void applyTheme();
  void note(const juce::String& s, bool warn = false);
  void runScenario(const juce::String& name);
  void exportMix();  // the Export window, then chooseExportTarget, then startExport
  void chooseExportTarget(const exporter::Settings& s);
  // Import audio files (Project menu, Ctrl+I, or drop them on the window): the Import window, then the conversion.
  void importAudio();
  void showImport(const juce::Array<juce::File>& files);
  void startImport(std::vector<importer::FileInfo> files, const ui::ImportChoice& c);
  int emptyTrack(const std::vector<int>& taken);  // a shown track with no takes and no plugins, or -1
  std::unique_ptr<ui::ImportWindow> importWin_;
  std::unique_ptr<ui::DrumWindow> midiWin_;  // a MIDI track's window (one at a time)
  int midiWinTrack_ = -1;
  void showMidi(int m);
  void removeMidiTrack(int m);
  void updateMidiTargets();                  // which MIDI tracks hear the MIDI input
  uint32_t midiTargets_ = 0;
  int quietTicks_ = 0;  // tool updates in a row with silence (the tools slow down)
  double recordGrid() const;                 // the drum window's grid for recording (0: off)
  int drumBpb_ = -1;  // the time signature the drum patterns were laid out with
  juce::String sysError_;
  juce::Component::SafePointer<juce::Component> keysOn_;  // the window this listens to for shortcuts
  juce::uint32 snapHoldUntil_ = 0;
  double perfSum_ = 0, perfMax_ = 0; int perfN_ = 0, perfSkipped_ = 0;  // the main timer's cost (test hook "perf")  // test hook: the snapshot waits until then  // the last system audio error shown
  std::function<void()> onImportDone;  // test hook
 public:
  bool isInterestedInFileDrag(const juce::StringArray& files) override;
  void filesDropped(const juce::StringArray& files, int, int) override;
 private:
  void startExport(const exporter::Settings& s, const juce::File& mixFile, const juce::File& stemDir);
  std::unique_ptr<ui::ExportWindow> exportWin_;
  std::unique_ptr<exporter::Job> exportJob_;
  juce::File sessionFolder() const;
  juce::String sessionName() const;
  static juce::File projectsRoot();   // Documents/AirDAW
  static juce::File scratchFolder();  // Documents/AirDAW/Untitled (unsaved session)
  static std::unique_ptr<juce::PropertiesFile> makeProps(bool snapshot);

  const bool snapshotMode_;
  juce::AudioDeviceManager devices_;
  AudioBridge bridge_;
  std::unique_ptr<juce::PropertiesFile> props_ = makeProps(snapshotMode_);
  ui::AirLookAndFeel lnf_;
  ui::AppCtx ctx_{bridge_, devices_, *props_};
  AutomationRecorder autoRec_{ctx_};  // right-click a control > Record automation
  ui::PresetStore presets_{props_->getFile().getParentDirectory().getChildFile("presets")};

  ui::Deck deck_{ctx_};
  ui::Overview overview_{ctx_};
  ui::TakesBar takes_{ctx_};
  ui::InsertPanel inserts_{ctx_, presets_};
  ui::Mixer mixer_{ctx_};
  ui::ToolSet tools_{ctx_};   // reference-suite / Listen tools (before the dock, which shows some of them)
  ui::MeterDock dock_{ctx_, tools_};
  ui::ListenRow listenRow_{tools_};   // Listen mode: every tool that is not in the reference suite
  bool listen_ = false;
  void setListen(bool on);
  ui::DisplayPanel display_;
  ui::PluginsPanel pluginsPanel_{ctx_};
  void togglePluginsPanel();
  bool pluginsChecked_ = false;
  ui::Divider splitter_{false};  // between the mixer and the meter dock
  ui::Divider insSplit_{false};  // between the insert panel and the mixer (Listen mode: the master and the tools)
  int insHeight_ = 0;            // the insert panel's dragged height (0: as tall as it needs)
  bool lastDragIns_ = false;     // which divider moved last: it gets the room when the mixer folds away
  bool dividerDrag_ = false;     // a divider is being dragged right now
  bool mixerFolded_ = false;     // dragged until the mixer folded away
  int mixerMin_ = 380;           // the mixer's minimum: 380, or less after you dragged it smaller (down to 200)
  std::unique_ptr<ui::SettingsWindow> settings_;
  std::unique_ptr<PluginWindow> pluginWindow_;
  std::unique_ptr<ui::PluginInfoWindow> pluginInfo_;
  std::unique_ptr<ui::AnalysisHub> hub_;  // master analysis for the meters and tools, fed from the engine's master tap
  std::vector<float> tapBuf_;
  bool wasPlaying_ = false;
  bool snapshotFrozen_ = false;  // test hook: synthetic meter readings stay on screen
  std::unique_ptr<airdaw::LoudnessMeter> mixLoud_;  // the master strip's meter: always the mix (master tap)
  std::unique_ptr<airdaw::LoudnessMeter> refLoud_;  // the reference as it plays (reference tap), for the A/B levels
  bool wasRefPlaying_ = false;
  bool snapshotLevels_ = false;  // test hook: synthetic A/B levels stay on screen
  float mixIntegrated_ = -200.f;
  bool wasOnB_ = false;
  void resetMeters();
  void chooseReference();
  void decodeReference(const juce::File& f, bool quiet);
  int refGen_ = 0;  // newest reference decode (an older one finishing later is dropped)
  // Per-project app data (stored in the session's "app" object): reference track, plugin MIDI mappings.
  juce::var projectData() const;
  void setProjectValue(const juce::String& key, const juce::var& v);
  // Loads the project's own reference (or none). `adoptGlobal`: a project saved before references were per
  // project takes the last reference used app-wide.
  void restoreProjectReference(bool adoptGlobal);  // also restores which tracks were removed
  void removeTrack(int track);        // asks, then clearAndHideTrack
  void clearAndHideTrack(int track);
  void duplicateTrack(int track);     // a copy with its own copies of the take files, placed right after it
  void pumpAnalysis(airdaw::Engine& e);
  std::unique_ptr<juce::TooltipWindow> tooltips_;
  // MIDI Learn
  std::unique_ptr<ui::MidiControl> midi_;
  std::unique_ptr<ui::MidiLearnOverlay> learnOverlay_;
  std::unique_ptr<ui::MidiMappingsWindow> midiWindow_;
  void midiChanged();
  void showMidiMappings();

  int dockHeight_ = 439;
  int dockHeightIns_ = 150;  // the meter dock's height while the insert panel is open (0: what the panel leaves)
  bool dockShown_ = true;
  juce::File sessionFile_;  // empty = unsaved "Untitled"
  std::unique_ptr<airdaw::AutoSaver> autoSaver_;
  airdaw::Engine* autoEngine_ = nullptr;
  bool metroDefaulted_ = false;  // the remembered click settings went onto the first engine
  std::shared_ptr<juce::FileChooser> chooser_;
  bool recoveryChecked_ = false, audioRunning_ = false;
  // Slow computers: when the main timer and painting keep the UI thread over half busy, meters and the playhead
  // update 15 instead of 30 times a second (uiSlow_). Checked every 2 s.
  bool uiSlow_ = false, uiSlowLocked_ = false;
  int uiQuietChecks_ = 0;
  double uiCpu0_ = 0, uiWall0_ = 0;
  // Dropouts: counts already reported, when the user was last told.
  juce::uint32 lastOverloads_ = 0; int lastXruns_ = -1; double lastDropNote_ = -1e9;
  void checkLoad();
  bool autoOn_ = false; int autoId_ = 3, autoKeep_ = 10;  // autoKeep_: auto-saves kept per project
  juce::String lastAutoSave_, initError_, status_, notice_, deviceDesc_;
  // Cloud backup (Audio settings): each save / auto-save is copied into a synced folder (CloudBackup.h).
  CloudBackup cloud_;
  bool cloudOn_ = false, cloudPending_ = false;  // pending: asked for while recording, done when it stops
  juce::File cloudDir_;
  juce::String lastCloud_;
  void cloudBackup();
  void chooseCloudFolder();
  bool noticeWarn_ = false;
  juce::uint32 noticeUntil_ = 0, lastCallbacks_ = 0;
  double lastCallbackSeen_ = 0;
  double lastReconnect_ = 0, reconnectDelay_ = 5000.0;  // automatic reopen of the saved device after it dropped out
  bool reconnectStopped_ = false;
  std::unique_ptr<juce::FileLogger> log_;  // %APPDATA%/AirDAW/AirDAW.log: startup, devices, MIDI (diagnostics)
  bool reconnecting_ = false;
  int tick_ = 0;
  std::unique_ptr<juce::Component> testOverlay_;  // test hook (meter-info)
  JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MainComponent)
};

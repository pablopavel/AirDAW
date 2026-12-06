#include "MainComponent.h"
#include "ErrorLog.h"
#include "PluginCatalog.h"
#include "ui/FullScreen.h"
#include "Vst3Insert.h"
#include "ui/CategoryPicker.h"
#include "airdaw/render.h"
#include "airdaw/session.h"
#include <map>
#include <thread>

using ui::T;
// The Hit Record Meter is always the last master insert: it measures the master after every other effect.
static constexpr int kMeterSlot = airdaw::kMaxInserts - 1;
static constexpr int kFooterH = 26, kOverviewH = 100, kMixerMin = 380, kInsertsMin = 150, kDockMin = 150;
static constexpr int kMixerFold = 200;  // a mixer squeezed below this folds away (the panel being dragged takes the room)
static constexpr int kDivH = 14;        // a divider's height

// Recreates hosted plugins from session ids ("vst3:<path>"); Airwindows effects are built in.
static std::unique_ptr<airdaw::InsertProcessor> pluginFactory(const std::string& id, double sr, int maxBlock) {
  juce::String err;
  return Vst3Insert::fromSessionId(id, sr, maxBlock, err);
}

std::unique_ptr<juce::PropertiesFile> MainComponent::makeProps(bool snapshot) {
  juce::PropertiesFile::Options opt;
  // Test snapshots use their own settings file, so they can never change the user's settings.
  opt.applicationName = snapshot ? "AirDAW-snapshot" : "AirDAW"; opt.filenameSuffix = ".settings"; opt.osxLibrarySubFolder = "Application Support";
  opt.folderName = "AirDAW";
  if (snapshot) opt.getDefaultFile().deleteFile();  // every test run starts from the defaults
  return std::make_unique<juce::PropertiesFile>(opt);
}

MainComponent::MainComponent(bool snapshotMode) : snapshotMode_(snapshotMode) {
  if (!snapshotMode_) {  // diagnostics log, replaced at each launch
    const auto lf = props_->getFile().getParentDirectory().getChildFile("AirDAW.log");
    lf.deleteFile();
    log_ = std::make_unique<juce::FileLogger>(lf, "AirDAW started " + juce::Time::getCurrentTime().toString(true, true, true, true), 0);
    juce::Logger::setCurrentLogger(log_.get());
  }
  // Recorded takes are held in memory up to a quarter of the computer's memory (all projects, exports included);
  // past that they play straight from their files, so a big project does not run a small laptop out of memory.
  airdaw::Engine::setTakeMemoryBudget((int64_t)juce::SystemStats::getMemorySizeInMegabytes() * 1024 * 1024 / 4);
  const double startT = juce::Time::getMillisecondCounterHiRes();
  auto stamp = [startT](const juce::String& what) {
    juce::Logger::writeToLog(juce::String((int)(juce::Time::getMillisecondCounterHiRes() - startT)) + " ms  " + what);
  };
  // Airwindows library: the built-in copy or an installed newer build (before any effect exists).
  if (snapshotMode_) {  // test snapshots keep their own library folder; a build can be preset for a picture
    ui::pluginlib::setRoot(juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("airdaw-snapshot-plugins"));
    const auto b = juce::SystemStats::getEnvironmentVariable("AIRDAW_TEST_PLUGINS_ACTIVE", {});
    if (b.isNotEmpty()) props_->setValue("plugins.active", b);
  }
  pluginsPanel_.loadError = ui::pluginlib::activate(*props_);
  stamp("Airwindows library: " + ui::pluginlib::runningBuild() + (pluginsPanel_.loadError.isNotEmpty() ? " (" + pluginsPanel_.loadError + ")" : juce::String()));
  T().load(*props_);
  lnf_.refreshColours();
  juce::LookAndFeel::setDefaultLookAndFeel(&lnf_);
  juce::Desktop::getInstance().setGlobalScaleFactor(T().scalePct / 100.f);
  T().addChangeListener(this);
  tooltips_ = std::make_unique<juce::TooltipWindow>(this, 600);

  bridge_.setInsertFactory(pluginFactory);
  // Reopen the last audio device (e.g. ASIO) unless taking a test snapshot.
  std::unique_ptr<juce::XmlElement> saved = snapshotMode_ ? nullptr : props_->getXmlValue("audioDevice");
  stamp("opening audio device " + (saved ? saved->getStringAttribute("deviceType") + " \"" + saved->getStringAttribute("audioOutputDeviceName") + "\"" : juce::String("(default)")));
  // A new setup turns on every input and output the interface has (a saved one keeps its own choice).
  juce::String err = devices_.initialise(kMaxHardwareIns, kMaxHardwareOuts, saved.get(), true);
  bridge_.masterPair = props_->getIntValue("audio.masterPair", 0);
  // A driver that took this long to fail is stuck: retrying would freeze the window again (see updateDeviceStatus).
  if (devices_.getCurrentAudioDevice() == nullptr && juce::Time::getMillisecondCounterHiRes() - startT > 1500.0) reconnectStopped_ = true;
  stamp("audio device: " +(devices_.getCurrentAudioDevice() ? devices_.getCurrentAudioDevice()->getName() + " @ " + juce::String(devices_.getCurrentAudioDevice()->getCurrentSampleRate()) : juce::String("none")) + (err.isNotEmpty() ? " (" + err + ")" : juce::String()));
  if (err.isNotEmpty()) { juce::Logger::writeToLog("Audio init: " + err); initError_ = err; }
  devices_.addAudioCallback(&bridge_);
  devices_.addChangeListener(this);

  ctx_.note = [this](const juce::String& s) { note(s); };
  ctx_.requireAudio = [this](const char* w) { return requireAudio(w); };
  ctx_.showInserts = [this](int ch, int slot) {
    if (mixer_.full()) { mixer_.setFull(false); resized(); }  // the insert panel needs the normal view
    if (inserts_.isVisible() && inserts_.channel() == ch && slot < 0) { inserts_.close(); return; }
    inserts_.show(ch, slot);
  };
  ctx_.removeTrack = [this](int t) { removeTrack(t); };
  ctx_.closeTrack = [this](int id) {  // a strip's X
    auto* e = bridge_.engine(); if (!e) return;
    if (airdaw::isMidiId(id)) { removeMidiTrack(id - airdaw::kMidiBase); return; }
    if (id < 0 || id >= airdaw::kMaxTracks) return;
    if (mixer_.tracksVisible() <= 1) { note("The last track stays"); return; }
    if (e->numTakes(id) > 0) removeTrack(id);  // recorded audio: ask first
    else clearAndHideTrack(id);
  };
  ctx_.duplicateTrack = [this](int t) { duplicateTrack(t); };
  mixer_.onFullToggle = [this] { mixer_.setFull(!mixer_.full()); resized(); };
  ctx_.showMidi = [this](int m) { showMidi(m); };
  ctx_.openMidi = [this] { return midiWin_ ? midiWinTrack_ : -1; };
  ctx_.removeMidi = [this](int m) { removeMidiTrack(m); };
  mixer_.onMidiChanged = [this] { setProjectValue("midiTracks", mixer_.midiTracks()); };
  mixer_.onAddMidi = [this](int m) {  // a fresh MIDI track: a drum machine with the first kit, its window open
    auto* e = bridge_.engine(); if (!e) return;
    e->resetMidiTrack(m);
    for (int i = 0; i < airdaw::kDrumPads; ++i) e->pad(m, i).midiNote = airdaw::defaultDrumNote(i);
    airdaw::loadDrumKit(*e, m, airdaw::synthKits().front().name);
    note("Added " + juce::String(e->midiChannel(m).name) + ": a drum machine (switch it to an instrument in its window)");
    if (midiWinTrack_ != m) showMidi(m);
  };
  ctx_.undoStep = [this](bool redo) { undoStep(redo); };
  ctx_.save = [this](bool as) { saveSession(as); };
  ctx_.projectFolder = [this] { return sessionFolder(); };
  mixer_.onRemovedChanged = [this] { setProjectValue("removedTracks", mixer_.removedTracks()); };
  mixer_.onOrderChanged = [this] { setProjectValue("stripOrder", mixer_.stripOrder()); };
  ctx_.isCardOpen = [this](int ch, int slot) { return inserts_.isOpen(ch, slot); };
  ctx_.insertPanelChannel = [this] { return inserts_.isVisible() ? inserts_.channel() : -1; };
  ctx_.layoutChanged = [this] { resized(); };
  ctx_.openPluginWindow = [this](int ch, int slot) { openPluginWindow(ch, slot); };
  mixer_.master().onResetLoudness = [this] { resetMeters(); };
  tools_.onLayoutChanged = [this] { dock_.rebuildSuite(); listenRow_.rebuild(); resized(); };
  dock_.rebuildSuite();
  ctx_.resetPeaks = [this] { if (hub_) hub_->resetPeaks(); };
  ctx_.loadReference = [this] { chooseReference(); };
  deck_.onListen = [this] { setListen(!listen_); };
  addChildComponent(listenRow_);
  ctx_.showPluginInfo = [this](const juce::String& name) {
    closeMenus(MenuInfo);
    if (!pluginInfo_) pluginInfo_ = std::make_unique<ui::PluginInfoWindow>();
    pluginInfo_->show(name);
  };
  // Deferred: the move rebuilds the insert cards, one of which is still handling the drop.
  ctx_.moveInsert = [this](int ch, int from, int to) {
    if (midi_) midi_->insertMoved(ch, from, to);
    juce::Component::SafePointer<MainComponent> sp(this);
    juce::MessageManager::callAsync([sp, ch, from, to] { if (sp) sp->inserts_.moveInsert(ch, from, to); });
  };

  deck_.onTransport = [this](ui::TransportKeys::Key k) { transport(k); };
  deck_.onProject = [this] { showProjectMenu(); };
  deck_.onAudio = [this] { showAudioSettings(); };
  deck_.onDisplay = [this] { toggleDisplayPanel(); };
  deck_.onMeters = [this] {
    if (mixer_.full()) { mixer_.setFull(false); dockShown_ = true; }  // from Mixer full screen: back, with the meters
    else dockShown_ = !dockShown_;
    props_->setValue("dockShown", dockShown_); resized();
  };
  deck_.onFull = [] { ui::fullscreen::toggle(); };
  dock_.onLoadMeter = [this] { chooseMeterPlugin(); };
  dock_.setMeterSource([this]() -> ui::HitMeterAnalyzer* { return hub_ ? hub_->hitMeter() : nullptr; });
  inserts_.setVisible(false);
  // The divider drags from the height the dock has on screen. With the insert panel open the dock keeps a height of
  // its own, so it can be resized there too without changing its usual height.
  splitter_.current = [this] { return dock_.isVisible() ? dock_.getHeight() + 10 : inserts_.isVisible() ? dockHeightIns_ : dockHeight_; };
  splitter_.onDrag = [this](int h) {
    h = juce::jlimit(kDockMin, 1400, h);
    lastDragIns_ = false;
    if (inserts_.isVisible()) { dockHeightIns_ = h; props_->setValue("dockHeightIns", h); }
    else { dockHeight_ = h; props_->setValue("dockHeight", h); }
    resized();
  };
  splitter_.onDragState = [this](bool on) { dock_.setLiveResize(on); dividerDrag_ = on; };
  splitter_.setTooltip("Drag to resize the meter section (drag it up far enough and the mixer folds away)");
  // The insert panel's divider: dragging down makes the panel taller (it starts from its height on screen).
  insSplit_.current = [this] { return -inserts_.getHeight(); };
  insSplit_.onDrag = [this](int h) {
    insHeight_ = juce::jlimit(kInsertsMin, 2000, -h); lastDragIns_ = true;
    props_->setValue("insertsHeight", insHeight_);
    resized();
  };
  insSplit_.onDragState = [this](bool on) { dividerDrag_ = on; };
  insSplit_.onDoubleClick = [this] { insHeight_ = 0; props_->setValue("insertsHeight", 0); resized(); };
  insSplit_.setTooltip("Drag to resize the insert panel (drag it down far enough and the mixer folds away); double-click: as tall as it needs");
  addChildComponent(insSplit_);
  display_.setVisible(false);
  pluginsPanel_.setVisible(false);
  for (juce::Component* c : std::initializer_list<juce::Component*>{&deck_, &overview_, &inserts_, &mixer_, &splitter_, &dock_})
    addAndMakeVisible(c);
  addChildComponent(takes_);
  addChildComponent(display_);
  addChildComponent(pluginsPanel_);
  deck_.onPlugins = [this] { togglePluginsPanel(); };
  pluginsPanel_.onUpdateAvailable = [this](bool on) { deck_.setPluginsBadge(on); };
  pluginsPanel_.layoutChanged = [this] { resized(); };
  inserts_.setVisible(false);

  dockHeight_ = props_->getIntValue("dockHeight", 439);
  dockHeightIns_ = props_->getIntValue("dockHeightIns", 150);
  insHeight_ = props_->getIntValue("insertsHeight", 0);
  dockShown_ = props_->getBoolValue("dockShown", true);
  autoOn_ = props_->getBoolValue("autosaveOn", false);
  autoKeep_ = juce::jlimit(1, 999, props_->getIntValue("autosaveKeep", 10));
  const int secs[] = {0, 60, 120, 300, 600, 900, 1800};
  const int savedSec = props_->getIntValue("autosaveSec", 300);
  for (int i = 1; i <= 6; ++i) if (secs[i] == savedSec) autoId_ = i;
  cloudOn_ = !snapshotMode_ && props_->getBoolValue("cloud.on", false);
  cloudDir_ = juce::File(props_->getValue("cloud.dir"));
  lastCloud_ = cloudOn_ ? juce::String("No cloud copy yet this session") : juce::String("Cloud backup is off");
  autoRec_.onChanged = [this] { repaint(); };
  cloud_.onDone = [sp = juce::Component::SafePointer<MainComponent>(this)](bool ok, juce::String msg) {
    if (!sp) return;
    const auto when = juce::Time::getCurrentTime().toString(false, true);
    sp->lastCloud_ = ok ? "Last cloud copy " + when + ": " + msg : "CLOUD COPY FAILED " + when + ": " + msg;
    if (!ok) sp->note("Cloud backup failed: " + msg, true);
  };

  setWantsKeyboardFocus(true);
  addKeyListener(this);
  clickAway_.onDown = [this](const juce::MouseEvent& e) { clickedSomewhere(e); };
  // The Hit Record Meter belongs to the meter dock: it is not shown in the master chain, so it can not be removed there,
  // and chain presets leave it alone.
  inserts_.keepSlot = [this](int ch) { auto* e = bridge_.engine(); return ch == ui::kMasterId && e ? findMeter(*e) : -1; };
  ctx_.hiddenInsert = inserts_.keepSlot;
  clickAway_.onTouched = [this] { undoTouched_ = juce::Time::getMillisecondCounterHiRes(); };
  if (!snapshotMode_) juce::Desktop::getInstance().addGlobalMouseListener(&clickAway_);
  {  // MIDI Learn
    ui::MidiControl::Host h;
    h.engine = [this] { return bridge_.engine(); };
    h.root = [this] { return (juce::Component*)this; };
    h.press = [this](const juce::String& id) {
      static const char* keys[] = {"transport.rtz", "transport.play", "transport.stop", "transport.rec", "transport.loop", "transport.click"};
      for (int k = 0; k < 6; ++k) if (id == keys[k]) { transport((ui::TransportKeys::Key)k); return true; }
      if (id == "tap") { ctx_.tapTempo(); return true; }
      return false;
    };
    h.projectData = [this] { return projectData(); };
    h.setProjectValue = [this](const juce::String& k, const juce::var& v) { setProjectValue(k, v); };
    h.note = [this](const juce::String& s) { note(s); };
    h.changed = [this] { midiChanged(); };
    h.drumNote = [this](int note, float vel, int, juce::int64 pos) {  // the MIDI input on the target MIDI tracks: recorded here
      auto* e = bridge_.engine(); if (!e) return;
      const double grid = recordGrid();
      for (int m = 0; m < airdaw::kMidiTracks; ++m) {
        if (!(midiTargets_ & (1u << m))) continue;
        if (e->midiKind(m) == airdaw::kMidiInstrument) ui::recordMidiNote(*e, m, note, vel, pos, grid, 0);
        else if (vel > 0.f)
          for (int p = 0; p < airdaw::kDrumPads; ++p) if (e->pad(m, p).midiNote.load() == note) ui::recordDrumHit(*e, m, p, vel, pos, grid, 0);
        if (midiWin_ && midiWinTrack_ == m) midiWin_->content().midiEvent(note, vel);
      }
    };
    stamp("MIDI: opening controllers");
    midi_ = std::make_unique<ui::MidiControl>(devices_, *props_, std::move(h), !snapshotMode_);
    stamp("MIDI: ready");
    learnOverlay_ = std::make_unique<ui::MidiLearnOverlay>(*midi_, *this);
    addChildComponent(*learnOverlay_);
    learnOverlay_->onShowList = [this] { showMidiMappings(); };
    learnOverlay_->passThrough = [this] { return getLocalArea(&deck_.midiButton(), deck_.midiButton().getLocalBounds()); };
    deck_.onMidi = [this] { midi_->setLearning(!midi_->learning()); };
  }
  setSize(1600, 1000);
  startTimerHz(30);
  if (errlog::crashedLastTime() && !snapshotMode_) {
    juce::Component::SafePointer<MainComponent> sp(this);
    juce::Timer::callAfterDelay(1500, [sp] {
      if (!sp) return;
      juce::AlertWindow::showAsync(juce::MessageBoxOptions().withIconType(juce::MessageBoxIconType::WarningIcon)
          .withTitle("AirDAW closed unexpectedly").withMessage("AirDAW crashed the last time it ran. A report was written to the error log "
            "(Project > Error log). Sending that file to the developer helps get it fixed.")
          .withButton("Show the error log", 1).withButton("OK", 0),
          [](int r) { if (r == 1) errlog::file().revealToUser(); });
    });
  }
}

MainComponent::~MainComponent() {
  juce::Desktop::getInstance().removeGlobalMouseListener(&clickAway_);
  stopTimer();
  juce::Logger::writeToLog("AirDAW closing");
  T().removeChangeListener(this);
  devices_.removeChangeListener(this);
  pluginWindow_.reset();
  pluginInfo_.reset();
  exportWin_.reset(); exportJob_.reset();  // an export in progress stops; its window goes
  midiWin_.reset();
  importWin_.reset();
  if (auto* top = keysOn_.getComponent()) top->removeKeyListener(this);
  settings_.reset();
  dock_.setPlugin(nullptr);
  devices_.removeAudioCallback(&bridge_);
  if (!snapshotMode_) props_->saveIfNeeded();
  juce::LookAndFeel::setDefaultLookAndFeel(nullptr);
  juce::Logger::setCurrentLogger(nullptr);
}

// ---------------------------------------------------------------- look
void MainComponent::changeListenerCallback(juce::ChangeBroadcaster* src) {
  if (src == &T()) { applyTheme(); return; }
  // Remember the device setup (e.g. ASIO, 96 kHz, 64 samples), but only while a device is actually open: when the
  // interface drops out (a USB hiccup, another device plugged in) the setup goes empty, and saving that would make
  // every later launch start with no device.
  if (src == &devices_ && !snapshotMode_ && devices_.getCurrentAudioDevice() != nullptr) {
    if (auto xml = devices_.createStateXml()) { props_->setValue("audioDevice", xml.get()); props_->saveIfNeeded(); }
  }
}

void MainComponent::applyTheme() {
  lnf_.refreshColours();
  juce::Desktop::getInstance().setGlobalScaleFactor(T().scalePct / 100.f);
  if (!snapshotMode_) T().save(*props_);
  display_.syncFromTheme();
  sendLookAndFeelChange();
  resized(); deck_.resized(); mixer_.restyle();  // trim width, strip rows (Buttons option)
  if (!T().pixelShift) setTransform({});
  if (auto* top = getTopLevelComponent()) top->repaint();
  if (settings_) settings_->repaint();
}

void MainComponent::togglePluginsPanel() {
  if (!pluginsPanel_.isVisible()) closeMenus(MenuPlugins);
  pluginsPanel_.setVisible(!pluginsPanel_.isVisible());
  if (pluginsPanel_.isVisible() && display_.isVisible()) toggleDisplayPanel();
  if (pluginsPanel_.isVisible()) pluginsPanel_.toFront(false);
  deck_.setPluginsLit(pluginsPanel_.isVisible());
  resized();
}

void MainComponent::closeMenus(Menu keep) {
  if (keep != MenuDisplay && display_.isVisible()) toggleDisplayPanel();
  if (keep != MenuPlugins && pluginsPanel_.isVisible()) togglePluginsPanel();
  if (keep != MenuSettings && settings_ && settings_->isVisible()) settings_->setVisible(false);
  if (keep != MenuMidi && midiWindow_ && midiWindow_->isVisible()) midiWindow_->setVisible(false);
  if (keep != MenuInfo && pluginInfo_ && pluginInfo_->isVisible()) pluginInfo_->setVisible(false);
}

// A mouse press anywhere (all windows): one in the main window, outside an open panel, closes the menus. Presses in
// other windows (the menus' own windows, pop-up lists, a plugin's editor) are left alone; so are the keys that toggle
// a panel (they close it themselves).
void MainComponent::clickedSomewhere(const juce::MouseEvent& e) {
  auto* c = e.eventComponent;
  if (c == nullptr || c->getTopLevelComponent() != getTopLevelComponent()) return;
  auto inside = [c](juce::Component& p) { return c == &p || p.isParentOf(c); };
  if (display_.isVisible() && !inside(display_) && !inside(deck_.displayBtn)) toggleDisplayPanel();
  if (pluginsPanel_.isVisible() && !inside(pluginsPanel_) && !inside(deck_.pluginsButton())) togglePluginsPanel();
  closeMenus(display_.isVisible() ? MenuDisplay : pluginsPanel_.isVisible() ? MenuPlugins : MenuNone);
}

void MainComponent::toggleDisplayPanel() {
  if (!display_.isVisible()) closeMenus(MenuDisplay);
  display_.setVisible(!display_.isVisible());
  deck_.displayBtn.setToggleState(display_.isVisible(), juce::dontSendNotification);
  deck_.setPluginsLit(pluginsPanel_.isVisible());
  if (display_.isVisible()) { display_.syncFromTheme(); display_.toFront(false); }
  resized();
}

void MainComponent::showAudioSettings() {
  closeMenus(MenuSettings);
  if (!settings_) {
    settings_ = std::make_unique<ui::SettingsWindow>(ctx_, [this](ui::SettingsContent& c) {
      c.onAutoSave = [this](bool on, int id) { autoOn_ = on; autoId_ = juce::jlimit(1, 6, id); applyAutoSaveSettings();
                                                note(on ? "Auto-save on" : "Auto-save off"); };
      c.autoSaveState = [this] { return std::pair<bool, int>(autoOn_, autoId_); };
      c.onAutoKeep = [this](int n) { autoKeep_ = juce::jlimit(1, 999, n); applyAutoSaveSettings(); };
      c.autoKeep = [this] { return autoKeep_; };
      c.autoSaveInfo = [this] { return lastAutoSave_; };
      c.onCloud = [this](bool on) {
        if (on && !cloudDir_.isDirectory()) { chooseCloudFolder(); return; }  // turned on once a folder is picked
        cloudOn_ = on; props_->setValue("cloud.on", on); props_->saveIfNeeded();
        lastCloud_ = on ? juce::String("No cloud copy yet this session") : juce::String("Cloud backup is off");
        note(on ? "Cloud backup on" : "Cloud backup off");
        if (on) cloudBackup();
      };
      c.onCloudFolder = [this] { chooseCloudFolder(); };
      c.onCloudNow = [this] {
        if (!cloudDir_.isDirectory()) { chooseCloudFolder(); return; }
        const bool was = cloudOn_; cloudOn_ = true; cloudBackup(); cloudOn_ = was;
      };
      c.cloudState = [this] { return std::pair<bool, juce::String>(cloudOn_, cloudDir_.getFullPathName()); };
      c.cloudInfo = [this] { return cloud_.busy() ? juce::String("Copying to the cloud folder...") : lastCloud_; };
    });
  }
  settings_->setVisible(true);
  settings_->toFront(true);
}

// ---------------------------------------------------------------- layout & paint
void MainComponent::paint(juce::Graphics& g) {
  auto& t = T();
  auto r = getLocalBounds();
  g.fillAll(juce::Colours::black);
  const int trimW = t.trimW(), railH = t.railH();
  auto col = r.reduced(trimW, 0).withTrimmedBottom(railH);
  g.setColour(t.bg()); g.fillRect(col);
  // warm wash from the top centre (mockup #col background)
  g.setGradientFill(juce::ColourGradient(t.am().withAlpha(t.glowAlpha(0.16f)), (float)col.getCentreX(), (float)col.getY() - col.getHeight() * 0.1f,
                                         juce::Colours::transparentBlack, (float)col.getCentreX(), (float)col.getY() + col.getHeight() * 0.55f, true));
  g.fillRect(col);
  // side trim and bottom rail (Display > Side trim)
  t.drawTrim(g, r.withWidth(trimW), true, true);
  t.drawTrim(g, r.withLeft(r.getRight() - trimW), true, false);
  t.drawTrim(g, col.withY(col.getBottom()).withHeight(railH), false, false);
  if (t.screws) {  // mockup body.scr footer
    const float fy = (float)col.getBottom() - kFooterH / 2.f + 1.f;
    t.drawScrew(g, {(float)col.getX() + 9.f, fy}); t.drawScrew(g, {(float)col.getRight() - 9.f, fy});
  }
  // footer: device status (left, red when audio is not running) and the latest notice (right)
  auto foot = col.removeFromBottom(kFooterH);
  g.setColour(juce::Colours::black); g.fillRect(foot.removeFromTop(2));
  foot = foot.reduced(T().screws ? 22 : 16, 0);
  g.setFont(ui::Theme::spaced(ui::Theme::uiFont(11.5f), 0.08f));
  const bool showNote = juce::Time::getMillisecondCounter() < noticeUntil_;
  if (showNote) {
    g.setColour(noticeWarn_ ? juce::Colour(0xffff5050) : t.am());
    g.drawText(notice_, foot.removeFromRight(foot.getWidth() / 2), juce::Justification::centredRight, true);
  }
  g.setColour(audioRunning_ ? ui::Theme::dim() : juce::Colour(0xffff5050));
  g.drawText(status_, foot, juce::Justification::centredLeft, true);
}

void MainComponent::resized() {
  if (learnOverlay_) learnOverlay_->setBounds(getLocalBounds());
  auto r = getLocalBounds().reduced(T().trimW(), 0).withTrimmedBottom(T().railH() + kFooterH);
  deck_.setBounds(r.removeFromTop(deck_.preferredHeight(r.getWidth())));
  overview_.setBounds(r.removeFromTop(getHeight() >= 950 ? kOverviewH : 70));  // short windows: slimmer overview
  const bool mixFull = mixer_.full() && !listen_;  // Mixer full screen: the deck, the overview and the channels only
  takes_.setVisible(takes_.wanted() && !mixFull);
  if (takes_.isVisible()) takes_.setBounds(r.removeFromTop(ui::TakesBar::kHeight));
  if (display_.isVisible())
    display_.setBounds(r.getRight() - ui::DisplayPanel::kWidth - 16, deck_.getBottom() - 6, ui::DisplayPanel::kWidth,
                       juce::jmin(display_.preferredHeight(), getHeight() - deck_.getBottom() - 20));
  if (pluginsPanel_.isVisible())
    pluginsPanel_.setBounds(r.getRight() - ui::PluginsPanel::kWidth - 16, deck_.getBottom() - 6, ui::PluginsPanel::kWidth,
                            juce::jmin(pluginsPanel_.preferredHeight(), getHeight() - deck_.getBottom() - 20));
  r = r.reduced(12, 0);
  r.removeFromTop(10);
  // Insert panel (top), mixer, meter dock (bottom), with a divider between each. The panel and the dock have the
  // heights dragged there (the panel by default as tall as it needs, the dock its own height with and without the
  // panel); the mixer gets the rest, and folds away when that is under kMixerFold (the panel last dragged takes it).
  if (mixFull) {
    inserts_.setBounds({}); insSplit_.setVisible(false); dock_.setVisible(false); splitter_.setVisible(false); listenRow_.setVisible(false);
    mixer_.setVisible(true); mixer_.setBounds(r.withTrimmedBottom(10));
    deck_.metersBtn.setToggleState(false, juce::dontSendNotification);
    return;
  }
  const bool insOn = inserts_.isVisible(), dockOn = dockShown_ && !listen_;
  const int avail = r.getHeight() - 10;
  int ins = 0, dock = 0;
  if (listen_) {  // Listen mode: the panel over the master and the tools (they keep 330 px)
    if (insOn) ins = juce::jlimit(kInsertsMin, juce::jmax(kInsertsMin, avail - kDivH - 330), insHeight_ > 0 ? insHeight_ : inserts_.preferredHeight());
  } else {
    const int room = avail - (insOn ? kDivH : 0) - (dockOn ? kDivH : 0);
    if (dockOn) dock = juce::jmax(kDockMin, insOn ? (dockHeightIns_ > 0 ? dockHeightIns_ : 150) : dockHeight_);
    if (insOn) ins = insHeight_ > 0 ? insHeight_ : juce::jlimit(kInsertsMin, juce::jmax(kInsertsMin, room - dock - kMixerMin), inserts_.preferredHeight());
    // While a divider is dragged, the mixer may get smaller (that becomes its minimum, down to kMixerFold) or fold away;
    // otherwise (a smaller window, a panel opening) the panels give way so it keeps its minimum.
    if (dividerDrag_ && (insOn || dockOn)) {
      const int want = room - ins - dock;
      mixerFolded_ = want < kMixerFold;
      mixerMin_ = juce::jlimit(kMixerFold, kMixerMin, want);
    }
    if (!insOn && !dockOn) mixerFolded_ = false;
    const int keep = mixerFolded_ ? 0 : mixerMin_;
    if (ins + dock > room - keep) {  // too tall together: the one not being dragged gives way first
      int over = ins + dock - (room - keep);
      auto give = [&](int& h, int mn) { const int d = juce::jmin(over, juce::jmax(0, h - mn)); h -= d; over -= d; };
      if (lastDragIns_) { give(dock, kDockMin); give(ins, kInsertsMin); } else { give(ins, insOn ? kInsertsMin : 0); give(dock, kDockMin); }
      if (over > 0 && dockOn && room - ins < kMixerFold + kDockMin) dock = 0;  // a very short window: the dock goes
    }
    if (mixerFolded_) {  // the mixer folds away: the panel last dragged takes the room
      const int mixer = room - ins - dock;
      if (insOn && (lastDragIns_ || !dockOn)) ins += mixer; else if (dockOn) dock += mixer; else ins += mixer;
    }
  }
  insSplit_.setVisible(insOn);
  if (insOn) { inserts_.setBounds(r.removeFromTop(ins)); insSplit_.setBounds(r.removeFromTop(kDivH)); }
  listenRow_.setVisible(listen_);
  if (listen_) {  // Listen mode: big master left; reference suite top right; every other tool in a row below
    mixer_.setVisible(true); mixer_.setBounds(r.removeFromLeft(390)); r.removeFromLeft(12);
    listenRow_.setBounds(r.removeFromBottom(juce::jlimit(210, 300, r.getHeight() * 2 / 5)).withTrimmedBottom(10));
    r.removeFromBottom(10);
    dock_.setVisible(true); splitter_.setVisible(false); dock_.setBounds(r);
    deck_.metersBtn.setToggleState(true, juce::dontSendNotification);
    return;
  }
  if (dock > 0) {
    dock_.setVisible(true); splitter_.setVisible(true);
    dock_.setBounds(r.removeFromBottom(dock).withTrimmedBottom(10)); splitter_.setBounds(r.removeFromBottom(kDivH));
  } else { dock_.setVisible(false); splitter_.setVisible(false); }
  deck_.metersBtn.setToggleState(dockShown_, juce::dontSendNotification);
  mixer_.setVisible(r.getHeight() >= kMixerFold / 2);  // folded away: the dividers stay, drag one back to bring it out
  mixer_.setBounds(r);
}

// ---------------------------------------------------------------- transport & keys
void MainComponent::transport(ui::TransportKeys::Key k) {
  auto* e = bridge_.engine(); if (!e) return;
  auto& tr = e->transport();
  switch (k) {
    case ui::TransportKeys::Rtz: tr.seek(0); break;
    case ui::TransportKeys::Play:
      if (tr.playing.load() && !tr.recording.load()) { tr.stop(); break; }  // second press pauses
      if (requireAudio("Play")) tr.play();
      break;
    case ui::TransportKeys::Stop:
      if (!tr.playing.load()) { tr.seek(0); break; }  // stop while stopped returns to the start
      tr.stop(); e->flushRecording(); collectTakes();
      break;
    case ui::TransportKeys::Rec: {
      if (tr.recording.load()) { e->stopRecording(); break; }  // punch out, keep playing
      if (!requireAudio("Recording")) return;
      bool any = false;  // an armed MIDI track records what is played as notes
      for (int m = 0; m < airdaw::kMidiTracks; ++m) any |= mixer_.midiShown(m) && e->midiChannel(m).armed.load();
      for (int t = 0; t < airdaw::kMaxTracks; ++t) any |= e->track(t).armed.load();
      if (!any) { note("No track is armed: press R on a track first", true); return; }
      auto dir = sessionFolder().getChildFile("audio"); dir.createDirectory();
      e->startRecording(dir.getFullPathName().toStdString());
      break;
    }
    case ui::TransportKeys::Click:
      e->metronome().enabled = !e->metronome().enabled.load();
      if (e->metronome().enabled.load() && requireAudio("Metronome"))
        note("Metronome on: " + juce::String(e->metronome().bpm.load(), 1) + " BPM (tempo, beats and count-in: Project > Audio settings)");
      break;
    case ui::TransportKeys::Loop:
      if (tr.loopOut.load() <= tr.loopIn.load()) {  // no region yet: loop the whole song (4 bars when nothing is recorded)
        auto end = airdaw::songEnd(*e);
        const bool empty = end <= (juce::int64)(e->sampleRate() * 0.25);
        if (empty) end = (juce::int64)(e->sampleRate() * 60.0 / juce::jmax(20.f, e->metronome().bpm.load()) * 4 * juce::jmax(1, e->metronome().beatsPerBar.load()));
        if (!empty) {  // to the end of the bar the song ends in (the loop edges sit on bars)
          airdaw::TempoSection sec[airdaw::kMaxTempoChanges + 1];
          const int ns = airdaw::tempoSections(e->tempoMap(), e->metronome().bpm.load(), e->metronome().beatsPerBar.load(), e->sampleRate(), sec);
          end = (juce::int64)std::llround(airdaw::sampleAtBar(sec, ns, std::ceil(airdaw::barAtSample(sec, ns, (double)end) - 1e-9)));
        }
        tr.loopIn = 0; tr.loopOut = end; tr.loopOn = true;
        note(empty ? "Loop on: 4 bars from the start (drag the markers on the overview to move them)"
                   : "Loop on: the whole song (drag the markers on the overview to move them)");
        break;
      }
      tr.loopOn = !tr.loopOn.load();
      break;
    default: break;
  }
}

bool MainComponent::keyPressed(const juce::KeyPress& k, juce::Component*) {
  const auto m = k.getModifiers();
  if (m.isCommandDown() && k.getKeyCode() == 'Z') { undoStep(m.isShiftDown()); return true; }
  if (m.isCommandDown() && k.getKeyCode() == 'Y') { undoStep(true); return true; }
  undoTouched_ = juce::Time::getMillisecondCounterHiRes();  // any other key may edit something
  if (m.isCommandDown() && k.getKeyCode() == 'S') { saveSession(m.isShiftDown()); return true; }
  if (m.isCommandDown() && k.getKeyCode() == 'O') { openSession(); return true; }
  if (m.isCommandDown() && k.getKeyCode() == 'N') { newSession(); return true; }
  if (m.isCommandDown() && k.getKeyCode() == 'I') { importAudio(); return true; }
  if (m.isCommandDown() && k.getKeyCode() == 'E') { exportMix(); return true; }
  if (k == juce::KeyPress::spaceKey) {
    auto* e = bridge_.engine();
    transport(e && e->transport().playing.load() ? ui::TransportKeys::Stop : ui::TransportKeys::Play);
    return true;
  }
  if (k == juce::KeyPress::escapeKey) {
    if (ui::fullscreen::isOn()) { ui::fullscreen::set(false); return true; }  // leaves full screen straight away
    if (display_.isVisible()) { toggleDisplayPanel(); return true; }
    if (pluginsPanel_.isVisible()) { togglePluginsPanel(); return true; }
    if (inserts_.isVisible()) { inserts_.close(); return true; }
  }
  return false;
}

void MainComponent::showProjectMenu() {
  juce::PopupMenu m;
  m.addSectionHeader("Project: " + sessionName());
  m.addItem(20, "Undo   (Ctrl+Z)", !undo_.empty()); m.addItem(21, "Redo   (Ctrl+Y)", !redo_.empty());
  m.addSeparator();
  m.addItem(1, "New", true, false); m.addItem(2, juce::String(juce::CharPointer_UTF8("Open\xe2\x80\xa6")));
  m.addItem(3, "Save", true, false); m.addItem(4, juce::String(juce::CharPointer_UTF8("Save As\xe2\x80\xa6")));
  m.addSeparator();
  m.addItem(9, juce::String(juce::CharPointer_UTF8("Import audio\xe2\x80\xa6")) + "   (Ctrl+I)");
  m.addItem(8, juce::String(juce::CharPointer_UTF8("Export mix\xe2\x80\xa6")) + "   (Ctrl+E)");
  m.addSeparator();
  m.addItem(7, juce::String(juce::CharPointer_UTF8("Audio settings\xe2\x80\xa6")));
  m.addItem(5, juce::String(juce::CharPointer_UTF8("Load Hit Record Meter\xe2\x80\xa6")));
  m.addItem(6, "Show project folder", sessionFile_ != juce::File());
  m.addItem(10, juce::String(juce::CharPointer_UTF8("Error log\xe2\x80\xa6")));
  deck_.projectBtn.setToggleState(true, juce::dontSendNotification);  // lit while the menu is open
  m.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&deck_.projectBtn), [this](int r) {
    deck_.projectBtn.setToggleState(false, juce::dontSendNotification);
    switch (r) {
      case 1: newSession(); break; case 2: openSession(); break; case 3: saveSession(false); break; case 4: saveSession(true); break;
      case 20: undoStep(false); break; case 21: undoStep(true); break;
      case 5: chooseMeterPlugin(); break; case 6: sessionFolder().revealToUser(); break; case 7: showAudioSettings(); break; case 8: exportMix(); break; case 9: importAudio(); break;
      case 10: errlog::line("Error log opened from the Project menu"); errlog::file().revealToUser(); break;
      default: break;
    }
  });
}

// ---------------------------------------------------------------- status
void MainComponent::note(const juce::String& s, bool warn) {
  notice_ = s; noticeWarn_ = warn || s.startsWith("WARNING") || s.containsIgnoreCase("FAILED");
  if (noticeWarn_) errlog::line("Warning: " + s);
  noticeUntil_ = juce::Time::getMillisecondCounter() + 6000;
  repaint(0, getHeight() - T().railH() - kFooterH, getWidth(), kFooterH);
}

bool MainComponent::requireAudio(const char* what) {
  if (audioRunning_) return true;
  note(juce::String(what) + " needs a running audio device: see the status at the bottom left, or open Audio", true);
  return false;
}

void MainComponent::updateDeviceStatus() {
  auto* dev = devices_.getCurrentAudioDevice();
  const double now = juce::Time::getMillisecondCounterHiRes();
  const auto cb = bridge_.callbacks.load(std::memory_order_relaxed);
  if (cb != lastCallbacks_) { lastCallbacks_ = cb; lastCallbackSeen_ = now; }
  audioRunning_ = dev != nullptr && dev->isPlaying() && cb != 0 && now - lastCallbackSeen_ < 1000.0;
  {  // the device in the error log (each change) and in crash reports
    const auto desc = dev ? dev->getTypeName() + " / " + dev->getName() + ", " + juce::String((int)dev->getCurrentSampleRate()) + " Hz, buffer "
        + juce::String(dev->getCurrentBufferSizeSamples()) + (audioRunning_ ? "" : " (not running)") : juce::String("no audio device");
    if (desc != deviceDesc_) { deviceDesc_ = desc; errlog::line("Audio: " + desc); errlog::setContext("Audio", desc); }
  }
  ctx_.audioRunning = audioRunning_;
  // The saved device dropped out or failed to open: try it again, waiting longer each time (5 s, 10 s, 20 s ... 60 s).
  // Opening a driver blocks the window, so an attempt that takes more than ~1 s means the driver itself is stuck:
  // then AirDAW stops trying (the interface needs replugging / power-cycling) instead of freezing over and over.
  reconnecting_ = false;
  if (dev != nullptr) { reconnectDelay_ = 5000.0; reconnectStopped_ = false; }
  juce::String savedType, savedOut, savedIn;
  if (dev == nullptr && !snapshotMode_) {
    if (auto saved = props_->getXmlValue("audioDevice")) {
      savedType = saved->getStringAttribute("deviceType");
      savedOut = saved->getStringAttribute("audioOutputDeviceName"); savedIn = saved->getStringAttribute("audioInputDeviceName");
      if (savedType.isNotEmpty() && (savedOut.isNotEmpty() || savedIn.isNotEmpty()) && !reconnectStopped_) {
        reconnecting_ = true;
        if (lastReconnect_ == 0) lastReconnect_ = now;  // the startup attempt counts as the first one
        if (now - lastReconnect_ > reconnectDelay_) {
          const double t0 = juce::Time::getMillisecondCounterHiRes();
          devices_.setCurrentAudioDeviceType(savedType, true);
          auto setup = devices_.getAudioDeviceSetup();
          setup.outputDeviceName = savedOut; setup.inputDeviceName = savedIn;
          setup.sampleRate = saved->getDoubleAttribute("audioDeviceRate", setup.sampleRate);
          setup.bufferSize = saved->getIntAttribute("audioDeviceBufferSize", setup.bufferSize);
          setup.useDefaultInputChannels = setup.useDefaultOutputChannels = true;
          const auto err = devices_.setAudioDeviceSetup(setup, true);
          const double took = juce::Time::getMillisecondCounterHiRes() - t0;
          juce::Logger::writeToLog("Reconnect " + savedType + " \"" + savedOut + "\": " + (err.isEmpty() ? juce::String("ok") : err) +
                                   " (" + juce::String((int)took) + " ms)");
          lastReconnect_ = juce::Time::getMillisecondCounterHiRes();
          reconnectDelay_ = juce::jmin(60000.0, reconnectDelay_ * 2.0);
          if (err.isEmpty() && devices_.getCurrentAudioDevice()) {
            note("Audio device reconnected: " + (savedOut.isNotEmpty() ? savedOut : savedIn));
            dev = devices_.getCurrentAudioDevice(); reconnecting_ = false;
          } else if (took > 1000.0) { reconnectStopped_ = true; reconnecting_ = false; }
        }
      }
    }
  }
  juce::String text;
  if (dev == nullptr && reconnecting_) {
    text = "AUDIO DEVICE NOT AVAILABLE: " + savedType + " \"" + savedOut + "\". Trying again in a moment (check the interface's USB cable and power).";
  } else if (dev == nullptr && reconnectStopped_) {
    text = "AUDIO DEVICE NOT ANSWERING: " + savedType + " \"" + savedOut + "\" is stuck. Unplug the interface (or switch it off) for 10 seconds, "
           "plug it back in, then choose it under Audio.";
  } else if (dev == nullptr) {
    auto setup = devices_.getAudioDeviceSetup();
    auto name = setup.outputDeviceName.isNotEmpty() ? setup.outputDeviceName : setup.inputDeviceName;
    text = "AUDIO DEVICE FAILED TO OPEN: " + devices_.getCurrentAudioDeviceType() + (name.isNotEmpty() ? " \"" + name + "\"" : juce::String()) +
           (initError_.isNotEmpty() ? " (" + initError_ + ")" : juce::String()) +
           ". No sound, no recording. Close other audio apps, replug the interface, or choose another device under Audio.";
  } else if (!audioRunning_) {
    text = "AUDIO DEVICE NOT RUNNING: " + dev->getTypeName() + " \"" + dev->getName() + "\" is open but not delivering audio. "
           "Close other audio apps, replug the interface, or try another buffer size under Audio.";
  } else {
    text = dev->getTypeName() + juce::String(juce::CharPointer_UTF8(" \xc2\xb7 ")) + dev->getName();
  }
  if (text != status_) { status_ = text; repaint(0, getHeight() - T().railH() - kFooterH, getWidth(), kFooterH); }
}

// ---------------------------------------------------------------- projects
juce::File MainComponent::sessionFolder() const {
  if (sessionFile_ != juce::File()) return sessionFile_.getParentDirectory();
  return scratchFolder();  // unsaved session: takes and auto-saves go here until Save As makes a project folder
}
juce::String MainComponent::sessionName() const {
  return sessionFile_ != juce::File() ? sessionFile_.getFileNameWithoutExtension() : juce::String("Untitled");
}
juce::File MainComponent::projectsRoot() {
  return juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("AirDAW");
}
juce::File MainComponent::scratchFolder() { return projectsRoot().getChildFile("Untitled"); }

void MainComponent::setSessionFile(const juce::File& f) {
  sessionFile_ = f;
  if (autoSaver_) autoSaver_->setLocation(sessionFolder().getChildFile("autosave").getFullPathName().toStdString(), sessionName().toStdString());
  if (auto* top = getTopLevelComponent()) top->setName("AirDAW - " + sessionName());
  lastAutoSave_ = autoOn_ ? "No auto-save yet for " + sessionName() : juce::String("Auto-save is off");
  ctx_.notes.load(sessionFolder().getChildFile("listening-notes.json"));  // listening notes live beside the project
}

void MainComponent::midiChanged() {
  const bool on = midi_ && midi_->learning();
  deck_.setMidiState(on, on && midi_->armed().isNotEmpty());
  if (learnOverlay_ && on != learnOverlay_->isVisible()) {
    learnOverlay_->setBounds(getLocalBounds());
    learnOverlay_->setVisible(on);
    if (on) { learnOverlay_->toFront(false); learnOverlay_->start(); } else learnOverlay_->stop();
  }
  if (learnOverlay_ && on) learnOverlay_->repaint();
  if (midiWindow_ && midiWindow_->isVisible()) midiWindow_->rebuild();
}

void MainComponent::showMidiMappings() {
  if (!midi_) return;
  closeMenus(MenuMidi);
  if (!midiWindow_) midiWindow_ = std::make_unique<ui::MidiMappingsWindow>(*midi_);
  midiWindow_->rebuild();
  midiWindow_->setVisible(true);
  midiWindow_->toFront(true);
}

void MainComponent::setListen(bool on) {
  listen_ = on;
  tools_.setListenView(on); dock_.setListenView(on);  // each view keeps its own tool and meter widths
  mixer_.setListenMode(on);
  deck_.setListenLit(on);
  listenRow_.rebuild();
  dock_.rebuildSuite();
  resized();
}

void MainComponent::applyAutoSaveSettings() {
  const int secs[] = {0, 60, 120, 300, 600, 900, 1800};
  airdaw::AutoSaveSettings s;
  s.enabled = autoOn_; s.intervalSec = secs[juce::jlimit(1, 6, autoId_)]; s.keep = autoKeep_;
  if (autoSaver_) autoSaver_->configure(s);
  if (!s.enabled) lastAutoSave_ = "Auto-save is off";
  else if (!lastAutoSave_.startsWith("Last auto-save")) lastAutoSave_ = "No auto-save yet for " + sessionName() + " (first one after the interval)";
  if (!snapshotMode_) { props_->setValue("autosaveOn", s.enabled); props_->setValue("autosaveSec", s.intervalSec); props_->setValue("autosaveKeep", s.keep); props_->saveIfNeeded(); }
}

// ---------------------------------------------------------------- cloud backup
void MainComponent::cloudBackup() {
  if (snapshotMode_ || !cloudOn_) return;
  auto* e = bridge_.engine();
  if (e && (e->transport().recording.load() || e->transport().countingIn())) { cloudPending_ = true; return; }  // never during a take
  cloudPending_ = false;
  cloud_.request(sessionFolder(), cloudDir_);
}

void MainComponent::chooseCloudFolder() {
  const auto start = cloudDir_.isDirectory() ? cloudDir_ : CloudBackup::suggestedRoot();
  chooser_ = std::make_shared<juce::FileChooser>("Cloud backup: choose your synced folder (for Google Drive: My Drive)", start);
  chooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories, [this](const juce::FileChooser& c) {
    const auto d = c.getResult();
    if (d == juce::File() || !d.isDirectory()) return;
    cloudDir_ = d; cloudOn_ = true;
    props_->setValue("cloud.dir", d.getFullPathName()); props_->setValue("cloud.on", true); props_->saveIfNeeded();
    note("Cloud backup on: saves are copied to " + d.getChildFile("AirDAW").getFullPathName());
    cloudBackup();
  });
}

void MainComponent::newSession() {
  juce::AlertWindow::showAsync(juce::MessageBoxOptions().withIconType(juce::MessageBoxIconType::QuestionIcon)
      .withTitle("New project").withMessage("Discard the current mixer state and start a new project?")
      .withButton("New project", 1).withButton("Cancel", 0),
      [this](int r) {
        if (r != 1) return;
        auto* e = bridge_.engine(); if (!e) return;
        e->transport().stop();
        airdaw::Engine blank(e->sampleRate(), e->maxBlock());
        auto tmp = (juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("airdaw_blank.airdaw")).getFullPathName().toStdString();
        airdaw::saveSession(blank, tmp); airdaw::loadSession(*e, tmp);
        autoRec_.disarmAll();
        ui::AppCtx::applyMetronomeDefaults(*e, *props_);  // your usual click, not the factory one
        undoReset();
        inserts_.close(); ctx_.viewTrack = -1; resetMeters();
        setSessionFile({}); markSaved(); note("New project");
        restoreProjectReference(false);
        if (midi_) midi_->loadProjectMappings();
      });
}

std::set<std::string> MainComponent::takePaths() {
  std::set<std::string> s;
  if (auto* e = bridge_.engine())
    for (int t = 0; t < airdaw::kMaxTracks; ++t)
      for (int i = 0; i < e->numTakes(t); ++i)
        if (const auto* k = e->takeAt(t, i); k && !k->path.empty()) s.insert(k->path);
  return s;
}

std::vector<uint64_t> MainComponent::midiPrints() {
  std::vector<uint64_t> v;
  auto* e = bridge_.engine(); if (!e) return v;
  for (int m = 0; m < airdaw::kMidiTracks; ++m) {
    uint64_t h = 1469598103934665603ull;  // FNV-1a over the notes
    auto mix = [&h](const void* p, size_t n) { auto* b = (const unsigned char*)p; for (size_t i = 0; i < n; ++i) { h ^= b[i]; h *= 1099511628211ull; } };
    auto notes = [&](const std::vector<airdaw::DrumNote>& ns) {
      const size_t n = ns.size(); mix(&n, sizeof n);
      for (const auto& x : ns) {  // rounded: a device change rebuilds the engine through a saved copy
        const int64_t q[4] = {std::llround(x.beat * 1e6), std::llround(x.len * 1e6), x.pad, std::llround(x.vel * 1e4)};
        mix(q, sizeof q);
      }
    };
    const auto& song = e->drumSong(m);
    mix(&song.mode, sizeof song.mode);
    notes(song.timeline);
    for (const auto& p : song.patterns) { mix(&p.bars, sizeof p.bars); notes(p.notes); }
    for (const auto& pl : song.placements) { mix(&pl.bar, sizeof pl.bar); mix(&pl.pattern, sizeof pl.pattern); }
    v.push_back(h);
  }
  return v;
}

// The project's state for "unsaved changes": the undo snapshot without the Hit Record Meter's own stored state (its
// display size, which changes whenever the meter dock is laid out: not a change to the project).
std::string MainComponent::projectState(airdaw::Engine& e) {
  auto s = airdaw::undoState(e);
  const int ms = findMeter(e);
  if (ms < 0) return s;
  auto v = juce::JSON::parse(juce::String::fromUTF8(s.data(), (int)s.size()));
  if (auto* chans = v["channels"].getArray())
    for (auto& ch : *chans)
      if ((int)ch["id"] == ui::kMasterId)
        if (auto* ins = ch["inserts"].getArray())
          for (auto& f : *ins)
            if ((int)f["slot"] == ms)
              if (auto* o = f.getDynamicObject()) o->removeProperty("state");
  return juce::JSON::toString(v, true).toStdString();
}

void MainComponent::markSaved() {
  savedTakes_ = takePaths(); savedMidi_ = midiPrints();
  if (auto* e = bridge_.engine()) savedState_ = projectState(*e);
}

bool MainComponent::unsaved() {
  auto* e = bridge_.engine(); if (!e) return false;
  return projectState(*e) != savedState_;
}

void MainComponent::requestQuit(std::function<void()> quit) {
  auto* e = bridge_.engine();
  if ((snapshotMode_ && !askInSnapshot_) || !e) { quit(); return; }
  askToSave("closing", std::move(quit));
}

void MainComponent::askToSave(const juce::String& action, std::function<void()> go) {
  auto* e = bridge_.engine();
  if (!e) { go(); return; }
  if (quitAsked_) return;  // already asking
  if (e->transport().recording.load() || e->transport().countingIn()) {
    // Stop the take so its file is finished and it joins the session, then ask (the writer needs a moment).
    e->transport().stop();
    note("Recording stopped");
    quitAsked_ = true;
    juce::Timer::callAfterDelay(900, [this, action, go] { quitAsked_ = false; askToSave(action, go); });
    return;
  }
  collectTakes();
  int fresh = 0, midi = 0;
  for (const auto& p : takePaths()) if (!savedTakes_.count(p)) ++fresh;
  const auto prints = midiPrints();
  for (size_t m = 0; m < prints.size(); ++m) if (m >= savedMidi_.size() || prints[m] != savedMidi_[m]) ++midi;
  if (fresh == 0 && midi == 0 && !unsaved()) { go(); return; }
  const bool never = sessionFile_ == juce::File();
  juce::String what;
  if (fresh) what << fresh << (fresh == 1 ? " recorded take" : " recorded takes");
  if (fresh && midi) what << " and ";
  if (midi) what << "MIDI notes on " << midi << (midi == 1 ? " MIDI track" : " MIDI tracks");
  const juce::String msg = never
      ? (what.isEmpty() ? juce::String("This project has never been saved.")
                        : "This project has never been saved and has " + what + ".")
        + "\n\nSave it before " + action + "? Otherwise the project is lost" + juce::String(fresh ? " (recorded audio is left in the Untitled scratch folder)." : ".")
      : (what.isEmpty() ? sessionName() + " has changes that are not saved."
                        : sessionName() + " has " + what + " that are not in the saved project yet.")
        + "\n\nSave before " + action + "?";
  quitAsked_ = true;
  const bool closing = action == "closing";
  juce::AlertWindow::showAsync(juce::MessageBoxOptions().withIconType(juce::MessageBoxIconType::WarningIcon)
      .withTitle(fresh ? "Unsaved audio" : midi ? "Unsaved MIDI" : "Unsaved changes").withMessage(msg)
      .withButton(never ? "Save as..." : "Save", 1).withButton(closing ? "Quit without saving" : "Don't save", 2).withButton("Cancel", 0),
      [this, go](int r) {
        quitAsked_ = false;
        if (r == 1) saveSession(false, go);
        else if (r == 2) go();
      });
}

void MainComponent::saveSession(bool saveAs, std::function<void()> then) {
  auto* e = bridge_.engine(); if (!e) return;
  if (!saveAs && sessionFile_ != juce::File()) {
    auto r = airdaw::saveSession(*e, sessionFile_.getFullPathName().toStdString());
    if (r.ok) { note("Saved " + sessionFile_.getFileName()); markSaved(); cloudBackup(); if (then) then(); }
    else note("SAVE FAILED: " + r.error);
    return;
  }
  if (e->transport().recording.load() || e->transport().countingIn()) { note("Stop recording before Save As (it moves take files)", true); return; }
  auto root = projectsRoot(); root.createDirectory();
  const auto suggested = sessionFile_ == juce::File() ? juce::String("My Song") : sessionName() + " copy";
  chooser_ = std::make_shared<juce::FileChooser>("Save project as (AirDAW creates a folder with this name)",
                                                 root.getChildFile(suggested + ".airdaw"), "*.airdaw");
  chooser_->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles,
      [this, then](const juce::FileChooser& c) {
        auto f = c.getResult();
        if (f != juce::File() && saveProjectAs(f.withFileExtension("airdaw")) && then) then();
      });
}

// Every project is a folder:  <Name>/<Name>.airdaw,  <Name>/audio/ (takes),  <Name>/autosave/.
// Takes the session uses are brought into <Name>/audio: moved out of the Untitled scratch folder
// (they belong to this unsaved session), copied from anywhere else (another project still needs them).
bool MainComponent::saveProjectAs(const juce::File& chosen) {
  auto* e = bridge_.engine(); if (!e) return false;  // fetched now: the engine may have been rebuilt while the dialog was open
  if (e->transport().recording.load() || e->transport().countingIn()) { note("Stop recording before Save As", true); return false; }
  const auto name = chosen.getFileNameWithoutExtension();
  auto dir = chosen.getParentDirectory();
  if (dir.getFileName() != name) dir = dir.getChildFile(name);  // user picked the parent folder: create the project folder
  const auto file = dir.getChildFile(name + ".airdaw");
  if (file.existsAsFile() && file != sessionFile_) { note("A project called \"" + name + "\" already exists there: choose another name", true); return false; }
  auto audio = dir.getChildFile("audio");
  if (!audio.createDirectory()) { note("SAVE FAILED: cannot create " + audio.getFullPathName()); return false; }

  const bool fromScratch = sessionFile_ == juce::File();
  int moved = 0, copied = 0, failed = 0;
  std::map<juce::String, juce::String> relocated;  // old path -> new path (a file is only moved once)
  for (int t = 0; t < airdaw::kMaxTracks; ++t)
    for (int i = 0; i < e->numTakes(t); ++i) {
      const juce::File src(juce::String(e->takeAt(t, i)->path));
      if (src.isAChildOf(audio)) continue;
      auto it = relocated.find(src.getFullPathName());
      if (it == relocated.end()) {
        if (!src.existsAsFile()) { ++failed; continue; }
        auto dst = audio.getChildFile(src.getFileName());
        if (dst.exists()) dst = dst.getNonexistentSibling(false);
        const bool move = fromScratch && src.isAChildOf(scratchFolder());
        // A move to another drive copies then deletes; if the delete fails (e.g. the file is in use), keep the copy.
        if (!(move ? (src.moveFileTo(dst) || src.copyFileTo(dst)) : src.copyFileTo(dst))) { ++failed; continue; }
        ++(move ? moved : copied);
        it = relocated.emplace(src.getFullPathName(), dst.getFullPathName()).first;
      }
      e->setTakePath(t, i, it->second.toStdString());
    }

  {  // drum pads playing files: into <project>/drums
    auto drums = dir.getChildFile("drums");
    for (int pi = 0; pi < airdaw::kDrumPads * airdaw::kMidiTracks; ++pi) {
      const int m = pi / airdaw::kDrumPads, i = pi % airdaw::kDrumPads;
      auto& p = e->pad(m, i);
      const juce::String srcPath(p.source);
      if (srcPath.isEmpty() || srcPath.startsWith("synth:")) continue;
      const juce::File src(srcPath);
      if (src.isAChildOf(drums)) continue;
      auto it = relocated.find(src.getFullPathName());
      if (it == relocated.end()) {
        if (!src.existsAsFile() || !drums.createDirectory()) { ++failed; continue; }
        auto dst = drums.getChildFile(src.getFileName());
        if (dst.exists()) dst = dst.getNonexistentSibling(false);
        const bool move = fromScratch && src.isAChildOf(scratchFolder());
        if (!(move ? src.moveFileTo(dst) : src.copyFileTo(dst))) { ++failed; continue; }
        it = relocated.emplace(src.getFullPathName(), dst.getFullPathName()).first;
      }
      e->setPadSound(m, i, it->second.toStdString(), p.name);
    }
  }
  auto r = airdaw::saveSession(*e, file.getFullPathName().toStdString());
  if (!r.ok) { note("SAVE FAILED: " + r.error); return false; }
  if (fromScratch) {  // this session's crash copies follow it, so they never prompt for recovery in Untitled again
    auto oldAuto = scratchFolder().getChildFile("autosave"), newAuto = dir.getChildFile("autosave");
    for (auto& a : oldAuto.findChildFiles(juce::File::findFiles, false, "Untitled_autosave_*.airdaw"))
      if (newAuto.createDirectory()) a.moveFileTo(newAuto.getChildFile(a.getFileName()));
  }
  const auto oldNotes = ctx_.notes;  // listening notes travel with the project
  setSessionFile(file);
  if (ctx_.notes.items.empty() && !oldNotes.items.empty()) {
    ctx_.notes.items = oldNotes.items; ctx_.notes.save();
    if (fromScratch) oldNotes.file.deleteFile();
  }
  juce::String msg = "Saved project " + name;
  if (moved) msg << ", moved " << moved << " take(s) into its audio folder";
  if (copied) msg << ", copied " << copied << " take(s) into its audio folder";
  if (failed) msg << ". WARNING: " << failed << " take file(s) missing or could not be copied";
  note(msg, failed > 0);
  markSaved();
  cloudBackup();
  return failed == 0;  // missing takes: stay open so the warning is seen
}

void MainComponent::openSession() {
  chooser_ = std::make_shared<juce::FileChooser>("Open project", sessionFile_ == juce::File() ? projectsRoot() : sessionFolder().getParentDirectory(), "*.airdaw");
  chooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
      [this](const juce::FileChooser& c) {
        auto f = c.getResult();
        if (f != juce::File()) askToSave("opening " + f.getFileNameWithoutExtension(), [this, f] { openSessionFile(f); });
      });
}

void MainComponent::openSessionFile(const juce::File& f) {
  auto* e = bridge_.engine(); if (!e) return;
  auto r = airdaw::loadSession(*e, f.getFullPathName().toStdString());
  if (!r.ok) { note("OPEN FAILED: " + r.error); return; }
  autoRec_.disarmAll();
  inserts_.close(); ctx_.viewTrack = -1; resetMeters();
  setSessionFile(f);
  markSaved();
  restoreProjectReference(true);
  if (midi_) midi_->loadProjectMappings();
  undoReset();
  note(r.warnings.empty() ? "Opened " + f.getFileName() : "Opened with " + juce::String((int)r.warnings.size()) + " warning(s): " + r.warnings[0],
       !r.warnings.empty());
}

void MainComponent::checkRecovery() {
  // If an auto-save is newer than the session file (crash/power loss), offer to restore it.
  auto dir = sessionFolder().getChildFile("autosave").getFullPathName().toStdString();
  auto latest = airdaw::AutoSaver::latestAutosave(dir, sessionName().toStdString());
  if (latest.empty()) return;
  juce::File lf(latest);
  if (sessionFile_ != juce::File() && sessionFile_.getLastModificationTime() >= lf.getLastModificationTime()) return;
  juce::AlertWindow::showAsync(juce::MessageBoxOptions().withIconType(juce::MessageBoxIconType::QuestionIcon)
      .withTitle("Recover auto-save?")
      .withMessage("An auto-saved copy from " + lf.getLastModificationTime().toString(true, true) + " is newer than your last save. Restore it?")
      .withButton("Restore", 1).withButton("Ignore", 0),
      [this, lf](int r) {
        if (r != 1) return;
        if (auto* e = bridge_.engine()) {
          auto res = airdaw::loadSession(*e, lf.getFullPathName().toStdString());
          note(res.ok ? "Recovered auto-save" : "RECOVERY FAILED: " + res.error);
          if (res.ok) { autoRec_.disarmAll(); restoreProjectReference(true); if (midi_) midi_->loadProjectMappings(); undoReset(); }
        }
      });
}

void MainComponent::collectTakes() {
  auto* e = bridge_.engine(); if (!e) return;
  for (auto& t : e->pollFinishedTakes()) {
    int idx = e->addTake(t.track, t.path, t.start);
    if (idx < 0) note("Take on track " + juce::String(t.track + 1) + " could not be loaded" + (e->takeError().empty() ? juce::String()
                      : " (" + juce::String(e->takeError()) + ")") + ": its file is kept at " + juce::String::fromUTF8(t.path.c_str()), true);
    if (idx >= 0) {
      // A loop or punch pass recorded over a longer take is comped into its region, so the rest of the song keeps
      // playing; otherwise (first take, or a pass over a take of the same span) it becomes the track's take.
      const auto* tk = e->takeAt(t.track, idx);
      const auto* base = e->track(t.track).take.load();
      const juce::int64 a = tk->start, z = tk->start + (juce::int64)tk->l.size();
      const bool longerBase = base && (base->start < a - 1 || base->start + (juce::int64)base->l.size() > z + 1);
      if (longerBase) e->setCompSection(t.track, a, z, tk); else e->setActiveTake(t.track, idx);
    }
    if (t.droppedFrames) note("WARNING: disk fell behind, " + juce::String((int)t.droppedFrames) + " frames dropped on track " + juce::String(t.track + 1));
  }
  for (auto& err : e->pollRecordingErrors()) note("RECORDING FAILED: " + juce::String::fromUTF8(err.c_str()) + " - the take was not saved", true);
}

// ---------------------------------------------------------------- drum machine
void setOwnerWindow(void* child, void* owner);  // Platform.cpp
double cpuMsThisThread();                        // Platform.cpp
double cpuMsProcess();

// Every 2 s: how busy the UI thread is (slows the meters on a slow computer) and whether the audio dropped out.
void MainComponent::checkLoad() {
  const double cpu = cpuMsThisThread(), wall = juce::Time::getMillisecondCounterHiRes();
  if (uiWall0_ > 0 && wall > uiWall0_ && !uiSlowLocked_) {
    const double load = (cpu - uiCpu0_) / (wall - uiWall0_);
    if (!uiSlow_ && load > 0.5) {
      uiSlow_ = true; uiQuietChecks_ = 0;
      errlog::line("Display: the user interface keeps " + juce::String(juce::roundToInt(load * 100)) + "% of a core busy: meters now update 15 times a second");
    } else if (uiSlow_) {
      uiQuietChecks_ = load < 0.2 ? uiQuietChecks_ + 1 : 0;
      if (uiQuietChecks_ >= 5) { uiSlow_ = false; errlog::line("Display: back to 30 updates a second"); }
    }
  }
  uiCpu0_ = cpu; uiWall0_ = wall;

  auto* dev = devices_.getCurrentAudioDevice();
  const auto ov = bridge_.overloads.load(std::memory_order_relaxed);
  const int xr = dev ? dev->getXRunCount() : -1;
  const bool settled = audioRunning_ && wall - bridge_.startedAtMs.load() > 3000.0;  // starting up is not counted
  const int drops = settled ? (int)(ov - lastOverloads_) + (xr >= 0 && lastXruns_ >= 0 ? juce::jmax(0, xr - lastXruns_) : 0) : 0;
  lastOverloads_ = ov; lastXruns_ = xr;
  if (drops > 0 && dev) {
    const juce::String what = "Audio dropouts (" + juce::String(drops) + " in 2 s): the computer could not keep up at a buffer of "
        + juce::String(dev->getCurrentBufferSizeSamples()) + " samples. A larger buffer (Project > Audio settings) gives it more time.";
    if (wall - lastDropNote_ > 60000.0) { lastDropNote_ = wall; note(what, true); }  // logged by note()
    else errlog::line(what);
  }
}

double MainComponent::recordGrid() const {
  if (!props_->getBoolValue("drums.inputQuantise", true)) return 0.0;
  static const double g[6] = {1.0, 0.5, 0.25, 0.125, 1.0 / 3.0, 1.0 / 6.0};
  return g[juce::jlimit(1, 6, props_->getIntValue("drums.grid", 3)) - 1];
}

// The MIDI input goes to the armed MIDI tracks; with none armed, to the one whose window is open, else the first shown.
void MainComponent::updateMidiTargets() {
  auto* e = bridge_.engine(); if (!e) return;
  uint32_t mask = 0;
  for (int m = 0; m < airdaw::kMidiTracks; ++m) if (mixer_.midiShown(m) && e->midiChannel(m).armed.load()) mask |= 1u << m;
  if (!mask && midiWin_ && midiWinTrack_ >= 0) mask = 1u << midiWinTrack_;
  if (!mask) for (int m = 0; m < airdaw::kMidiTracks; ++m) if (mixer_.midiShown(m)) { mask = 1u << m; break; }
  if (mask != midiTargets_) { midiTargets_ = mask; e->setMidiTargets(mask); }
}

void MainComponent::removeMidiTrack(int m) {
  auto* e = bridge_.engine(); if (!e || m < 0 || m >= airdaw::kMidiTracks) return;
  const juce::String name(e->midiChannel(m).name);
  auto clear = [this, m, name] {
    auto* en = bridge_.engine(); if (!en) return;
    if (midiWin_ && midiWinTrack_ == m) { midiWin_.reset(); midiWinTrack_ = -1; }
    if (inserts_.isVisible() && inserts_.channel() == airdaw::kMidiBase + m) inserts_.close();
    en->resetMidiTrack(m);
    mixer_.hideMidi(m);
    note("Removed " + name + " (Ctrl+Z brings it back)");
    resized();
  };
  if (!e->midiUsed(m)) { clear(); return; }
  juce::AlertWindow::showAsync(juce::MessageBoxOptions().withTitle("Remove MIDI track").withMessage("Remove " + name + "?\n\nIts notes, sounds and instrument are cleared (Ctrl+Z brings them back).")
                               .withButton("Remove", 1).withButton("Cancel", 0),
                               [clear, sp = juce::Component::SafePointer<MainComponent>(this)](int r) { if (sp && r == 1) clear(); });
}

// The Drum machine button opens the window, or closes it when it is open. It is owned by the main window: it stays in
// front of it (clicking the mixer never hides it) and only closes with its close button or the Drum machine button.
void MainComponent::showMidi(int m) {
  const bool same = midiWin_ && midiWinTrack_ == m;
  midiWin_.reset(); midiWinTrack_ = -1;
  if (same || m < 0 || m >= airdaw::kMidiTracks) return;  // the button again: closed
  midiWin_ = std::make_unique<ui::DrumWindow>(ctx_, m);
  midiWinTrack_ = m;
  midiWin_->onClose = [this] { juce::MessageManager::callAsync([this] { midiWin_.reset(); midiWinTrack_ = -1; }); };
  if (auto* top = getTopLevelComponent(); top && top->getPeer() && midiWin_->getPeer())
    setOwnerWindow(midiWin_->getPeer()->getNativeHandle(), top->getPeer()->getNativeHandle());
}

// ---------------------------------------------------------------- import
void MainComponent::importAudio() {
  chooser_ = std::make_shared<juce::FileChooser>("Import audio (whole tracks or stems)", juce::File::getSpecialLocation(juce::File::userHomeDirectory),
                                                 importer::wildcard());
  chooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles | juce::FileBrowserComponent::canSelectMultipleItems,
                        [this](const juce::FileChooser& c) { if (c.getResults().size() > 0) showImport(c.getResults()); });
}

bool MainComponent::isInterestedInFileDrag(const juce::StringArray& files) {
  for (auto& f : files) if (importer::isAudioFile(juce::File(f))) return true;
  return false;
}
void MainComponent::filesDropped(const juce::StringArray& files, int, int) {
  juce::Array<juce::File> a;
  for (auto& f : files) if (importer::isAudioFile(juce::File(f))) a.add(juce::File(f));
  if (!a.isEmpty()) showImport(a);
}

void MainComponent::showImport(const juce::Array<juce::File>& files) {
  auto* e = bridge_.engine(); if (!e) return;
  if (e->transport().recording.load()) { note("Stop recording before importing", true); return; }
  std::vector<importer::FileInfo> infos;
  for (auto& f : files) infos.push_back(importer::probe(f));
  std::sort(infos.begin(), infos.end(), [](auto& a, auto& b) { return a.file.getFileName().compareNatural(b.file.getFileName()) < 0; });
  std::vector<std::pair<int, juce::String>> tracks;
  const auto removed = mixer_.removedTracks();
  for (int t = 0; t < mixer_.tracksShown(); ++t) {
    bool gone = false; if (auto* a = removed.getArray()) for (auto& v : *a) gone |= (int)v == t;
    if (!gone) tracks.push_back({t, juce::String(e->track(t).name)});
  }
  importWin_ = std::make_unique<ui::ImportWindow>(infos, e->sampleRate(), (double)e->transport().pos.load() / e->sampleRate(),
                                                  (double)e->metronome().bpm.load(), tracks);
  auto& c = importWin_->content();
  c.onCancel = [this] { juce::MessageManager::callAsync([this] { importWin_.reset(); }); };
  c.onImport = [this, infos](const ui::ImportChoice& ch) {
    juce::MessageManager::callAsync([this] { importWin_.reset(); });
    startImport(infos, ch);
  };
}

int MainComponent::emptyTrack(const std::vector<int>& taken) {
  auto* e = bridge_.engine(); if (!e) return -1;
  const auto removed = mixer_.removedTracks();
  for (int t = 0; t < mixer_.tracksShown(); ++t) {
    bool gone = std::find(taken.begin(), taken.end(), t) != taken.end();
    if (auto* a = removed.getArray()) for (auto& v : *a) gone |= (int)v == t;
    if (gone || e->numTakes(t) > 0 || e->track(t).armed.load()) continue;
    bool fx = false; for (int s = 0; s < airdaw::kMaxInserts; ++s) fx |= e->insertAt(t, s) != nullptr;
    if (!fx) return t;
  }
  return -1;
}

void MainComponent::startImport(std::vector<importer::FileInfo> files, const ui::ImportChoice& c) {
  auto* e = bridge_.engine(); if (!e) return;
  if (e->transport().recording.load()) { note("Stop recording before importing", true); return; }
  const double sr = e->sampleRate();
  const juce::int64 base = c.place == 1 ? e->transport().pos.load() : 0;
  double minRef = -1.0;  // the earliest time stamp (seconds) among the files imported
  for (size_t i = 0; i < files.size(); ++i)
    if (c.dest[i] != -2 && files[i].timeRef >= 0) {
      const double s = (double)files[i].timeRef / files[i].rate;
      minRef = minRef < 0 ? s : juce::jmin(minRef, s);
    }
  auto dir = sessionFolder().getChildFile("audio"); dir.createDirectory();
  std::vector<importer::Item> items; std::vector<int> dest; std::vector<juce::int64> starts;
  bool converted = false;
  for (size_t i = 0; i < files.size(); ++i) {
    if (c.dest[i] == -2) continue;
    auto out = dir.getChildFile(juce::File::createLegalFileName(files[i].file.getFileNameWithoutExtension()) + ".wav").getNonexistentSibling(false);
    items.push_back({files[i], out});
    dest.push_back(c.dest[i]);
    juce::int64 st = base;
    if (c.lineUp && files[i].timeRef >= 0) st += (juce::int64)std::llround(((double)files[i].timeRef / files[i].rate - minRef) * sr);
    starts.push_back(st);
    converted |= std::abs(files[i].rate - sr) > 0.5;
  }
  if (items.empty()) return;
  juce::Component::SafePointer<MainComponent> sp(this);
  auto* job = new importer::Job(std::move(items), sr, [sp, dest, starts, c, converted](std::vector<importer::Done> made, juce::String err) {
    if (!sp) return;
    auto* en = sp->bridge_.engine(); if (!en) return;
    if (err.isNotEmpty()) { sp->note("IMPORT FAILED: " + err, true); return; }
    if (made.empty()) { sp->note("Import cancelled"); return; }
    std::vector<int> used; int fresh = 0, onto = 0; juce::StringArray failed;
    for (size_t i = 0; i < made.size() && i < dest.size(); ++i) {
      const auto name = made[i].in.getFileNameWithoutExtension();
      int t = dest[i];
      if (t < 0) {
        t = sp->emptyTrack(used);
        if (t < 0) t = sp->mixer_.claimTrack();
        if (t < 0) { failed.add(name + " (no free track)"); made[i].out.deleteFile(); continue; }
        auto& ch = en->track(t);
        ch.name = name.toStdString(); ch.stereo = made[i].channels == 2; ch.mute = false; ch.solo = false;
        ++fresh;
      } else ++onto;
      used.push_back(t);
      const int idx = en->addTake(t, made[i].out.getFullPathName().toStdString(), starts[i]);
      if (idx < 0) { failed.add(name); continue; }
      en->clearComp(t);
      en->setActiveTake(t, idx);
    }
    juce::String msg; msg << "Imported " << (int)(fresh + onto) << (fresh + onto == 1 ? " file" : " files");
    if (fresh > 0) msg << " onto " << fresh << " new track" << (fresh == 1 ? "" : "s");
    if (onto > 0) msg << (fresh > 0 ? " and " : " as ") << onto << " new take" << (onto == 1 ? "" : "s");
    if (converted) msg << " (sample rate converted)";
    if (c.setTempo) {
      en->metronome().bpm = (float)c.bpm;
      if (c.beatsPerBar > 0) en->metronome().beatsPerBar = c.beatsPerBar;
      msg << "; tempo " << juce::String(c.bpm, 2).trimCharactersAtEnd("0").trimCharactersAtEnd(".") << " BPM";
      if (c.beatsPerBar > 0) msg << ", " << c.beatsPerBar << "/4";
    }
    if (!failed.isEmpty()) msg << ". NOT imported: " << failed.joinIntoString(", ");
    sp->note(msg, !failed.isEmpty());
    sp->resized(); sp->repaint();
    if (sp->onImportDone) sp->onImportDone();
  });
  job->launchThread();
}

// ---------------------------------------------------------------- export
// The Export window (range, what, how), then a file / folder, then exporter::Job renders on a copy of the session
// (unsaved changes included) on a background thread; the live engine and the audio device are untouched.
void MainComponent::exportMix() {
  auto* e = bridge_.engine(); if (!e) return;
  if (e->transport().recording.load()) { note("Stop recording before exporting", true); return; }
  if (exportJob_) { note("An export is still running", true); return; }
  const auto end = airdaw::songEnd(*e);
  if (end <= 0) { note("Nothing to export yet: no track has a take playing", true); return; }
  bool solo = false, muted = false;
  for (int t = 0; t < airdaw::kMaxTracks; ++t) { solo |= e->track(t).solo.load(); muted |= e->track(t).mute.load() && e->track(t).take.load() != nullptr; }
  juce::String warn;
  if (solo) warn = "NOTE: a track is soloed, so only soloed tracks are exported.";
  else if (muted) warn = "Note: some tracks with takes are muted and are left out.";
  exporter::Settings s; s.load(*props_);
  s.start = 0; s.end = end;
  exportWin_ = std::make_unique<ui::ExportWindow>(ctx_, s, end, warn);
  auto& c = exportWin_->content();
  c.onCancel = [this] { juce::MessageManager::callAsync([this] { exportWin_.reset(); }); };
  c.onExport = [this](const exporter::Settings& st) {
    if (!snapshotMode_) { st.save(*props_); props_->saveIfNeeded(); }
    juce::MessageManager::callAsync([this] { exportWin_.reset(); });
    chooseExportTarget(st);
  };
}

void MainComponent::chooseExportTarget(const exporter::Settings& s) {
  auto dir = (sessionFile_ == juce::File() ? projectsRoot().getChildFile("Exports") : sessionFolder().getChildFile("exports"));
  dir.createDirectory();
  const auto ext = exporter::extension(s.format);
  const bool part = s.start > 0 || s.end < airdaw::songEnd(*bridge_.engine());
  if (!s.stems()) {
    chooser_ = std::make_shared<juce::FileChooser>("Export the mix as", dir.getChildFile(sessionName() + (part ? " part" : " mix") + ext), "*" + ext);
    chooser_->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles | juce::FileBrowserComponent::warnAboutOverwriting,
        [this, s, ext](const juce::FileChooser& c) { auto f = c.getResult(); if (f != juce::File()) startExport(s, f.withFileExtension(ext), {}); });
    return;
  }
  chooser_ = std::make_shared<juce::FileChooser>("Export stems: name of the folder to make", dir.getChildFile(sessionName() + " stems"), "*");
  chooser_->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles,
      [this, s, ext](const juce::FileChooser& c) {
        auto d = c.getResult(); if (d == juce::File()) return;
        if (d.existsAsFile() || (d.isDirectory() && d.getNumberOfChildFiles(juce::File::findFilesAndDirectories) > 0)) d = d.getNonexistentSibling(false);
        startExport(s, d.getChildFile(sessionName() + " mix" + ext), d);
      });
}

void MainComponent::startExport(const exporter::Settings& s, const juce::File& mixFile, const juce::File& stemDir) {
  auto* e = bridge_.engine(); if (!e) return;
  if (exportJob_) { note("An export is still running", true); return; }
  // Copy the current state (unsaved changes too) into a fresh engine.
  auto tmp = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("airdaw_export.airdaw");
  if (!airdaw::saveSession(*e, tmp.getFullPathName().toStdString()).ok) { note("EXPORT FAILED: cannot snapshot the session", true); return; }
  auto copy = std::make_unique<airdaw::Engine>(e->sampleRate(), e->maxBlock());  // plugins prepared as in the live mix
  copy->setInsertFactory(pluginFactory);
  auto lr = airdaw::loadSession(*copy, tmp.getFullPathName().toStdString());
  tmp.deleteFile();
  if (!lr.ok) { note("EXPORT FAILED: " + juce::String(lr.error), true); return; }
  copy->setWorkerThreads(-1);
  juce::Component::SafePointer<MainComponent> sp(this);
  exportJob_ = std::make_unique<exporter::Job>(std::move(copy), s, mixFile, stemDir, [sp](const juce::String& msg, bool warn, juce::File reveal) {
    if (!sp) return;
    sp->note(msg, warn);
    if (reveal.exists() && !sp->snapshotMode_) reveal.revealToUser();
    juce::MessageManager::callAsync([sp] { if (sp) sp->exportJob_.reset(); });
  });
  exportJob_->start();
}

// ---------------------------------------------------------------- plugins
void MainComponent::chooseMeterPlugin() {
  // The Airwindows Hit Record Meter is a separate VST3 (not part of Consolidated); the user picks the file once.
  auto start = juce::File(props_->getValue("meterPath", juce::File("C:\\Program Files\\Common Files\\VST3").getFullPathName()));
  chooser_ = std::make_shared<juce::FileChooser>("Select the Hit Record Meter .vst3", start.isDirectory() ? start : start.getParentDirectory(), "*.vst3");
  chooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles |
                        juce::FileBrowserComponent::canSelectDirectories,  // some platforms ship VST3 as a bundle folder
      [this](const juce::FileChooser& c) { auto f = c.getResult(); if (f != juce::File()) loadMeter(f); });
}

// The meter: the hosted VST3 loaded from the meter file (an older project may have it in another master slot), or
// whatever VST3 sits in the meter's slot.
int MainComponent::findMeter(airdaw::Engine& e) const {
  const juce::String mp = props_->getValue("meterPath");
  if (mp.isNotEmpty())
    for (int s = 0; s < airdaw::kMaxInserts; ++s)
      if (auto* v = dynamic_cast<Vst3Insert*>(e.insertAt(ui::kMasterId, s)))
        if (juce::File(juce::String(v->path())) == juce::File(mp)) return s;
  return dynamic_cast<Vst3Insert*>(e.insertAt(ui::kMasterId, kMeterSlot)) ? kMeterSlot : -1;
}

void MainComponent::loadMeter(const juce::File& vst3, bool quiet) {
  auto* e = bridge_.engine(); if (!e) return;
  if (const int old = findMeter(*e); old >= 0 && old != kMeterSlot) e->setInsert(ui::kMasterId, old, "");  // never two meters
  juce::String err;
  auto ins = Vst3Insert::load(vst3, e->sampleRate(), e->maxBlock(), err);
  if (!ins) { if (!quiet) note("Meter load failed: " + err, true); return; }
  if (!snapshotMode_) { props_->setValue("meterPath", vst3.getFullPathName()); props_->saveIfNeeded(); }
  if (!e->setInsertProcessor(ui::kMasterId, kMeterSlot, std::move(ins))) { note("Could not install the meter", true); return; }
  meterFailed_.clear();
  if (!quiet) note("Hit Record Meter loaded at the end of the master chain");
  if (!dockShown_) { dockShown_ = true; resized(); }
}

void MainComponent::openPluginWindow(int ch, int slot) {
  auto* e = bridge_.engine(); if (!e) return;
  // slot -2: a MIDI track's instrument
  auto* v = dynamic_cast<Vst3Insert*>(slot == -2 && airdaw::isMidiId(ch) ? e->instrument(ch - airdaw::kMidiBase) : e->insertAt(ch, slot));
  if (!v) return;
  pluginWindow_.reset();
  pluginWindow_ = std::make_unique<PluginWindow>(v->plugin(), [this] {
    juce::MessageManager::callAsync([this] { pluginWindow_.reset(); });  // never delete a window inside its own callback
  });
}

// ---------------------------------------------------------------- timer
void MainComponent::timerCallback() {
  const double perfT0 = juce::Time::getMillisecondCounterHiRes();
  struct PerfGuard { double t0; MainComponent* m; ~PerfGuard() { const double d = juce::Time::getMillisecondCounterHiRes() - t0; m->perfSum_ += d; m->perfMax_ = juce::jmax(m->perfMax_, d); ++m->perfN_; } } perfGuard{perfT0, this};
  ++tick_;
  // Shortcuts (Ctrl+S, Ctrl+Z ...) also when no control has the keyboard focus: the window itself then gets the keys.
  if (auto* top = getTopLevelComponent(); top && top != this && keysOn_.getComponent() != top) { top->addKeyListener(this); keysOn_ = top; }
  // A secondary window being dragged (the drum machine): the main window updates 5 times a second meanwhile, so the
  // message thread has time for the drag (a full repaint of this window costs ~25 ms).
  if (juce::Time::getMillisecondCounter() - ctx_.windowMovedAt < 300 && tick_ % 6 != 0) return;
  if (tick_ % 60 == 0) checkLoad();
  if (uiSlow_ && tick_ % 2) { ++perfSkipped_; return; }  // a slow computer: half the updates
  // Pixel shift (OLED burn-in care, mockup): the whole window moves by up to 2 px every 45 s.
  if (T().pixelShift && !snapshotMode_ && tick_ % (45 * 30) == 0) {
    juce::Random rng;
    setTransform(juce::AffineTransform::translation((float)rng.nextInt({-2, 3}), (float)rng.nextInt({-2, 3})));
  }
  auto* e = bridge_.engine();
  if (e && tick_ % 15 == 0) {  // system audio: captured while a shown track uses it
    bool want = false;
    for (int t = 0; t < mixer_.tracksShown(); ++t) want |= e->track(t).inputL.load() == kSystemInL;
    want |= ctx_.samplingSystem;  // a drum pad being sampled from it
    if (const int bpb = e->metronome().beatsPerBar.load(); bpb != drumBpb_) { drumBpb_ = bpb; e->republishDrums(); }
    updateMidiTargets();
    if (want != bridge_.systemAudio.active()) {
      bridge_.systemAudio.setActive(want);
      if (want) note("System audio: capturing what Windows plays");
    }
    if (want) {
      const auto err = bridge_.systemAudio.error();
      if (err.isNotEmpty() && err != sysError_) note(err, true);
      sysError_ = err;
    }
  }
  if (e && e != autoEngine_) {  // first run, or the engine was rebuilt for a new sample rate
    // A new sample rate / buffer size rebuilds the engine from a copy: a project that was saved stays "saved".
    auto* was = bridge_.lastRetired();
    const bool wasClean = was && savedBaseline_ && projectState(*was) == savedState_;
    autoEngine_ = e;
    pluginWindow_.reset();
    dock_.setPlugin(nullptr);   // the hosted plugins belong to the old engine
    inserts_.close();
    bridge_.releaseRetired();   // nothing on screen refers to the replaced engine any more
    autoSaver_ = std::make_unique<airdaw::AutoSaver>(*e);
    hub_ = std::make_unique<ui::AnalysisHub>(e->sampleRate());  // filters depend on the rate
    mixLoud_ = std::make_unique<airdaw::LoudnessMeter>(e->sampleRate());
    refLoud_ = std::make_unique<airdaw::LoudnessMeter>(e->sampleRate());
    e->monitor().refSync = props_->getBoolValue("reference.sync", false);
    if (midiWin_) { midiWin_.reset(); midiWinTrack_ = -1; }  // it shows the old engine's tracks
    if (!metroDefaulted_ && !snapshotMode_) { metroDefaulted_ = true; ui::AppCtx::applyMetronomeDefaults(*e, *props_); }  // fresh launch
    tapBuf_.assign(2 * 16384, 0.f);
    e->setMasterTapEnabled(true);
    // The reference is decoded at the engine's rate, so a new engine (new rate) decodes it again.
    if (!snapshotMode_) restoreProjectReference(false);
    setSessionFile(sessionFile_);
    applyAutoSaveSettings();
    if (pendingOpen_ != juce::File()) { const auto f = pendingOpen_; pendingOpen_ = juce::File(); openSessionFile(f); }
    if (!snapshotMode_ && !recoveryChecked_) { recoveryChecked_ = true; checkRecovery(); }
    if (!snapshotMode_ && !pluginsChecked_) {  // once per launch: library problems, scheduled update check
      pluginsChecked_ = true;
      if (pluginsPanel_.loadError.isNotEmpty()) note("Airwindows: using the built-in build (" + pluginsPanel_.loadError + ")", true);
      juce::Component::SafePointer<MainComponent> sp(this);
      juce::Timer::callAfterDelay(4000, [sp] { if (sp) sp->pluginsPanel_.startupCheck(); });
    }
    // Bring the Hit Record Meter back if it was set up before and the session has none.
    const juce::File mp(props_->getValue("meterPath"));
    if (findMeter(*e) < 0 && mp.exists()) loadMeter(mp, true);
    if (!savedBaseline_) { savedBaseline_ = true; markSaved(); }  // the empty project at launch (its meter included)
    else if (wasClean) markSaved();
    if (!snapshotMode_) undoReset();  // a new engine (first run or a new sample rate): the history starts here
  }
  if (undoOn_ && e && !e->transport().recording.load() && !e->transport().countingIn()) {
    const double now = juce::Time::getMillisecondCounterHiRes();
    const bool settled = undoTouched_ > 0 && now - undoTouched_ > 250 && !juce::Desktop::getInstance().getMainMouseSource().isDragging();
    if (settled || tick_ % 90 == 0) { undoTouched_ = 0; undoCapture(); }
  }
  updateDeviceStatus();
  if (e) pumpAnalysis(*e);
  deck_.sync();
  overview_.sync();
  mixer_.sync();
  if (tick_ % 2 == 0) inserts_.sync();
  if (takes_.wanted() != takes_.isVisible()) resized();  // a loop region appeared/disappeared, or T was toggled
  if (tick_ % 3 == 0) { takes_.sync(); dock_.syncMonitor(); }
  if (e && tick_ % 3 == 0) {
    collectTakes();
    e->collectGarbage();
    // Keep the meter at the end of the master chain (a project from before, or a drag, may have put it elsewhere);
    // the effects after it move up one, in the same order.
    if (const int ms = findMeter(*e); ms >= 0 && ms != kMeterSlot) inserts_.moveInsert(ui::kMasterId, ms, kMeterSlot, true);
    // Gone (a project saved without it was opened, an undo): bring it back once a second; a file that fails to load
    // is not tried again until the meter is chosen anew.
    if (tick_ % 30 == 0 && findMeter(*e) < 0) {
      const auto mp = props_->getValue("meterPath");
      if (mp.isNotEmpty() && mp != meterFailed_) {
        const bool clean = !unsaved();  // the meter coming back is not a change to the project
        if (juce::File(mp).exists()) loadMeter(juce::File(mp), true);
        if (findMeter(*e) < 0) meterFailed_ = mp; else if (clean) markSaved();
      }
    }
    auto* v = dynamic_cast<Vst3Insert*>(e->insertAt(ui::kMasterId, kMeterSlot));
    dock_.setPlugin(v ? v->plugin() : nullptr);
    e->monitor().listenSlot = v ? kMeterSlot : -1;  // the Hit Record Meter measures what is heard (the reference on B)
    if (cloudPending_ && !e->transport().recording.load() && !e->transport().countingIn()) cloudBackup();  // recording stopped
    if (autoSaver_) {
      auto saved = autoSaver_->tick(juce::Time::getMillisecondCounterHiRes() / 1000.0);
      if (!saved.empty()) {
        const auto when = juce::Time::getCurrentTime().toString(false, true);
        note("Auto-saved " + when);
        lastAutoSave_ = "Last auto-save " + when + "  ->  " + juce::File(juce::String(saved)).getParentDirectory().getFullPathName();
        cloudBackup();
      }
    }
  }
  if (tick_ % 15 == 0 && juce::Time::getMillisecondCounter() > noticeUntil_ && notice_.isNotEmpty()) {
    notice_.clear(); repaint(0, getHeight() - T().railH() - kFooterH, getWidth(), kFooterH);
  }
}

// Two analysis streams: the master strip always measures the mix (master tap); the listening tools measure what
// is heard (heard tap: the mix, or the reference while A/B is on B). Integrated loudness / LRA accumulate while
// that source plays, and start over when the song plays from its beginning or A/B is switched.
void MainComponent::pumpAnalysis(airdaw::Engine& e) {
  if (!hub_ || !mixLoud_ || snapshotFrozen_) return;
  auto& tr = e.transport();
  auto& mon = e.monitor();
  const bool playing = tr.playing.load() && !tr.countingIn();
  const bool onB = mon.listenB.load() && e.reference() != nullptr;
  if (playing && !wasPlaying_ && (double)tr.pos.load() < e.sampleRate() * 0.05) resetMeters();
  if (onB != wasOnB_) hub_->resetProgramme();  // the tools start over on the other source
  wasPlaying_ = playing; wasOnB_ = onB;
  for (size_t got; (got = e.readMasterTap(tapBuf_.data(), tapBuf_.size() / 2)) > 0;) mixLoud_->process(tapBuf_.data(), got, playing);
  const bool heardPlaying = onB ? mon.refPlaying.load() : playing;
  for (size_t got; (got = e.readHeardTap(tapBuf_.data(), tapBuf_.size() / 2)) > 0;) hub_->feed(tapBuf_.data(), got, heardPlaying);
  hub_->playheadSeconds = (double)tr.pos.load() / e.sampleRate();
  // The reference as it plays (A or B), for the side-by-side levels. A fresh meter each time it starts.
  const auto* ref = e.reference();
  const bool refPlaying = ref && mon.refPlaying.load();
  if (refPlaying && !wasRefPlaying_) refLoud_ = std::make_unique<airdaw::LoudnessMeter>(e.sampleRate());
  wasRefPlaying_ = refPlaying;
  for (size_t got; (got = e.readRefTap(tapBuf_.data(), tapBuf_.size() / 2)) > 0;) refLoud_->process(tapBuf_.data(), got, true);
  if (tick_ % 2 == 0) {
    const auto mix = mixLoud_->read();
    mixer_.master().setLoudness(mix);
    mixIntegrated_ = mix.integrated;
    if (!snapshotLevels_) {
      ctx_.mixLevels = {mix.momentary, mix.shortTerm, mix.integrated, mix.truePeakNow};
      const auto rl = refLoud_->read();
      ctx_.refLevels = {rl.momentary, rl.shortTerm, ref ? ref->lufs : -200.f, rl.truePeakNow};
      ctx_.refLive = refPlaying;
    }
    // Silence, stopped, no reference playing: after 2 s the tools only update once a second (nothing moves anyway).
    quietTicks_ = (!(mix.momentary > -80.f) && !tr.playing.load() && !refPlaying) ? quietTicks_ + 1 : 0;
    if (quietTicks_ < 30 || tick_ % 30 == 0) { hub_->refresh(); tools_.updateAll(*hub_); }
  }
  // Reference level match: the reference's integrated loudness (measured when loaded) to the mix's.
  if (tick_ % 15 == 0)
    if (ref) {
      float g = 0.f;
      if (props_->getBoolValue("reference.match", true) && mixIntegrated_ > -70.f && ref->lufs > -70.f)
        g = juce::jlimit(-30.f, 30.f, mixIntegrated_ - ref->lufs);
      mon.refGainDb = g;
    }
}

void MainComponent::resetMeters() {
  if (hub_) hub_->resetProgramme();
  if (mixLoud_) mixLoud_->resetIntegrated();
}

void MainComponent::chooseReference() {
  const juce::File start(props_->getValue("reference.dir", props_->getValue("reference.path", juce::File::getSpecialLocation(juce::File::userMusicDirectory).getFullPathName())));
  chooser_ = std::make_shared<juce::FileChooser>("Choose a reference track", start.isDirectory() ? start : start.getParentDirectory(),
                                                 "*.wav;*.aif;*.aiff;*.flac;*.mp3;*.ogg");
  chooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles, [this](const juce::FileChooser& c) {
    const auto f = c.getResult(); if (f == juce::File()) return;
    if (!snapshotMode_) { props_->setValue("reference.dir", f.getParentDirectory().getFullPathName()); props_->saveIfNeeded(); }
    setProjectValue("reference", f.getFullPathName());  // each project remembers its own reference
    decodeReference(f, false);
  });
}

// Decodes a reference (WAV/AIFF/FLAC/MP3/OGG) on a background thread, resamples it to the engine's rate, measures
// its integrated loudness once (for level matching), then hands it to the engine on the message thread.
void MainComponent::decodeReference(const juce::File& f, bool quiet) {
  auto* e = bridge_.engine(); if (!e) return;
  const double sr = e->sampleRate();
  ctx_.referenceStatus = juce::String(juce::CharPointer_UTF8("decoding\xe2\x80\xa6"));
  juce::Component::SafePointer<MainComponent> sp(this);
  const int gen = ++refGen_;
  std::thread([sp, f, sr, quiet, gen] {
    juce::AudioFormatManager fm; fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> rd(fm.createReaderFor(f));
    auto ref = std::make_shared<std::unique_ptr<airdaw::Reference>>();
    juce::String err;
    if (!rd) err = "can't read " + f.getFileName();
    else if (rd->lengthInSamples > (juce::int64)(rd->sampleRate * 60 * 30)) err = f.getFileName() + " is longer than 30 minutes";
    else {
      const int n = (int)rd->lengthInSamples;
      juce::AudioBuffer<float> in(2, n + 64); in.clear();
      rd->read(&in, 0, n, 0, true, true);
      if (rd->numChannels == 1) in.copyFrom(1, 0, in, 0, 0, n);
      const double ratio = rd->sampleRate / sr;  // input samples per output sample
      const int outN = (int)std::floor((double)n / ratio);
      auto r = std::make_unique<airdaw::Reference>();
      r->name = f.getFileNameWithoutExtension().toStdString();
      r->l.resize((size_t)outN); r->r.resize((size_t)outN);
      if (std::abs(ratio - 1.0) < 1e-9) { std::copy(in.getReadPointer(0), in.getReadPointer(0) + outN, r->l.begin()); std::copy(in.getReadPointer(1), in.getReadPointer(1) + outN, r->r.begin()); }
      else {
        juce::WindowedSincInterpolator il, ir;
        il.process(ratio, in.getReadPointer(0), r->l.data(), outN);
        ir.process(ratio, in.getReadPointer(1), r->r.data(), outN);
      }
      airdaw::LoudnessMeter m(sr);  // integrated loudness of the whole reference
      std::vector<float> chunk(2 * 8192);
      for (int i = 0; i < outN; i += 8192) {
        const int k = std::min(8192, outN - i);
        for (int j = 0; j < k; ++j) { chunk[(size_t)(2 * j)] = r->l[(size_t)(i + j)]; chunk[(size_t)(2 * j + 1)] = r->r[(size_t)(i + j)]; }
        m.process(chunk.data(), (size_t)k, true);
      }
      r->lufs = m.read().integrated;
      *ref = std::move(r);
    }
    juce::MessageManager::callAsync([sp, ref, err, sr, quiet, gen] {
      if (!sp || sp->refGen_ != gen) return;  // a newer reference (or none) was chosen meanwhile
      auto* en = sp->bridge_.engine();
      if (!err.isEmpty() || !*ref) { sp->ctx_.referenceStatus = err; sp->note("REFERENCE FAILED: " + err, true); return; }
      if (!en || en->sampleRate() != sr) return;  // the rate changed meanwhile: the new engine decodes it again
      const auto name = juce::String((*ref)->name); const float lufs = (*ref)->lufs;
      en->setReference(std::move(*ref));
      sp->ctx_.referenceStatus.clear();
      if (!quiet) sp->note("Reference loaded: " + name + (lufs > -70.f ? ", " + juce::String(lufs, 1) + " LUFS" : juce::String()));
    });
  }).detach();
}

juce::var MainComponent::projectData() const {
  auto* e = const_cast<AudioBridge&>(bridge_).engine();
  auto v = e ? juce::JSON::parse(juce::String::fromUTF8(e->appData.c_str())) : juce::var();
  return v.getDynamicObject() ? v : juce::var(new juce::DynamicObject());
}

void MainComponent::setProjectValue(const juce::String& key, const juce::var& value) {
  auto* e = bridge_.engine(); if (!e) return;
  auto d = projectData();
  d.getDynamicObject()->setProperty(key, value);
  e->appData = juce::JSON::toString(d, true).toStdString();
}

// Removing a track: asks first, then clears the slot back to a fresh track (takes leave the project, inserts are
// unloaded, settings reset) and hides its strip. Recorded files stay in the project folder. No engine change:
// the engine keeps its fixed track slots; "Add track" brings a removed slot back.
void MainComponent::removeTrack(int t) {
  auto* e = bridge_.engine(); if (!e || t < 0 || t >= airdaw::kMaxTracks) return;
  if (e->transport().recording.load() && e->track(t).armed.load()) { note("Stop recording before removing an armed track"); return; }
  const juce::String name(e->track(t).name);
  const int takes = e->numTakes(t);
  juce::String msg = "Remove " + name + "?";
  if (takes > 0) msg << "\n\nIts " << takes << (takes == 1 ? " take is" : " takes are") << " taken out of the project. The recorded files stay in the project folder.";
  msg << "\n\nInserts and settings on this track are cleared.";
  juce::AlertWindow::showAsync(juce::MessageBoxOptions().withTitle("Remove track").withMessage(msg).withButton("Remove", 1).withButton("Cancel", 0),
                               [t, sp = juce::Component::SafePointer<MainComponent>(this)](int r) {
    if (sp && r == 1) sp->clearAndHideTrack(t);
  });
}

void MainComponent::clearAndHideTrack(int t) {
  auto* e = bridge_.engine(); if (!e) return;
  if (e->transport().recording.load() && e->track(t).armed.load()) { note("Stop recording before removing an armed track"); return; }
  const juce::String name(e->track(t).name);
  if (inserts_.isVisible() && inserts_.channel() == t) inserts_.close();
  if (ctx_.viewTrack == t) ctx_.viewTrack = -1;
  auto& c = e->track(t);
  c.armed = false; c.audition = false; c.monitor = true; c.mute = false; c.solo = false; c.polarity = false;
  c.inputL = -1; c.inputR = -1; c.inputMix = false; c.stereo = false; c.route = (int)airdaw::Route::Master; c.chainMix = 1.f;
  c.gainDb = 0.f; c.trimDb = 0.f; c.pan = 0.f;
  for (int s = 0; s < airdaw::kMaxInserts; ++s) e->setInsert(t, s, "");
  e->clearComp(t);
  e->clearTakeList(t);
  c.name = "TRACK " + std::to_string(t + 1);
  mixer_.removeTrack(t);
  note("Removed " + name);
  resized();
}

// Duplicating a track: everything the project saves about it (settings, inserts with their settings / plugin state,
// takes, comp) goes onto a free track placed right after it. Its takes get their own copies of the recorded files, so
// deleting takes on one track never takes audio away from the other. Not armed or soloed.
void MainComponent::duplicateTrack(int src) {
  auto* e = bridge_.engine(); if (!e || src < 0 || src >= airdaw::kMaxTracks) return;
  if (e->transport().recording.load()) { note("Stop recording before duplicating a track"); return; }
  const int dst = mixer_.claimTrack();
  if (dst < 0) { note("No free track to duplicate onto (" + juce::String(airdaw::kMaxTracks) + " in use)"); return; }
  juce::var v = juce::JSON::parse(juce::String(airdaw::channelToJson(*e, src)));  // take paths absolute (no base folder)
  auto* o = v.getDynamicObject();
  if (o == nullptr) { note("Could not duplicate the track"); mixer_.removeTrack(dst); return; }
  const juce::String name = juce::String(e->track(src).name) + " copy";
  o->setProperty("id", dst); o->setProperty("name", name); o->setProperty("armed", false); o->setProperty("solo", false);
  int copied = 0, failed = 0;
  if (auto* takes = o->getProperty("takes").getArray())
    for (auto& t : *takes)
      if (auto* to = t.getDynamicObject()) {
        const juce::File f(to->getProperty("path").toString());
        if (!f.existsAsFile()) continue;  // a missing take stays missing (the load reports it)
        const auto copy = f.getSiblingFile(f.getFileNameWithoutExtension() + " copy" + f.getFileExtension()).getNonexistentSibling(false);
        if (f.copyFileTo(copy)) { to->setProperty("path", copy.getFullPathName()); ++copied; } else ++failed;
      }
  const auto res = airdaw::channelFromJson(*e, dst, juce::JSON::toString(v, true).toStdString());
  mixer_.moveStrip(dst, src, true);
  mixer_.sync();
  juce::String msg = "Duplicated " + juce::String(e->track(src).name) + " as " + name;
  if (copied > 0) msg << " (" << copied << (copied == 1 ? " take copied)" : " takes copied)");
  if (failed > 0) msg << "; " << failed << " take file(s) could not be copied: they are shared with the original";
  if (!res.warnings.empty()) msg << "; " << juce::String(res.warnings.front());
  note(msg);
  resized();
}

// ---------------------------------------------------------------- undo / redo
void MainComponent::undoReset() {
  undo_.clear(); redo_.clear(); undoTouched_ = 0;
  auto* e = bridge_.engine(); if (!e) { undoOn_ = false; return; }
  undoCur_ = airdaw::undoState(*e); undoOn_ = true;
}

void MainComponent::undoCapture() {
  auto* e = bridge_.engine(); if (!e || !undoOn_) return;
  auto s = airdaw::undoState(*e);
  if (s == undoCur_) return;
  undo_.push_back(std::move(undoCur_)); undoCur_ = std::move(s);
  redo_.clear();
  if (undo_.size() > 100) undo_.erase(undo_.begin());  // the oldest steps go
}

void MainComponent::undoStep(bool redo) {
  auto* e = bridge_.engine(); if (!e || !undoOn_) return;
  if (e->transport().recording.load() || e->transport().countingIn()) { note("Stop recording before undo / redo"); return; }
  undoCapture();  // anything not taken yet becomes a step first
  auto& from = redo ? redo_ : undo_;
  auto& to = redo ? undo_ : redo_;
  if (from.empty()) { note(redo ? "Nothing to redo" : "Nothing to undo"); return; }
  std::string target = std::move(from.back()); from.pop_back();
  const auto appBefore = e->appData;
  std::vector<std::string> warn;
  const auto what = airdaw::applyUndoState(*e, target, undoCur_, warn);
  to.push_back(std::move(undoCur_));
  undoCur_ = airdaw::undoState(*e);  // as it now is (a plugin may round a value), so the next capture sees no change
  if (e->appData != appBefore) {  // removed tracks, the strips' order, the MIDI tracks shown
    mixer_.setRemovedTracks(projectData()["removedTracks"]);
    mixer_.setStripOrder(projectData()["stripOrder"]);
    mixer_.setMidiTracks(projectData()["midiTracks"]);
  }
  juce::StringArray parts; for (auto& w : what) parts.addIfNotAlreadyThere(juce::String(w));
  juce::String msg = (redo ? "Redo" : "Undo") + juce::String(parts.isEmpty() ? juce::String() : ": " + parts.joinIntoString(", "));
  if (!warn.empty()) msg << " (" << juce::String(warn.front()) << ")";
  note(msg, !warn.empty());
  resized();
}

void MainComponent::restoreProjectReference(bool adoptGlobal) {
  auto* e = bridge_.engine(); if (!e) return;
  mixer_.setRemovedTracks(projectData()["removedTracks"]);  // each project remembers which tracks were removed
  mixer_.setStripOrder(projectData()["stripOrder"]);  // the strips' order (a project from before: the plain order)
  {  // the MIDI tracks shown; a project from before keeps the ones in use (its old drum machine: MIDI track 1)
    const auto mt = projectData()["midiTracks"];
    if (mt.isArray()) mixer_.setMidiTracks(mt);
    else { juce::Array<juce::var> a; for (int m = 0; m < airdaw::kMidiTracks; ++m) if (e->midiUsed(m)) a.add(m); mixer_.setMidiTracks(a); }
  }
  const bool legacy = e->appData.empty();
  juce::String path = projectData()["reference"].toString();
  if (path.isEmpty() && legacy && adoptGlobal) {
    path = props_->getValue("reference.path");
    if (path.isNotEmpty()) setProjectValue("reference", path);
  }
  const juce::File f(path);
  if (path.isNotEmpty() && f.existsAsFile()) { decodeReference(f, true); return; }
  ++refGen_;  // drop any decode still running
  e->setReference(nullptr);
  auto& m = e->monitor(); m.listenB = false; m.refPlaying = false;
  ctx_.referenceStatus = path.isNotEmpty() ? "missing: " + f.getFileName() : juce::String();
}

// ---------------------------------------------------------------- snapshots (test hook)
void MainComponent::runScenario(const juce::String& nameIn) {
  auto* e = bridge_.engine(); if (!e) return;
  // test hook: "<scenario>@key=value,key=value" sets Display options first (e.g. "inserts@btn=toggle,font=industrial")
  const juce::String name = nameIn.upToFirstOccurrenceOf("@", false, false);
  if (nameIn.containsChar('@')) {
    for (auto& kv : juce::StringArray::fromTokens(nameIn.fromFirstOccurrenceOf("@", false, false), ",", ""))
      T().setOption(kv.upToFirstOccurrenceOf("=", false, false), kv.fromFirstOccurrenceOf("=", false, false));
    applyTheme();
  }
  if (name == "asis") return;  // test hook: picture the window exactly as it opened (e.g. a project from the command line)
  if (name == "open") { openSessionFile(juce::File(juce::SystemStats::getEnvironmentVariable("AIRDAW_OPEN", {}))); return; }  // test hook
  const char* names[] = {"Kick", "Snare", "OH L", "OH R", "Bass DI", "Gtr L", "Gtr R", "Keys"};
  for (int t = 0; t < 8; ++t) e->track(t).name = names[t];
  for (int t : {2, 3, 5, 6}) e->track(t).stereo = true;
  e->setInsert(0, 0, "Console7Channel"); e->setInsert(0, 1, "Pressure5");
  e->setInsert(4, 0, "Console7Channel"); e->setInsert(4, 1, "Density3"); e->setInsert(4, 2, "ToTape8");
  e->setInsert(100, 0, "Console7Buss"); e->setInsert(100, 1, "Galactic3");
  e->setInsert(ui::kMasterId, 0, "Console7Buss"); e->setInsert(ui::kMasterId, 1, "ADClip8");
  e->track(0).route = 1; e->track(1).route = 2; e->track(0).trimDb = 6.f; e->track(3).pan = -0.4f; e->track(2).gainDb = -4.5f;
  e->track(1).mute = true; e->track(2).solo = true; e->track(0).armed = true; e->track(0).inputL = 0;
  if (name == "inserts") { inserts_.show(0, 0); inserts_.show(0, 1); }
  if (name == "picker" || name == "picker-vst") {  // test hook: the plugin picker's list (opened like a click on it; -vst: its last category)
    inserts_.show(0, 0);
    juce::Component::SafePointer<MainComponent> sp(this);
    juce::Timer::callAfterDelay(400, [sp, name] {
      if (!sp) return;
      std::function<juce::ComboBox*(juce::Component*)> find = [&](juce::Component* c) -> juce::ComboBox* {
        if (auto* b = dynamic_cast<juce::ComboBox*>(c)) if (b->getTextWhenNothingSelected().startsWith("Choose Airwindows")) return b;
        for (auto* k : c->getChildren()) if (auto* f = find(k)) return f;
        return nullptr;
      };
      if (auto* box = find(&sp->inserts_)) {
        juce::String out;  // the list's structure, for checking (a menu window cannot be pictured)
        for (juce::PopupMenu::MenuItemIterator it(*box->getRootMenu()); it.next();) {
          auto& item = it.getItem();
          out << (item.isSectionHeader ? "# " : item.subMenu ? "> " : "  ") << item.text
              << (item.subMenu ? " [" + juce::String(item.subMenu->getNumItems()) + " items]" : juce::String()) << "\n";
        }
        juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("airdaw-picker.txt").replaceWithText(out);
        box->getProperties().set("inline", true);
        if (auto* cc = dynamic_cast<ui::CategoryCombo*>(box); cc && name == "picker-vst") cc->startGroup = (int)cc->groups.size() - 1;
        box->showPopup();
      }
    });
  }
  if (name == "inserts-tape") { inserts_.show(4, 2); }
  if (name == "takes") {  // three loop passes on Kick, the second one starred, the third one playing
    auto dir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("airdaw_snap_takes");
    dir.deleteRecursively(); dir.createDirectory();
    const double sr = e->sampleRate(); const auto li = (juce::int64)(sr * 43), lo = (juce::int64)(sr * 51);
    for (int pass = 0; pass < 3; ++pass) {
      auto f = dir.getChildFile("Kick_take00" + juce::String(pass + 1) + ".wav").getFullPathName().toStdString();
      airdaw::WavWriter w; w.open(f, 1, (int)sr);
      std::vector<float> buf((size_t)(lo - li));
      for (size_t i = 0; i < buf.size(); ++i) {
        const double tt = (double)i / sr, env = std::exp(-std::fmod(tt, 0.5) * (6.0 + pass * 3.0));
        buf[i] = (float)(0.6 * env * std::sin(2.0 * 3.14159265 * (60.0 + pass * 15.0) * tt));
      }
      w.write(buf.data(), buf.size()); w.close();
      e->setActiveTake(0, e->addTake(0, f, li));
    }
    e->setTakeKeep(0, 1, true);
    e->transport().loopIn = li; e->transport().loopOut = lo; e->transport().loopOn = true; e->transport().seek(li + (juce::int64)(sr * 3));
  }
  if (name == "quit-ask-midi") {  // the same question for notes on a MIDI track (no audio takes)
    runScenario("drums");
    askInSnapshot_ = true;
    requestQuit([] {});
  }
  if (name == "quit-clean" || name == "quit-ask-mix") {
    // test hooks: closing a project with nothing changed (the meter loaded and playing: it must not count as a change)
    // closes without a question; one fader moved asks "Unsaved changes"
    if (props_->getValue("meterPath").isEmpty()) props_->setValue("meterPath", R"(C:\Program Files\Common Files\VST3\Meter.vst3\Contents\x86_64-win\Meter.vst3)");
    loadMeter(juce::File(props_->getValue("meterPath")), true);
    markSaved();  // as at launch
    e->transport().seek(0); e->transport().play();
    if (name == "quit-ask-mix") e->track(1).gainDb = -6.f;
    juce::Timer::callAfterDelay(4000, [this] {
      askInSnapshot_ = true;
      requestQuit([this] { note("quit-clean: closed without asking"); });
    });
  }
  if (name == "quit-ask") {  // the "Unsaved audio" question on closing an Untitled session with recorded takes
    runScenario("takes");
    askInSnapshot_ = true;
    requestQuit([] {});
  }
  if (name == "export") {  // end-to-end export of the "takes" scenario (no dialogs)
    runScenario("takes");
    e->track(2).solo = false;  // the base scenario solos OH L, which would (correctly) silence the Kick takes
    exporter::Settings s; s.start = 0; s.end = airdaw::songEnd(*e); s.bits = 24;
    startExport(s, juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("airdaw_snap_export.wav"), {});
  }
  if (name == "export-all") {  // test hook: AIRDAW_EXPORT="what,format,bits,kbps,rate,norm,stemsMaster" into %TEMP%/airdaw_snap_stems
    runScenario("takes");
    e->track(2).solo = false;
    // Kick on Bus 1 with Snare (the same take), Bass DI straight to the master; a plugin on the master
    const auto* k = e->track(0).take.load();
    e->setActiveTake(1, e->addTake(1, k->path, k->start));
    e->setActiveTake(4, e->addTake(4, k->path, k->start + (juce::int64)(e->sampleRate() * 0.25)));
    e->track(0).route = 1; e->track(1).route = 1; e->track(1).gainDb = -6.f; e->track(4).gainDb = -3.f;
    e->setInsert(200, 0, "ToTape8");
    auto v = juce::StringArray::fromTokens(juce::SystemStats::getEnvironmentVariable("AIRDAW_EXPORT", "3,2,16,320,44100,3,0"), ",", "");
    exporter::Settings s; s.start = 0; s.end = airdaw::songEnd(*e);
    s.what = v[0].getIntValue(); s.format = v[1].getIntValue(); s.bits = v[2].getIntValue(); s.kbps = v[3].getIntValue();
    s.rate = v[4].getIntValue(); s.norm = v[5].getIntValue(); s.stemsMaster = v[6].getIntValue() != 0;
    const auto d = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("airdaw_snap_stems");
    d.deleteRecursively();
    startExport(s, (s.stems() ? d : d.getParentDirectory()).getChildFile("airdaw_snap_mix" + exporter::extension(s.format)), d);
  }
  if (name == "exportdlg") {  // the Export window: mix + track stems, MP3, -14 LUFS (in-memory settings only)
    runScenario("takes");
    e->track(2).solo = false;
    props_->setValue("export.what", 3); props_->setValue("export.format", 2); props_->setValue("export.norm", 3);
    exportMix();
  }
  if (name == "favs") {  // ToTape8 as a favourite (in-memory only: snapshot mode never saves settings)
    props_->setValue("favoritePlugins", "Console7Channel;ToTape8");
    inserts_.show(4, 2);
  }
  if (name == "info") ctx_.showPluginInfo("ToTape8");
  if (name == "meter-order") {  // test hook: the meter dragged into the middle of the master chain; it goes back to the end
    if (props_->getValue("meterPath").isEmpty())  // the snapshot settings start empty: the meter's usual install place
      props_->setValue("meterPath", R"(C:\Program Files\Common Files\VST3\Meter.vst3\Contents\x86_64-win\Meter.vst3)");
    loadMeter(juce::File(props_->getValue("meterPath")), true);
    e->setInsert(ui::kMasterId, 2, "Density2");
    if (const int ms = findMeter(*e); ms >= 0) e->moveInsert(ui::kMasterId, ms, 1);
    inserts_.show(ui::kMasterId, -1);
  }
  if (name == "dark-meter" || name == "dark-meter-tall") { dock_.setDark(true); dock_.setMeterWidth(900); }
  if (name == "dark-meter-tall") { dockHeight_ = 660; resized(); }  // tall enough for the meter's full layout  // test hook: the meter's dark view (with the synthetic signal below)
  if (name == "signal" || name == "listen-signal" || name.startsWith("dark-meter")) {  // synthetic stereo mix fed straight into the meters (never to the speakers)
    if (name == "listen-signal") { ctx_.notes.items = {{2.0, "vocal too loud in chorus"}, {5.5, "check bass at the drop"}}; setListen(true); }
    e->track(1).polarity = true;  // a lit polarity button on track 2
    if (!hub_) hub_ = std::make_unique<ui::AnalysisHub>(e->sampleRate());
    const double sr = e->sampleRate(); std::vector<float> buf(2 * 4096); juce::Random rng(5); float lp = 0.f;
    for (int blk = 0; blk < (int)(8.0 * sr / 4096); ++blk) {
      for (int i = 0; i < 4096; ++i) {
        const double t = (blk * 4096 + i) / sr, kick = std::exp(-std::fmod(t, 0.5) * 18.0) * std::sin(2 * 3.14159265 * 55 * t);
        lp += 0.02f * ((rng.nextFloat() * 2.f - 1.f) - lp);
        const double mid = 0.45 * kick + 0.12 * std::sin(2 * 3.14159265 * 440 * t) + 0.05 * std::sin(2 * 3.14159265 * 2200 * t) + 0.3 * lp;
        const double side = 0.06 * (rng.nextFloat() * 2.f - 1.f) + 0.04 * std::sin(2 * 3.14159265 * 6500 * t);
        buf[(size_t)(2 * i)] = (float)(mid + side); buf[(size_t)(2 * i + 1)] = (float)(mid - side);
      }
      hub_->feed(buf.data(), 4096, true);
      if (name.startsWith("dark-meter")) dock_.darkMeter().feedForTest(buf.data(), 4096, sr);  // window by window, as if live
      if (blk % 4 == 0) { hub_->refresh(); tools_.updateAll(*hub_); }  // let scrolling tools (spectrogram) move
    }
    hub_->refresh(); mixer_.master().setLoudness(hub_->loud()); tools_.updateAll(*hub_);
    snapshotFrozen_ = true;  // keep these readings (the live tap would replace them with silence)
  }
  if (name == "reorder") { inserts_.show(4, 2); inserts_.moveInsert(4, 2, 0); }  // ToTape8 to the front, card stays open
  if (name == "add") { inserts_.show(0, 3); }
  if (name == "display") toggleDisplayPanel();
  if (name == "plugins") togglePluginsPanel();
  if (name == "plugins-check") { togglePluginsPanel(); pluginsPanel_.check(); }  // test hook: a real check against GitHub
  if (name == "settings") showAudioSettings();
  if (name == "automation") {  // test hook: dots on automated controls (fader, pan turned off = dim, plugin knob, chain mix), a ring on an armed trim
    inserts_.show(0, 0);
    using AP = airdaw::AutoParam;
    airdaw::Automation a;
    auto lane = [&](int ch, AP w, float v, bool on, const airdaw::InsertProcessor* fx = nullptr, int p = -1) {
      airdaw::AutoLane l; l.channelId = ch; l.what = w; l.on = on; l.fx = fx; l.param = p;
      l.points = {{0, v}, {(juce::int64)e->sampleRate() * 4, v}}; a.lanes.push_back(l);
    };
    lane(0, AP::Gain, -6.f, true); lane(1, AP::Pan, -0.5f, false); lane(4, AP::Gain, 2.f, true); lane(200, AP::Gain, -1.f, true);
    lane(0, AP::ChainMix, 0.8f, true);
    if (auto* fx = e->insertAt(0, 0)) lane(0, AP::Insert, 0.3f, true, fx, 0);
    e->setAutomation(a);
    autoRec_.arm({2, (int)AP::Trim}); autoRec_.arm({4, (int)AP::Gain});
  }
  if (name == "autorec" || name == "autorec-midi") {  // test hook: Latch on track 4's fader while playing (-midi: moved from a controller); the lane goes to %TEMP%/airdaw-autorec.txt
    using AP = airdaw::AutoParam;
    const bool viaMidi = name == "autorec-midi";
    autoRec_.arm({3, (int)AP::Gain});
    e->track(3).gainDb = -12.f; e->transport().seek(0); e->transport().play();
    juce::Component::SafePointer<MainComponent> sp(this);
    juce::Timer::callAfterDelay(150, [sp, viaMidi] { if (sp) if (auto* en = sp->bridge_.engine()) { if (sp->midi_ && viaMidi) sp->midi_->setValue("ch.3.fader", ui::vOf(-10.f) / 100.f); else { en->track(3).gainDb = -10.f; sp->autoRec_.touched({3, (int)AP::Gain}); } } });
    juce::Timer::callAfterDelay(350, [sp, viaMidi] { if (sp) if (auto* en = sp->bridge_.engine()) { if (sp->midi_ && viaMidi) sp->midi_->setValue("ch.3.fader", ui::vOf(-3.f) / 100.f); else en->track(3).gainDb = -3.f; } });
    juce::Timer::callAfterDelay(550, [sp] { if (sp) if (auto* en = sp->bridge_.engine()) en->transport().stop(); });
    juce::Timer::callAfterDelay(650, [sp] {
      if (!sp) return; auto* en = sp->bridge_.engine(); if (!en) return;
      juce::String out;
      if (auto* l = en->automation().find(3, AP::Gain)) { out << "on=" << (int)l->on << " points=" << (int)l->points.size() << "\n"; for (auto& p : l->points) out << p.t << " " << p.v << "\n"; }
      else out << "no lane\n";
      en->transport().seek(0); en->track(3).gainDb = 0.f; en->transport().play();  // plays back: the fader should follow
      juce::Timer::callAfterDelay(400, [sp, out] {
        if (!sp) return; auto* en2 = sp->bridge_.engine(); if (!en2) return;
        juce::String o = out; o << "playback gainDb at " << (juce::int64)en2->transport().pos.load() << " = " << en2->track(3).gainDb.load() << "\n";
        en2->transport().stop();
        juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("airdaw-autorec.txt").replaceWithText(o);
      });
    });
  }
  if (name == "import" || name == "import-run") {  // test hook: three test files (ACID tempo + time stamps, a 48 kHz mono one, a tempo in the name)
    const auto d = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("airdaw_importtest");
    d.deleteRecursively(); d.createDirectory();
    auto make = [&](const juce::String& nm, double rate, int ch, double secs, std::unordered_map<juce::String, juce::String> md) {
      juce::WavAudioFormat wav;
      auto f = d.getChildFile(nm);
      std::unique_ptr<juce::OutputStream> os(f.createOutputStream().release());
      auto w = wav.createWriterFor(os, juce::AudioFormatWriterOptions().withSampleRate(rate).withNumChannels(ch).withBitsPerSample(24).withMetadataValues(md));
      if (!w) return f;
      juce::AudioBuffer<float> b(ch, (int)(rate * secs));
      for (int c2 = 0; c2 < ch; ++c2) for (int i = 0; i < b.getNumSamples(); ++i) b.setSample(c2, i, 0.3f * (float)std::sin(6.2831853 * 220.0 * (c2 + 1) * i / rate));
      w->writeFromAudioSampleBuffer(b, 0, b.getNumSamples());
      return f;
    };
    std::unordered_map<juce::String, juce::String> drums{{juce::WavAudioFormat::acidTempo, "96"}, {juce::WavAudioFormat::acidNumerator, "3"},
      {juce::WavAudioFormat::acidDenominator, "4"}, {juce::WavAudioFormat::acidBeats, "6"},
      {juce::WavAudioFormat::bwavTimeReference, juce::String((juce::int64)44100 * 3600)}};
    std::unordered_map<juce::String, juce::String> bass{{juce::WavAudioFormat::bwavTimeReference, juce::String((juce::int64)48000 * 3602)}};
    juce::Array<juce::File> fs{make("01 Drums.wav", 44100, 2, 3.0, drums), make("02 Bass.wav", 48000, 1, 2.0, bass), make("Keys 128 BPM.wav", 96000, 2, 1.0, {})};
    if (name == "import") showImport(fs);
    else {
      std::vector<importer::FileInfo> infos; for (auto& f : fs) infos.push_back(importer::probe(f));
      ui::ImportChoice ch; ch.dest = {-1, -1, 1}; ch.lineUp = true; ch.setTempo = true; ch.bpm = 96; ch.beatsPerBar = 3;
      onImportDone = [this] {
        auto* en = bridge_.engine(); juce::String o;
        for (int t = 0; t < airdaw::kMaxTracks; ++t)
          for (int i = 0; i < en->numTakes(t); ++i) {
            auto* tk = en->takeAt(t, i);
            o << t << " " << en->track(t).name << " stereo=" << (int)en->track(t).stereo.load() << " start=" << (juce::int64)tk->start
              << " len=" << (int)tk->l.size() << " r=" << (int)tk->r.size() << " active=" << (int)(en->track(t).take.load() == tk) << "\n";
          }
        o << "bpm=" << en->metronome().bpm.load() << " bpb=" << en->metronome().beatsPerBar.load() << " sr=" << en->sampleRate() << "\n";
        juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("airdaw-import.txt").replaceWithText(o);
      };
      startImport(infos, ch);
    }
  }
  if (name == "sysaudio") {  // test hook: track 5 on System audio for ~20 s; capture stats each second to %TEMP%/airdaw-sysaudio.txt
    e->track(4).inputL = kSystemInL; e->track(4).inputR = kSystemInR; e->track(4).monitor = false;
    snapHoldUntil_ = juce::Time::getMillisecondCounter() + 21000;
    auto log = std::make_shared<juce::String>();
    for (int k = 1; k <= 20; ++k)
      juce::Timer::callAfterDelay(k * 1000, [this, k, log] {
        auto& s = bridge_.systemAudio;
        *log << k << "s active=" << (int)s.active() << " dev=" << s.deviceName() << " in=" << s.captureRate() << " out=" << bridge_.sampleRate()
             << " fill=" << juce::String(s.fillMs(), 1) << "ms speed=" << juce::String(s.speed(), 6) << " underruns=" << (juce::int64)s.underruns()
             << " peak=" << juce::String(s.takePeak(), 4) << " err=" << s.error() << "\n";
        juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("airdaw-sysaudio.txt").replaceWithText(*log);
      });
  }
  if (name == "drums-sound") {  // test hook: the drum sound picker (inline: a background app's call-out closes at once)
    { const int m = mixer_.claimMidi(); if (m >= 0 && mixer_.onAddMidi) mixer_.onAddMidi(m); }
    juce::Component::SafePointer<MainComponent> sp(this);
    juce::Timer::callAfterDelay(300, [sp] { if (sp && sp->midiWin_) { sp->midiWin_->content().selectPad(1); sp->midiWin_->content().showSoundPicker(true); } });
  }
  if (name == "drums" || name == "drums-pat") {  // test hook: the drum machine with a two-bar beat (or two patterns on the song)
    airdaw::DrumSong song;
    std::vector<airdaw::DrumNote> beat;
    for (int b = 0; b < 8; ++b) {
      if (b % 4 == 0 || b == 6) beat.push_back({b * 1.0, 0.25, 0, 0.95f});
      if (b % 4 == 2) beat.push_back({b * 1.0, 0.25, 1, 0.85f});
      for (int k = 0; k < 2; ++k) beat.push_back({b + k * 0.5, 0.25, 3, k ? 0.45f : 0.7f});
    }
    beat.push_back({7.5, 0.25, 4, 0.6f}); beat.push_back({7.0, 0.25, 2, 0.8f});
    if (name == "drums") song.timeline = beat;
    else {
      song.mode = airdaw::DrumSong::Patterns;
      airdaw::DrumPattern a; a.name = "Pattern A"; a.bars = 2; a.notes = beat;
      airdaw::DrumPattern b2 = a; b2.name = "Pattern B"; b2.bars = 1; b2.notes.clear();
      for (int k = 0; k < 16; ++k) b2.notes.push_back({k * 0.25, 0.25, k % 4 == 0 ? 0 : 3, k % 4 == 0 ? 1.f : 0.5f});
      song.patterns = {a, b2}; song.placements = {{0, 0}, {2, 0}, {4, 1}, {5, 1}, {6, 0}};
    }
    { const int m = mixer_.claimMidi(); if (m >= 0 && mixer_.onAddMidi) mixer_.onAddMidi(m); }
    e->setDrumSong(0, song);
    e->midiChannel(0).armed = true;
    if (midiWin_) { midiWin_->setSize(1400, 820); midiWin_->content().selectPad(3); }
  }
  if (name == "drums-rec") {  // test hook: pad hits while recording become notes (timeline, then a pattern); %TEMP%/airdaw-drumrec.txt
    { const int m = mixer_.claimMidi(); if (m >= 0 && mixer_.onAddMidi) mixer_.onAddMidi(m); }
    e->setDrumSong(0, {});
    e->midiChannel(0).armed = true;
    auto out = std::make_shared<juce::String>();
    auto dump = [this, out](const char* what) {
      auto* en = bridge_.engine();
      *out << what << " mode=" << en->drumSong(0).mode << " timeline=" << (int)en->drumSong(0).timeline.size();
      for (auto& n : en->drumSong(0).timeline) *out << " [" << n.beat << " p" << n.pad << " v" << n.vel << "]";
      for (auto& p : en->drumSong(0).patterns) { *out << " | " << juce::String(p.name) << ":"; for (auto& n : p.notes) *out << " [" << n.beat << " p" << n.pad << "]"; }
      *out << " placements=" << (int)en->drumSong(0).placements.size() << "\n";
    };
    // not recording: nothing is written
    ui::recordDrumHit(*e, 0, 0, 1.f, 1000, 0.25, 0);
    dump("stopped");
    e->transport().seek(0); e->transport().record();
    juce::Timer::callAfterDelay(300, [this, dump, out] {
      auto* en = bridge_.engine(); auto& tr = en->transport();
      const double sr = en->sampleRate();  // 120 BPM: a beat is half a second
      ui::recordDrumHit(*en, 0, 0, 1.f, (juce::int64)(sr * 0.5 * 1.03), 0.25, 0);  // just after beat 1: snaps to 1
      ui::recordDrumHit(*en, 0, 1, 0.5f, (juce::int64)(sr * 0.5 * 2.6), 0.0, 0);    // unquantised: 2.6
      dump("timeline");
      auto s2 = en->drumSong(0); s2.mode = airdaw::DrumSong::Patterns; s2.patterns.clear(); s2.placements.clear(); en->setDrumSong(0, s2);
      ui::recordDrumHit(*en, 0, 3, 0.8f, (juce::int64)(sr * 0.5 * 9.24), 0.25, 0);  // bar 3, beat 1.25 of it: makes a placement
      ui::recordDrumHit(*en, 0, 3, 0.8f, (juce::int64)(sr * 0.5 * 10.0), 0.25, 0);  // same placement, beat 2
      dump("patterns");
      tr.stop();
      juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("airdaw-drumrec.txt").replaceWithText(*out);
    });
  }
  if (name == "scale60") { T().scalePct = 60; T().changed(); runScenario("takes"); }  // test hook: the window at 60 %
  if (name == "split" || name == "split-fold" || name == "split-listen") {  // test hook: the insert panel's divider (tall panel; mixer folded; Listen)
    inserts_.show(0, 0);
    insHeight_ = name == "split" ? 420 : 900; lastDragIns_ = true; mixerFolded_ = name == "split-fold";
    if (name == "split-listen") setListen(true);
    resized();
  }
  if (name == "mixfull") { runScenario("takes"); for (int i = 0; i < 6; ++i) mixer_.claimTrack(); mixer_.setFull(true); resized(); }  // test hook: Mixer full screen, 14 tracks
  if (name == "loopdrag") {  // test hook: a new project, Loop on, then drag the region's left edge (simulated mouse); %TEMP%/airdaw-loopdrag.txt
    transport(ui::TransportKeys::Loop);
    overview_.sync();
    auto src = juce::Desktop::getInstance().getMainMouseSource();
    const auto now = juce::Time::getCurrentTime();
    auto ev = [&](juce::Point<float> p, juce::Point<float> down, bool dragged) {
      return juce::MouseEvent(src, p, juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier), 1.f, 0.f, 0.f, 0.f, 0.f, &overview_, &overview_, now, down, now, 1, dragged);
    };
    auto& tr = e->transport();
    juce::String o; o << "loop " << (juce::int64)tr.loopIn.load() << ".." << (juce::int64)tr.loopOut.load() << " len " << overview_.lengthSamples() << "\n";
    for (float dx : {1.f, -3.f}) {
      const float x0 = overview_.xAtPublic((double)tr.loopIn.load()) + dx, y = overview_.barCentreY();
      const juce::Point<float> d(x0, y);
      overview_.mouseDown(ev(d, d, false)); overview_.mouseDrag(ev({x0 + 160.f, y}, d, true)); overview_.mouseUp(ev({x0 + 160.f, y}, d, true));
      o << "grab at edge" << (dx > 0 ? "+1" : "-3") << " px, drag 160 px: loop " << (juce::int64)tr.loopIn.load() << ".." << (juce::int64)tr.loopOut.load() << "\n";
      tr.loopIn = 0; overview_.sync();
    }
    {  // drag inside the region: it moves, snapped to bars, keeping its length
      const float xm = (overview_.xAtPublic((double)tr.loopIn.load()) + overview_.xAtPublic((double)tr.loopOut.load())) / 2.f, y = overview_.barCentreY();
      const juce::Point<float> d(xm, y);
      overview_.mouseDown(ev(d, d, false)); overview_.mouseDrag(ev({xm + 130.f, y}, d, true)); overview_.mouseUp(ev({xm + 130.f, y}, d, true));
      o << "move by dragging inside 130 px: loop " << (juce::int64)tr.loopIn.load() << ".." << (juce::int64)tr.loopOut.load()
        << " (bar = " << (juce::int64)(e->sampleRate() * 2.0) << " samples)\n";
      overview_.sync();
      const float xc = (overview_.xAtPublic((double)tr.loopIn.load()) + overview_.xAtPublic((double)tr.loopOut.load())) / 2.f;
      const juce::Point<float> c(xc, y);
      overview_.mouseDown(ev(c, c, false)); overview_.mouseUp(ev(c, c, false));
      o << "click inside: seek request " << (juce::int64)tr.seekReq.load() << ", loop unchanged " << (juce::int64)tr.loopIn.load() << "\n";
    }
    {  // across a tempo change: from bar 5 on, 60 BPM in 3/4. A 4-bar loop dragged over it keeps 4 bars.
      e->setTempoMap({{5, 60.f, 3}});
      tr.loopIn = 0; tr.loopOut = (juce::int64)(e->sampleRate() * 8.0); overview_.sync();
      const float y = overview_.barCentreY();
      for (float dx : {150.f, 400.f}) {
        tr.loopIn = 0; tr.loopOut = (juce::int64)(e->sampleRate() * 8.0); overview_.sync();
        const float xm = (overview_.xAtPublic(0.0) + overview_.xAtPublic((double)tr.loopOut.load())) / 2.f;
        const juce::Point<float> d(xm, y);
        overview_.mouseDown(ev(d, d, false)); overview_.mouseDrag(ev({xm + dx, y}, d, true)); overview_.mouseUp(ev({xm + dx, y}, d, true));
        o << "tempo change at bar 5 (60 BPM 3/4), moved " << dx << " px: loop " << juce::String((double)tr.loopIn.load() / e->sampleRate(), 3) << " s .. "
          << juce::String((double)tr.loopOut.load() / e->sampleRate(), 3) << " s\n";
      }
      e->setTempoMap({});
    }
    juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("airdaw-loopdrag.txt").replaceWithText(o);
  }
  if (name == "vst3scan") {  // test hook: scan for VST3s, put an instrument on MIDI track 1, play a note; %TEMP%/airdaw-vst3.txt
    snapHoldUntil_ = juce::Time::getMillisecondCounter() + 120000;
    auto out = std::make_shared<juce::String>();
    const double t0 = juce::Time::getMillisecondCounterHiRes();
    juce::Component::SafePointer<MainComponent> sp(this);
    PluginCatalog::get().scan([sp, out, t0](int found, juce::StringArray failed) {
      if (!sp) return;
      auto& cat = PluginCatalog::get();
      *out << "scan: " << found << " plugins in " << juce::String((juce::Time::getMillisecondCounterHiRes() - t0) / 1000.0, 1) << " s, failed " << failed.size() << "\n";
      *out << "effects:"; for (auto& d : cat.effects()) *out << " [" << d.manufacturerName << " / " << d.name << "]"; *out << "\n";
      *out << "instruments:"; for (auto& d : cat.instruments()) *out << " [" << d.manufacturerName << " / " << d.name << "]"; *out << "\n";
      auto* e = sp->bridge_.engine();
      const int m = sp->mixer_.claimMidi();
      if (e && m >= 0) {
        sp->mixer_.onAddMidi(m);
        e->setMidiKind(m, airdaw::kMidiInstrument);
        juce::PluginDescription pick; bool have = false;
        for (const char* want : {"Annulus", "Xenia", "Vavra", "MODO BASS 2"})
          for (auto& d : cat.instruments()) if (!have && d.name.containsIgnoreCase(want)) { pick = d; have = true; }
        if (have) {
          juce::String err;
          auto inst = Vst3Insert::load(juce::File(pick.fileOrIdentifier), e->sampleRate(), e->maxBlock(), err, cat.severalInFile(pick) ? pick.name : juce::String());
          *out << "load " << pick.name << ": " << (inst ? "ok" : "FAILED " + err) << (inst ? ", latency " + juce::String(inst->latencySamples()) : juce::String()) << "\n";
          if (inst) e->setInstrument(m, std::move(inst));
          { airdaw::DrumSong t; t.timeline = {{0.0, 1.0, 60, 0.9f}, {1.0, 1.0, 64, 0.9f}, {2.0, 2.0, 67, 0.9f}}; e->setDrumSong(m, t); }
          e->hitPad(m, 60, 0.9f);
          auto peak = std::make_shared<float>(0.f);
          for (int k = 1; k <= 70; ++k)
            juce::Timer::callAfterDelay(k * 20, [sp, peak, m] { if (sp) if (auto* en = sp->bridge_.engine()) *peak = juce::jmax(*peak, en->midiChannel(m).meter.peakL.load(), en->master().meter.peakL.load()); });
          juce::Timer::callAfterDelay(1500, [sp, out, m, peak] {
            if (!sp) return; auto* en = sp->bridge_.engine(); if (!en) return;
            *out << "loudest while the note is held (track or master): " << juce::String(*peak, 4) << ", plugin delay " << (juce::int64)en->pluginDelay()
                 << ", audio callbacks " << (int)sp->bridge_.callbacks.load()
                 << ", device buffer " << sp->bridge_.bufferSamples() << ", plugins prepared for " << en->maxBlock() << "\n";
            en->hitPad(m, 60, 0.f);
            if (sp->midiWinTrack_ != m) sp->showMidi(m);
            juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("airdaw-vst3.txt").replaceWithText(*out);
            sp->snapHoldUntil_ = juce::Time::getMillisecondCounter() + 1500;
          });
          return;
        }
      }
      juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("airdaw-vst3.txt").replaceWithText(*out);
      sp->snapHoldUntil_ = 0;
    });
  }
  if (name == "dropouts") {  // test hook: the audio callback made too slow; the warning shown -> %TEMP%/airdaw-dropouts.txt
    snapHoldUntil_ = juce::Time::getMillisecondCounter() + 9000;
    juce::Timer::callAfterDelay(4000, [this] { bridge_.testStallMs = 40; });
    juce::Timer::callAfterDelay(7500, [this] {
      bridge_.testStallMs = 0;
      juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("airdaw-dropouts.txt").replaceWithText(notice_ + "\n");
    });
  }
  if (name.startsWith("perf")) {  // test hook: CPU use over 4 s (UI thread, whole process), the main timer's cost, a full paint
    // variants: perf-hw (Hardware look), perf-listen (Listen mode), perf-nodock (no meter dock), perf-play (playing)
    if (name.contains("-gs")) { T().applyPreset("garage"); applyTheme(); }
    else if (name.contains("-hw2")) { T().applyPreset("hardware2"); applyTheme(); }
    else if (name.contains("-hw")) { T().applyPreset("hardware"); applyTheme(); }
    if (name.contains("-listen")) setListen(true);
    if (name.contains("-nodock")) { dockShown_ = false; resized(); }
    if (name.contains("-play")) e->transport().playing = true;
    if (name.contains("-slow")) { uiSlow_ = true; uiSlowLocked_ = true; }  // the slow-computer update rate
    if (name.contains("-tone")) bridge_.testTone = true;  // moving meters (the test tone into track 1)
    perfSum_ = perfMax_ = 0; perfN_ = 0;
    snapHoldUntil_ = juce::Time::getMillisecondCounter() + 6500;
    juce::Timer::callAfterDelay(1500, [this, name] {
      const double ui0 = cpuMsThisThread(), pr0 = cpuMsProcess(), w0 = juce::Time::getMillisecondCounterHiRes();
      perfSum_ = perfMax_ = 0; perfN_ = 0; perfSkipped_ = 0;
      juce::Timer::callAfterDelay(4000, [this, name, ui0, pr0, w0] {
      const double wall = juce::Time::getMillisecondCounterHiRes() - w0;
      const double ui = (cpuMsThisThread() - ui0) / wall * 100.0, pr = (cpuMsProcess() - pr0) / wall * 100.0;
      const double t0 = juce::Time::getMillisecondCounterHiRes();
      auto img = createComponentSnapshot(getLocalBounds(), true, 1.f);
      const double paint = juce::Time::getMillisecondCounterHiRes() - t0;
      juce::String o; o << name << ": UI thread " << juce::String(ui, 1) << " % of a core, process " << juce::String(pr, 1) << " %; timer avg "
                        << juce::String(perfSum_ / juce::jmax(1, perfN_), 2) << " ms, max " << juce::String(perfMax_, 2) << " ms over " << perfN_
                        << " ticks" << (uiSlow_ ? " (slow: " + juce::String(perfSkipped_) + " skipped)" : juce::String())
                        << "; full paint " << juce::String(paint, 1) << " ms\n";
      juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("airdaw-perf.txt").appendText(o);
      });
    });
  }
  if (name == "chain") {  // test hook: track 1's chain saved to a temp preset, loaded onto track 2 (old plugin replaced)
    e->setInsert(0, 0, "ToTape8"); e->setInsert(0, 1, "Galactic"); e->track(0).chainMix = 0.7f;
    e->setInsert(1, 3, "Density2");
    const auto f = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("Vocal chain.airchain");
    f.replaceWithText(juce::String(airdaw::chainToJson(*e, 0)));
    inserts_.show(1, -1); inserts_.loadChain(f); f.deleteFile();
  }
  if (name == "cloud") {  // test hook: a project copied twice into a fake synced folder (2nd: up to date), stale auto-save pruned
    const auto t = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("airdaw_cloudtest");
    t.deleteRecursively();
    const auto src = t.getChildFile("src").getChildFile("Song"), drive = t.getChildFile("drive");
    src.getChildFile("audio").createDirectory(); src.getChildFile("autosave").createDirectory(); drive.createDirectory();
    src.getChildFile("Song.airdaw").replaceWithText("{}");
    src.getChildFile("audio").getChildFile("take 1.wav").replaceWithText(juce::String::repeatedString("x", 100000));
    src.getChildFile("autosave").getChildFile("Song_autosave_2.airdaw").replaceWithText("{}");
    const auto stale = drive.getChildFile("AirDAW/Song/autosave/Song_autosave_1.airdaw");
    stale.getParentDirectory().createDirectory(); stale.replaceWithText("{}");
    cloudDir_ = drive; cloudOn_ = true;
    cloud_.request(src, drive);
    juce::Timer::callAfterDelay(600, [this, src, drive] { cloud_.request(src, drive); });
    showAudioSettings();
    settings_->scrollToBottom();
  }
  if (name == "plugins-install") {  // test hook: a local feed with a different build, check + install (no network)
    const auto dir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("airdaw-test-feed");
    const auto dll = juce::File(juce::SystemStats::getEnvironmentVariable("AIRDAW_TEST_FXLIB", {}));
    dir.deleteRecursively(); dir.createDirectory();
    const auto sha = juce::SHA256(dll).toHexString();
    juce::String names; for (auto& n : {"ToTape8", "DemoVerb1", "DemoClip2"}) names << (names.isEmpty() ? "" : ", ") << "\"" << n << "\"";
    const auto manifest = "{\"format\": \"airdaw-fxlib\", \"api\": 1, \"build\": \"local-test\", \"sha256\": \"" + sha + "\", \"effects\": [" + names + "]}";
    dir.getChildFile("manifest.json").replaceWithText(manifest);
    { juce::ZipFile::Builder zb; zb.addFile(dll, 9, "AirwindowsFX.dll"); zb.addFile(dir.getChildFile("manifest.json"), 9, "manifest.json");
      juce::FileOutputStream os(dir.getChildFile("AirwindowsFX-win64.zip")); zb.writeToStream(os, nullptr); }
    const auto url = [&](const char* f) { return juce::URL(dir.getChildFile(f)).toString(false); };
    dir.getChildFile("releases.json").replaceWithText("[{\"tag_name\": \"airwindows-local-test\", \"draft\": false, \"assets\": ["
        "{\"name\": \"manifest.json\", \"browser_download_url\": \"" + url("manifest.json") + "\"}, "
        "{\"name\": \"AirwindowsFX-win64.zip\", \"browser_download_url\": \"" + url("AirwindowsFX-win64.zip") + "\"}]}]");
    props_->setValue("plugins.feed", url("releases.json"));
    togglePluginsPanel();
    pluginsPanel_.check();
    juce::Component::SafePointer<MainComponent> sp(this);
    juce::Timer::callAfterDelay(2500, [sp] { if (sp) sp->pluginsPanel_.installForTest(); });
  }
  if (name == "display-all") { display_.setAllOpen(true); toggleDisplayPanel(); }
  if (name == "inserts-rack") { T().inserts = "rack"; inserts_.show(0, 0); inserts_.show(0, 1); }  // test hook: rack look
  if (name == "remove-track") clearAndHideTrack(1);  // test hook: Snare removed (what "Remove" in the dialog does)
  if (name.startsWith("look-")) {  // test hook: a preset (eras / classics), panel open on the Look section
    T().applyPreset(name.fromFirstOccurrenceOf("look-", false, false)); T().changed();
    toggleDisplayPanel();
  }
  if (name == "hw-listen") { T().applyPreset("hardware"); applyTheme(); setListen(true); }
  if (name == "gs-listen") { T().applyPreset("garage"); applyTheme(); setListen(true); }
  if (name == "hw2-listen") { T().applyPreset("hardware2"); applyTheme(); setListen(true); }  // test hook: the Hardware look's big master
  if (name.startsWith("lookx-")) { T().applyPreset(name.fromFirstOccurrenceOf("lookx-", false, false)); applyTheme(); }  // test hook: a preset, no panel
  if (name == "blue") { T().hue = 215.f; applyTheme(); }
  if (name == "glow-off") { T().glow = 0.f; applyTheme(); }
  if (name == "ambient-play") deck_.previewAmbient(1);  // test hook: the transport's light as if playing / recording (nothing plays)
  if (name == "ambient-rec") deck_.previewAmbient(2);
  if (name == "keys-lit") e->transport().loopOn = true;  // test hook: an engaged transport key with keys on both sides
  if (name == "nodock") { dockShown_ = false; }
  if (name == "pin-views") { setListen(true); tools_.addToSuite("history", 0); tools_.removeFromSuite("stereo", 0); setListen(false); }  // test hook: Listen's pins don't touch the main view
  if (name == "arrange") {  // the same calls the drag-and-drop makes: history into the suite, RTA out, Target minimised
    setListen(true);
    tools_.addToSuite("history", 1);
    tools_.removeFromSuite("rta", 0);
    tools_.toggleMinimised("target");
  }
  if (name == "many-inserts") {  // test hook: a chain longer than the old 8 slots
    const char* fx[] = {"Console7Channel", "Pressure5", "Density3", "ToTape8", "Galactic3", "ADClip8", "Density2", "Pressure5",
                        "ToTape8", "Console7Buss", "Density3", "ADClip8"};
    for (int s = 0; s < 12; ++s) e->setInsert(0, s, fx[s]);
    T().inserts = "rack"; inserts_.show(0, -1);
  }
  if (name == "duplicate") { e->track(4).inputL = 0; e->track(4).inputR = 1; e->track(4).inputMix = true; duplicateTrack(4); }  // test hook: Bass DI (In 1+2) copied after itself
  if (name == "strip-order") { mixer_.moveStrip(0, 3, true); mixer_.moveStrip(102, 100, false); }  // test hook: Kick after OH R, Bus 3 first
  if (name == "parallel") {  // test hook: ToTape8 in parallel with Density3 on Bass DI, the chain at 60 % wet
    if (auto* fx = e->insertAt(4, 2)) fx->setParallel(true);
    e->track(4).chainMix = 0.6f;
    inserts_.show(4, -1);
  }
  if (name == "fullscreen") ui::fullscreen::set(true);  // test hook
  if (name == "tempo-map") {  // test hook: tempo / time-signature changes on the bar ruler, the list as a child
    e->metronome().bpm = 120.f; e->metronome().beatsPerBar = 4;
    e->setTempoMap({{5, 140.f, 4}, {9, 96.f, 3}, {13, 120.f, 7}});
    auto list = std::make_unique<ui::TempoList>(ctx_);
    list->setBounds(dock_.getX() + 40, dock_.getY() - 200, 520, list->preferredHeight());
    addAndMakeVisible(*list); testOverlay_ = std::move(list);
  }
  if (name == "meter-info") {  // test hook: the meter's (i) panel, as a child so the picture shows it
    testOverlay_ = std::make_unique<ui::HitMeterInfo>();
    addAndMakeVisible(*testOverlay_);
    testOverlay_->setBounds(testOverlay_->getBounds().withPosition(dock_.getX() + 360, dock_.getY() - 300));
  }
  if (name == "widetools") { for (auto& id : tools_.suite()) tools_.setWidth(id, 1500); dock_.rebuildSuite(); }  // every tool dragged too wide
  if (name == "widemeter") dock_.setMeterWidth(1300);  // meter dragged most of the way across
  if (name == "fullmeter") dock_.setMeterWidth(5000);  // all the way
  if (name == "foldmeter") dock_.setMeterWidth(1580);  // two tools folded into tabs, one still open
  if (name == "reference") {  // decode a 44.1 kHz reference into the 96 kHz engine; nothing is played aloud
    auto f = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("airdaw_ref_test.wav");
    { airdaw::WavWriter w; w.open(f.getFullPathName().toStdString(), 2, 44100);
      std::vector<float> s(2 * 441000); const float a = std::pow(10.f, -18.f / 20.f);
      for (size_t i = 0; i < 441000; ++i) s[2 * i] = s[2 * i + 1] = a * (float)std::sin(2.0 * 3.14159265358979 * 1000.0 * (double)i / 44100.0);
      w.write(s.data(), 441000); w.close(); }
    decodeReference(f, false);
    e->monitor().mono = true; e->monitor().solo = airdaw::Monitor::Side;  // show lit monitor buttons
    e->monitor().refSync = true; e->track(0).polarity = true; e->bus(1).polarity = true;  // lit Sync and polarity buttons
    snapshotLevels_ = true;  // synthetic side-by-side levels: mix quieter than the reference
    ctx_.mixLevels = {-15.2f, -14.1f, -14.6f, -1.3f}; ctx_.refLevels = {-8.9f, -9.4f, -9.6f, 0.2f}; ctx_.refLive = true;
    tools_.addToSuite("reference", 0);
    setListen(true);
  }
  if (name == "comp") {  // test hook: a full take on Kick, 3 loop passes over a chorus, pass 2 comped into it
    const double sr = e->sampleRate();
    const auto dir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("airdaw-comp-test");
    dir.deleteRecursively(); dir.createDirectory();
    auto wav = [&](const juce::String& n, float amp, double sec, double hz) {
      const auto f = dir.getChildFile(n);
      airdaw::WavWriter w; w.open(f.getFullPathName().toStdString(), 1, (int)sr);
      std::vector<float> x((size_t)(sec * sr));
      for (size_t i = 0; i < x.size(); ++i) x[i] = amp * (float)std::sin(2.0 * 3.14159265 * hz * (double)i / sr) * (0.6f + 0.4f * (float)std::sin((double)i / sr * 3.0));
      w.write(x.data(), x.size()); w.close();
      return f.getFullPathName().toStdString();
    };
    const auto li = (juce::int64)(12.0 * sr), lo = (juce::int64)(20.0 * sr);
    const int base = e->addTake(0, wav("full.wav", 0.3f, 30.0, 110.0), 0);
    e->setActiveTake(0, base);
    int pass2 = -1;
    for (int k = 0; k < 3; ++k) { const int i = e->addTake(0, wav("pass" + juce::String(k + 1) + ".wav", 0.5f + 0.2f * k, 8.0, 110.0), li); if (k == 1) pass2 = i; }
    auto& tr = e->transport(); tr.loopIn = li; tr.loopOut = lo; tr.loopOn = true;
    e->setCompSection(0, li, lo, e->takeAt(0, pass2));
    e->compCrossfadeMs = 10.f;
    ctx_.viewTrack = 0;
  }
  if (name == "midilearn" || name == "midimap") {  // simulated controllers (no MIDI device is opened in snapshot runs)
    auto cc = [this](const char* dev, int n, int v) { midi_->inject(dev, juce::MidiMessage::controllerEvent(1, n, v)); };
    midi_->setLearning(true);
    midi_->arm("ch.0.fader"); cc("KeyLab mkII", 21, 40);                        // fixed knob, fader sits at 0 dB
    midi_->setLearning(false);
    for (int v : {60, 80, 90, 100, 104}) cc("KeyLab mkII", 21, v);           // picks up when it passes 0 dB, then follows
    midi_->setLearning(true);
    midi_->arm("ch.1.pan"); for (int i = 0; i < 12; ++i) cc("nanoKONTROL2", 16, 65);  // endless knob: detected as relative
    // Arturia-style endless knobs: accelerating steps without exact repeats (centre 64), and centre-16 steps.
    midi_->arm("ch.2.trim"); for (int v : {65, 66, 67, 66, 68, 67, 69, 66, 65, 66, 67, 68}) cc("Arturia MiniLab 3", 74, v);
    midi_->arm("ch.3.fader"); for (int v : {15, 14, 15, 15, 13, 14, 15, 14, 15, 15}) cc("Arturia MiniLab 3", 71, v);
    // Arturia MiniLab: a step then the centre for every click (65, 64, 65, 64 ...), as seen in a user's log.
    midi_->arm("ch.4.trim"); for (int i = 0; i < 9; ++i) { cc("Arturia MINILAB", 7, 65); cc("Arturia MINILAB", 7, 64); }
    // A mapping saved earlier as a fixed knob (learned from a sweep) corrects itself on that pattern.
    midi_->arm("ch.5.trim"); for (int v : {40, 41, 42, 43}) cc("Arturia MINILAB", 76, v);
    midi_->setLearning(false);
    for (int i = 0; i < 9; ++i) { cc("Arturia MINILAB", 76, 65); cc("Arturia MINILAB", 76, 64); }
    midi_->setLearning(true);
    midi_->arm("transport.play"); midi_->inject("Samson Graphite", juce::MidiMessage::noteOn(10, 36, (juce::uint8)100));
    midi_->arm("mon.mono"); cc("nanoKONTROL2", 41, 127);
    midi_->arm("fx.0.0.0"); cc("KeyLab mkII", 22, 64);
    midi_->arm("ch.2.mute");  // left armed: "Move a controller..."
    if (name == "midimap") showMidiMappings();
  }
  if (name == "listen-light" || name == "listen-light-nometer") {  // test hook: Listen mode with the plugin's own (light) view
    if (name == "listen-light") {
      if (props_->getValue("meterPath").isEmpty()) props_->setValue("meterPath", R"(C:\Program Files\Common Files\VST3\Meter.vst3\Contents\x86_64-win\Meter.vst3)");
      loadMeter(juce::File(props_->getValue("meterPath")), true);
    }
    setListen(true); dock_.setDark(false);
  }
  if (name == "listen") {
    ctx_.notes.items = {{12.0, "vocal too loud in chorus"}, {31.5, "check bass at the drop"}};  // in memory only
    setListen(true);
  }
  resized();
}

void MainComponent::takeSnapshot(const juce::File& png, const juce::String& scenario) {
  juce::Timer::callAfterDelay(1500, [this, png, scenario] {
    runScenario(scenario);
    juce::Timer::callAfterDelay(scenario == "plugins-install" || scenario == "plugins-check" ? 12000 : scenario.startsWith("quit-clean") || scenario == "quit-ask-mix" ? 5000 : 1500,
                                [this, png, scenario] { snapshotWhenDone(png, scenario, 0); });
  });
}

// An export in progress: wait for it (up to 5 minutes), then take the picture.
void MainComponent::snapshotWhenDone(const juce::File& png, const juce::String& scenario, int waited) {
  if ((exportJob_ || juce::Time::getMillisecondCounter() < snapHoldUntil_) && waited < 600) {
    juce::Timer::callAfterDelay(500, [this, png, scenario, waited] { snapshotWhenDone(png, scenario, waited + 1); });
    return;
  }
  juce::Component* top = getTopLevelComponent();
  if (pluginInfo_ && pluginInfo_->isVisible()) top = pluginInfo_.get();  // "info" scenario: picture the About window
  if (midiWindow_ && midiWindow_->isVisible()) top = midiWindow_.get();
  if (settings_ && settings_->isVisible()) top = settings_.get();  // "settings" scenario: the Audio window
  if (exportWin_ && exportWin_->isVisible()) top = exportWin_.get();  // "exportdlg": the Export window
  if (importWin_ && importWin_->isVisible()) top = importWin_.get();  // "import": the Import window
  if (midiWin_ && midiWin_->isVisible()) top = midiWin_.get();  // "drums": a MIDI track's window
  if (askInSnapshot_) {  // "quit-ask": picture the question
    askInSnapshot_ = false;
    if (auto* m = juce::Component::getCurrentlyModalComponent()) top = m;
  }
  auto img = top->createComponentSnapshot(top->getLocalBounds(), true, 1.f);
  png.deleteFile();
  juce::FileOutputStream out(png);
  juce::PNGImageFormat().writeImageToStream(img, out);
  out.flush();
  juce::JUCEApplication::getInstance()->systemRequestedQuit();
}

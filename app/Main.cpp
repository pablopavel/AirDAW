#include <juce_gui_basics/juce_gui_basics.h>
#include "ErrorLog.h"
#include "MainComponent.h"
#include "PluginCatalog.h"
#include "ui/AppIcon.h"
#include "ui/FullScreen.h"

// Command line:
//   AirDAW.exe <project.airdaw>   open that project (what Explorer passes on double-click / "Open with").
//   --snapshot <file.png> [--scenario <name>] [--size <W>x<H>]   test hook: set up a UI state, save a picture, quit.
//   --render-icon <folder>   write the application icon PNGs (resources/icon) and quit.
//   --crash-test / --oom-test   test hooks (with --snapshot): crash on purpose, or throw out-of-memory in a UI callback,
//   to check the error log.

// The first argument that names an existing .airdaw file (Explorer quotes paths with spaces).
static juce::File projectArg(const juce::String& commandLine) {
  juce::StringArray a; a.addTokens(commandLine, true);
  for (auto t : a) {
    t = t.trim().unquoted();
    const juce::File f = juce::File::isAbsolutePath(t) ? juce::File(t) : juce::File::getCurrentWorkingDirectory().getChildFile(t);
    if (f.hasFileExtension("airdaw") && f.existsAsFile()) return f;
  }
  return {};
}

class AirDawApp : public juce::JUCEApplication {
 public:
  const juce::String getApplicationName() override { return "AirDAW"; }
  const juce::String getApplicationVersion() override { return "0.1.0"; }
  // One AirDAW at a time (two would fight over the ASIO driver): opening another project from Explorer hands it to the
  // running window. Snapshot test runs are separate instances.
  bool moreThanOneInstanceAllowed() override {
    return getCommandLineParameters().contains("--snapshot") || getCommandLineParameters().contains("--render-icon")
        || getCommandLineParameters().contains("--vst3-describe");
  }
  void anotherInstanceStarted(const juce::String& commandLine) override {
    if (!window_) return;
    window_->toFront(true);
    const auto f = projectArg(commandLine);
    if (f != juce::File()) window_->content->openFromOtherInstance(f);
  }
  void initialise(const juce::String&) override {
    const auto args = getCommandLineParameterArray();
    auto arg = [&](const char* key) { const int i = args.indexOf(key); return i >= 0 && i + 1 < args.size() ? args[i + 1] : juce::String(); };
    const juce::String snap = arg("--snapshot"), size = arg("--size");
    if (const auto plugin = arg("--vst3-describe"); plugin.isNotEmpty()) {  // the plugin scan's helper run (PluginCatalog)
      setApplicationReturnValue(PluginCatalog::describe(juce::File(plugin), juce::File(arg("--out"))) ? 0 : 1);
      quit(); return;
    }
    if (const auto iconDir = arg("--render-icon"); iconDir.isNotEmpty()) {
      setApplicationReturnValue(ui::renderAppIcons(juce::File::getCurrentWorkingDirectory().getChildFile(iconDir)) ? 0 : 1);
      quit(); return;
    }
    errlog::start(snap.isNotEmpty(), getApplicationVersion());
    window_ = std::make_unique<Window>(snap.isNotEmpty());
    if (size.containsChar('x')) window_->setSize(size.upToFirstOccurrenceOf("x", false, false).getIntValue(),
                                                 size.fromFirstOccurrenceOf("x", false, false).getIntValue());
    if (const auto f = projectArg(getCommandLineParameters()); f != juce::File()) window_->content->openOnStart(f);
    if (snap.isNotEmpty()) window_->content->takeSnapshot(juce::File(snap), arg("--scenario"));
    else window_->setFull(true);  // opens full screen (Esc or the Full key leaves it)
    if (snap.isNotEmpty() && args.contains("--crash-test"))
      juce::Timer::callAfterDelay(800, [] { errlog::line("crash test: writing through a null pointer"); volatile int* p = nullptr; *p = 1; });
    if (snap.isNotEmpty() && args.contains("--oom-test"))  // out of memory in a UI callback: reported, AirDAW keeps running
      juce::Timer::callAfterDelay(800, [] { static bool done = false; if (done) return; done = true; errlog::line("oom test: throwing std::bad_alloc"); throw std::bad_alloc(); });
  }
  void shutdown() override {
    ui::fullscreen::isOn = [] { return false; }; ui::fullscreen::set = [](bool) {};
    const bool ran = window_ != nullptr;
    window_.reset();
    if (ran) errlog::stop();
  }
  // An error thrown in a UI callback and not handled there (e.g. out of memory): logged; AirDAW keeps running.
  void unhandledException(const std::exception* e, const juce::String& file, int line) override {
    const bool oom = dynamic_cast<const std::bad_alloc*>(e) != nullptr;
    errlog::line(juce::String("Error caught: ") + (oom ? "out of memory" : e ? e->what() : "unknown error") + " (" + juce::File(file).getFileName() + ":" + juce::String(line) + ")");
    static juce::uint32 lastShown = 0;
    const auto now = juce::Time::getMillisecondCounter();
    if (now - lastShown < 10000 || !window_) return;  // one message, not one per repaint
    lastShown = now;
    juce::AlertWindow::showAsync(juce::MessageBoxOptions().withIconType(juce::MessageBoxIconType::WarningIcon)
        .withTitle(oom ? "Out of memory" : "Something went wrong")
        .withMessage(oom ? "The computer ran out of memory for what AirDAW was doing. Save your project, then close other programs or "
                           "remove unused takes. The details are in the error log (Project > Error log)."
                         : "AirDAW hit an error and stopped what it was doing. Save your project. The details are in the error log "
                           "(Project > Error log).")
        .withButton("OK", 0), nullptr);
  }
  // Close button, Alt+F4, Cmd+Q, logout: asks first when there is recorded audio that was never saved.
  void systemRequestedQuit() override {
    if (window_ && window_->content) window_->content->requestQuit([] { quit(); });
    else quit();
  }

 private:
  struct Window : juce::DocumentWindow {
    explicit Window(bool snapshot) : DocumentWindow("AirDAW", juce::Colours::black, allButtons) {
      setUsingNativeTitleBar(true);
      content = new MainComponent(snapshot);
      setContentOwned(content, false);
      setResizable(true, false);
      setResizeLimits(1024, 600, 16000, 10000);  // small laptop screens (1024 x 600) fit
      auto area = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay()->userArea;
      centreWithSize(juce::jmin(1760, area.getWidth() * 92 / 100), juce::jmin(1060, area.getHeight() * 92 / 100));
      setVisible(true);
      ui::fullscreen::isOn = [this] { return full_; };
      ui::fullscreen::set = [this](bool on) { setFull(on); };
    }
    // Full screen: the window is recreated without a frame and covers the whole display it is on. Unlike JUCE's kiosk
    // mode it stays when another window or monitor takes the focus.
    void setFull(bool on) {
      if (on == full_) return;
      if (on) {
        restoreMax_ = isFullScreen();  // maximised (native title bar)
        if (restoreMax_) setFullScreen(false);
        restore_ = getBounds();
        const auto* d = juce::Desktop::getInstance().getDisplays().getDisplayForRect(getScreenBounds());
        full_ = true;
        recreateDesktopWindow();
        if (d) setBounds(d->totalArea);
      } else {
        full_ = false;
        recreateDesktopWindow();
        setBounds(restore_);
        if (restoreMax_) setFullScreen(true);
      }
      toFront(true);
      if (content) content->grabKeyboardFocus();
    }
    int getDesktopWindowStyleFlags() const override {
      return full_ ? juce::ComponentPeer::windowAppearsOnTaskbar : DocumentWindow::getDesktopWindowStyleFlags();
    }
    void closeButtonPressed() override { juce::JUCEApplication::getInstance()->systemRequestedQuit(); }
    MainComponent* content = nullptr;
   private:
    bool full_ = false, restoreMax_ = false;
    juce::Rectangle<int> restore_;
  };
  std::unique_ptr<Window> window_;
};
START_JUCE_APPLICATION(AirDawApp)

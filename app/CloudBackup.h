// Cloud backup: after a save or an auto-save, the project folder is copied into a folder that a sync app uploads
// (Google Drive for desktop's "My Drive", OneDrive, Dropbox ...):  <cloud folder>/AirDAW/<project>/.
// Only files that changed are copied (size or time differ), on a background thread, so saving never waits on it.
// Files deleted from the project stay in the cloud copy (it is a backup), except old auto-saves, which follow the
// project's autosave folder (it keeps the last 10).
#pragma once
#include <juce_core/juce_core.h>
#include <functional>
#include <mutex>

class CloudBackup : private juce::Thread {
 public:
  CloudBackup() : juce::Thread("AirDAW cloud backup") {}
  ~CloudBackup() override { stopThread(15000); }

  // Called on the message thread after each copy: ok, and a one-line summary.
  std::function<void(bool ok, juce::String)> onDone;

  // Asks for a copy of this project folder into cloudRoot (the newest request wins if one is still running).
  void request(const juce::File& projectDir, const juce::File& cloudRoot) {
    { std::lock_guard<std::mutex> l(m_); pendingDir_ = projectDir; pendingRoot_ = cloudRoot; pending_ = true; }
    if (!isThreadRunning()) startThread(juce::Thread::Priority::low);
    notify();
  }
  bool busy() const { std::lock_guard<std::mutex> l(m_); return pending_ || working_; }

  // The folder a sync app keeps in step with the cloud, if one is found: Google Drive's "My Drive" first.
  static juce::File suggestedRoot() {
    for (char d = 'D'; d <= 'Z'; ++d) {
      const juce::File my(juce::String::charToString(d) + ":\\My Drive");
      if (my.isDirectory()) return my;
    }
    const auto home = juce::File::getSpecialLocation(juce::File::userHomeDirectory);
    for (auto* n : {"Google Drive", "My Drive", "Dropbox"})
      if (home.getChildFile(n).isDirectory()) return home.getChildFile(n);
    const auto od = juce::SystemStats::getEnvironmentVariable("OneDrive", {});
    if (od.isNotEmpty() && juce::File(od).isDirectory()) return juce::File(od);
    return home;
  }

 private:
  void run() override {
    while (!threadShouldExit()) {
      juce::File dir, root;
      {
        std::lock_guard<std::mutex> l(m_);
        if (pending_) { dir = pendingDir_; root = pendingRoot_; pending_ = false; working_ = true; }
      }
      if (dir == juce::File()) { wait(-1); continue; }
      juce::String msg;
      const bool ok = copyProject(dir, root, msg);
      { std::lock_guard<std::mutex> l(m_); working_ = false; }
      if (threadShouldExit()) return;
      auto cb = onDone;
      juce::MessageManager::callAsync([cb, ok, msg] { if (cb) cb(ok, msg); });
    }
  }

  bool copyProject(const juce::File& dir, const juce::File& root, juce::String& msg) {
    if (!root.isDirectory()) { msg = "cloud folder not found: " + root.getFullPathName() + " (is the sync app running?)"; return false; }
    if (!dir.isDirectory()) { msg = "project folder not found: " + dir.getFullPathName(); return false; }
    const auto dst = root.getChildFile("AirDAW").getChildFile(dir.getFileName());
    if (!dst.createDirectory()) { msg = "cannot create " + dst.getFullPathName(); return false; }
    int copied = 0, failed = 0;
    juce::String firstFail;
    for (auto& f : dir.findChildFiles(juce::File::findFiles, true)) {
      if (threadShouldExit()) return false;
      const auto rel = f.getRelativePathFrom(dir);
      const auto to = dst.getChildFile(rel);
      if (to.existsAsFile() && to.getSize() == f.getSize()
          && std::abs((to.getLastModificationTime() - f.getLastModificationTime()).inSeconds()) < 2.0)
        continue;  // already there
      to.getParentDirectory().createDirectory();
      if (f.copyFileTo(to)) { to.setLastModificationTime(f.getLastModificationTime()); ++copied; }
      else { if (!failed) firstFail = rel; ++failed; }
    }
    // auto-saves the project has pruned go from the cloud copy too
    const auto autoDst = dst.getChildFile("autosave"), autoSrc = dir.getChildFile("autosave");
    for (auto& a : autoDst.findChildFiles(juce::File::findFiles, false, "*_autosave_*.airdaw"))
      if (!autoSrc.getChildFile(a.getFileName()).existsAsFile()) a.deleteFile();
    if (failed) { msg = juce::String(failed) + " file(s) not copied (first: " + firstFail + ")"; return false; }
    msg = dir.getFileName() + ", " + (copied ? juce::String(copied) + " file(s) copied" : juce::String("up to date"));
    return true;
  }

  mutable std::mutex m_;
  juce::File pendingDir_, pendingRoot_;
  bool pending_ = false, working_ = false;
};

#include "PluginCatalog.h"

PluginCatalog& PluginCatalog::get() { static PluginCatalog c; return c; }

PluginCatalog::PluginCatalog() : juce::Thread("VST3 scan") { load(); }
PluginCatalog::~PluginCatalog() { stopThread(4000); }

juce::File PluginCatalog::dir() {
  auto d = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory).getChildFile("AirDAW");
  d.createDirectory();
  return d;
}

void PluginCatalog::load() {
  const auto f = dir().getChildFile("vst3-plugins.xml");
  if (auto xml = juce::XmlDocument::parse(f)) {
    if (auto* l = xml->getChildByName("KNOWNPLUGINS")) list_.recreateFromXml(*l);
    extra_ = juce::StringArray::fromTokens(xml->getStringAttribute("folders"), ";", "");
    extra_.removeEmptyStrings();
    lastScan_ = juce::Time(xml->getStringAttribute("lastScan").getLargeIntValue());
  }
}

void PluginCatalog::save() {
  juce::XmlElement root("AIRDAWPLUGINS");
  root.setAttribute("folders", extra_.joinIntoString(";"));
  root.setAttribute("lastScan", juce::String(lastScan_.toMilliseconds()));
  if (auto l = list_.createXml()) root.addChildElement(l.release());
  root.writeTo(dir().getChildFile("vst3-plugins.xml"));
}

juce::FileSearchPath PluginCatalog::folders() const {
  juce::VST3PluginFormat fmt;
  auto p = fmt.getDefaultLocationsToSearch();
  for (auto& e : extra_) p.addIfNotAlreadyThere(juce::File(e));
  p.removeNonExistentPaths();
  return p;
}

void PluginCatalog::addFolder(const juce::File& f) { extra_.addIfNotAlreadyThere(f.getFullPathName()); save(); }

static std::vector<juce::PluginDescription> sorted(std::vector<juce::PluginDescription> v) {
  std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) {
    return a.manufacturerName.compareIgnoreCase(b.manufacturerName) != 0 ? a.manufacturerName.compareIgnoreCase(b.manufacturerName) < 0
                                                                          : a.name.compareIgnoreCase(b.name) < 0;
  });
  return v;
}
std::vector<juce::PluginDescription> PluginCatalog::effects() const {
  std::vector<juce::PluginDescription> v;
  for (auto& d : list_.getTypes()) if (d.pluginFormatName == "VST3" && !d.isInstrument) v.push_back(d);
  return sorted(v);
}
std::vector<juce::PluginDescription> PluginCatalog::instruments() const {
  std::vector<juce::PluginDescription> v;
  for (auto& d : list_.getTypes()) if (d.pluginFormatName == "VST3" && d.isInstrument) v.push_back(d);
  return sorted(v);
}

bool PluginCatalog::severalInFile(const juce::PluginDescription& d) const {
  int n = 0; for (auto& x : list_.getTypes()) n += x.fileOrIdentifier == d.fileOrIdentifier;
  return n > 1;
}
juce::String PluginCatalog::sessionId(const juce::PluginDescription& d, bool several) {
  return "vst3:" + d.fileOrIdentifier + (several ? "#" + d.name : juce::String());
}

void PluginCatalog::scan(std::function<void(int, juce::StringArray)> done) {
  if (isThreadRunning()) return;
  done_ = std::move(done);
  failed_.clear();
  startThread(juce::Thread::Priority::low);
}

bool PluginCatalog::describe(const juce::File& vst3, const juce::File& out) {
  juce::VST3PluginFormat fmt;
  juce::OwnedArray<juce::PluginDescription> found;
  fmt.findAllTypesForFile(found, vst3.getFullPathName());
  juce::XmlElement root("FOUND");
  for (auto* d : found) root.addChildElement(d->createXml().release());
  root.writeTo(out);
  return !found.isEmpty();
}

void PluginCatalog::run() {
  juce::VST3PluginFormat fmt;
  const auto files = fmt.searchPathsForPlugins(folders(), true, false);
  juce::Array<juce::PluginDescription> types;
  juce::StringArray failed;
  const auto exe = juce::File::getSpecialLocation(juce::File::currentExecutableFile);
  const auto tmp = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("airdaw-vst3-describe.xml");
  for (auto& path : files) {
    if (threadShouldExit()) return;
    { const juce::ScopedLock l(lock_); progress_ = path; }
    const juce::File f(path);
    // known already, and the file hasn't changed: keep what we have
    juce::Array<juce::PluginDescription> known;
    { const juce::ScopedLock l(lock_);
      for (auto& d : list_.getTypes()) if (d.fileOrIdentifier == path && d.lastFileModTime == f.getLastModificationTime()) known.add(d); }
    if (!known.isEmpty()) { types.addArray(known); continue; }
    tmp.deleteFile();
    juce::ChildProcess child;
    if (!child.start(juce::StringArray{exe.getFullPathName(), "--vst3-describe", path, "--out", tmp.getFullPathName()}, 0)) { failed.add(path); continue; }
    if (!child.waitForProcessToFinish(30000)) { child.kill(); failed.add(path); continue; }  // hung
    bool any = false;
    if (auto xml = juce::XmlDocument::parse(tmp))
      for (auto* e : xml->getChildIterator()) {
        juce::PluginDescription d;
        if (d.loadFromXml(*e)) { d.lastFileModTime = f.getLastModificationTime(); types.add(d); any = true; }
      }
    if (!any) failed.add(path);  // crashed, or nothing in it
  }
  tmp.deleteFile();
  failed_ = failed;
  if (threadShouldExit()) return;
  juce::MessageManager::callAsync([this, types] {
    { const juce::ScopedLock l(lock_); list_.clear(); for (auto& d : types) list_.addType(d); }
    lastScan_ = juce::Time::getCurrentTime();
    { const juce::ScopedLock l(lock_); progress_.clear(); }
    save();
    if (done_) done_(list_.getNumTypes(), failed_);
  });
}

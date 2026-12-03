#include <array>
#include "airdaw/session.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include "airdaw/json_mini.h"

namespace fs = std::filesystem;
namespace airdaw {

// Paths in AirDAW are UTF-8 strings; std::filesystem on Windows would read a plain std::string in the ANSI code page.
static fs::path P(const std::string& s) { return fs::u8path(s); }
static std::string S(const fs::path& p) { return p.u8string(); }

static std::vector<int> allIds() {
  std::vector<int> v; for (int i = 0; i < kMaxTracks; ++i) v.push_back(i);
  for (int i = 0; i < kNumBuses; ++i) v.push_back(100 + i);
  v.push_back(200);
  for (int m = 0; m < kMidiTracks; ++m) v.push_back(kMidiBase + m);
  return v;
}
static Channel& chan(Engine& e, int id) { return id < 100 ? e.track(id) : id < 200 ? e.bus(id - 100) : isMidiId(id) ? e.midiChannel(id - kMidiBase) : e.master(); }

static std::string relPath(const std::string& p, const std::string& base) {
  if (base.empty()) return p;
  std::error_code ec; auto r = fs::relative(P(p), P(base), ec);
  return (!ec && !r.empty() && *r.begin() != "..") ? r.generic_u8string() : p;
}

static JVal channelJVal(Engine& e, int id, const std::string& baseDir) {
  Channel& c = chan(e, id);
  JVal j = JVal::obj();
  j.set("id", JVal::num(id)).set("name", JVal::str(c.name)).set("gainDb", JVal::num(c.gainDb)).set("trimDb", JVal::num(c.trimDb))
   .set("pan", JVal::num(c.pan)).set("mute", JVal::boolean(c.mute)).set("solo", JVal::boolean(c.solo)).set("route", JVal::num(c.route))
   .set("stereo", JVal::boolean(c.stereo)).set("armed", JVal::boolean(c.armed)).set("monitor", JVal::boolean(c.monitor))
   .set("polarity", JVal::boolean(c.polarity)).set("inputL", JVal::num(c.inputL)).set("inputR", JVal::num(c.inputR))
   .set("inputMix", JVal::boolean(c.inputMix))
   .set("chainMix", JVal::num(c.chainMix));
  JVal ins = JVal::arr();
  for (int s = 0; s < kMaxInserts; ++s)
    if (auto* fx = e.insertAt(id, s)) {
      JVal f = JVal::obj(); f.set("slot", JVal::num(s)).set("effect", JVal::str(fx->sessionId())).set("bypass", JVal::boolean(fx->bypassed())).set("parallel", JVal::boolean(fx->parallel()));
      JVal ps = JVal::arr(); for (int p = 0; p < fx->numParams(); ++p) ps.push(JVal::num(fx->getParam(p)));
      f.set("params", ps);
      std::string st = fx->saveState(); if (!st.empty()) f.set("state", JVal::str(st));
      ins.push(f);
    }
  j.set("inserts", ins);
  if (id < kMaxTracks) {
    JVal tk = JVal::arr(); int active = -1; const Take* cur = c.take.load();
    for (int i = 0; i < e.numTakes(id); ++i) {
      const Take* x = e.takeAt(id, i); if (x == cur) active = i;
      JVal q = JVal::obj(); q.set("path", JVal::str(relPath(x->path, baseDir))).set("start", JVal::num((double)x->start));
      if (x->keep) q.set("keep", JVal::boolean(true));
      tk.push(q);
    }
    j.set("takes", tk).set("activeTake", JVal::num(active));
    if (const Comp* cp = e.comp(id)) {  // sections refer to takes by their index in "takes"
      JVal cj = JVal::obj(), secs = JVal::arr();
      for (auto& s : cp->sections)
        for (int i = 0; i < e.numTakes(id); ++i)
          if (e.takeAt(id, i) == s.take) {
            JVal q = JVal::obj(); q.set("take", JVal::num(i)).set("from", JVal::num((double)s.from)).set("to", JVal::num((double)s.to));
            secs.push(q); break;
          }
      cj.set("silenceOutside", JVal::boolean(cp->silenceOutside)).set("sections", secs);
      j.set("comp", cj);
    }
  }
  return j;
}

// Automation lanes: [{"ch", "what", "slot" (plugins), "param", "on", "points": [t, v, t, v, ...]}]. A plugin lane names
// the plugin's slot as it is now.
static JVal automationJVal(Engine& e) {
  JVal arr = JVal::arr();
  for (auto& l : e.automation().lanes) {
    if (l.points.empty()) continue;
    int slot = -1;
    if (l.what == AutoParam::Insert) {
      for (int s = 0; s < kMaxInserts; ++s) if (e.insertAt(l.channelId, s) == l.fx) { slot = s; break; }
      if (slot < 0) continue;
    }
    JVal q = JVal::obj();
    q.set("ch", JVal::num(l.channelId)).set("what", JVal::num((int)l.what));
    if (slot >= 0) q.set("slot", JVal::num(slot)).set("param", JVal::num(l.param));
    q.set("on", JVal::boolean(l.on));
    JVal pts = JVal::arr();
    for (auto& p : l.points) { pts.push(JVal::num((double)p.t)); pts.push(JVal::num(std::max(p.v, -1000.f))); }
    q.set("points", pts);
    arr.push(q);
  }
  return arr;
}

static Automation automationFrom(Engine& e, const JVal* arr) {
  Automation a;
  if (!arr) return a;
  for (auto& q : arr->a) {
    AutoLane l;
    l.channelId = (int)q.num("ch", -1);
    const int w = (int)q.num("what", -1);
    if (w < 0 || w > (int)AutoParam::Insert) continue;
    if (!validChannelId(l.channelId)) continue;
    l.what = (AutoParam)w;
    if (l.what == AutoParam::Insert) {
      l.fx = e.insertAt(l.channelId, (int)q.num("slot", -1)); l.param = (int)q.num("param", -1);
      if (!l.fx || l.param < 0 || l.param >= l.fx->numParams()) continue;
    }
    l.on = q.flag("on", true);
    if (auto* pts = q.get("points"))
      for (size_t i = 0; i + 1 < pts->a.size(); i += 2) l.points.push_back({(int64_t)pts->a[i].n, (float)pts->a[i + 1].n});
    std::stable_sort(l.points.begin(), l.points.end(), [](const AutoPoint& x, const AutoPoint& y) { return x.t < y.t; });
    if (!l.points.empty()) a.lanes.push_back(std::move(l));
  }
  return a;
}

// ---------------------------------------------------------------- MIDI tracks
// "midi": [{"track", "kind" (0 drum machine, 1 instrument), "mode", "pads": [{source, name, gainDb, pan, tune, choke, mute,
//           midi}], "timeline": [beat, len, note, vel, ...], "patterns": [{name, bars, notes}], "placements": [bar,
//           pattern, ...], "instrument": {"id", "state"}}] for the tracks in use. Sessions from before MIDI tracks had
// one drum machine under "drums" (no "track", no "kind"): it becomes MIDI track 1.
static JVal notesJVal(const std::vector<DrumNote>& ns) {
  JVal a = JVal::arr();
  for (auto& n : ns) { a.push(JVal::num(n.beat)); a.push(JVal::num(n.len)); a.push(JVal::num(n.pad)); a.push(JVal::num(n.vel)); }
  return a;
}
static std::vector<DrumNote> notesFrom(const JVal* a) {
  std::vector<DrumNote> v;
  if (a) for (size_t i = 0; i + 3 < a->a.size(); i += 4)
    v.push_back({a->a[i].n, std::max(0.01, a->a[i + 1].n), std::clamp((int)a->a[i + 2].n, 0, 127), (float)std::clamp(a->a[i + 3].n, 0.0, 1.0)});
  return v;
}
static JVal midiTrackJVal(Engine& e, int m, const std::string& baseDir) {
  const auto& s = e.drumSong(m);
  JVal d = JVal::obj();
  d.set("track", JVal::num(m)).set("kind", JVal::num(e.midiKind(m))).set("mode", JVal::num(s.mode));
  JVal pads = JVal::arr();
  for (int i = 0; i < kDrumPads; ++i) {
    auto& p = e.pad(m, i);
    JVal q = JVal::obj();
    q.set("source", JVal::str(p.source.rfind("synth:", 0) == 0 ? p.source : relPath(p.source, baseDir))).set("name", JVal::str(p.name))
     .set("gainDb", JVal::num(p.gainDb.load())).set("pan", JVal::num(p.pan.load())).set("tune", JVal::num(p.tune.load()))
     .set("choke", JVal::num(p.choke.load())).set("mute", JVal::boolean(p.mute.load())).set("midi", JVal::num(p.midiNote.load()));
    pads.push(q);
  }
  d.set("pads", pads).set("timeline", notesJVal(s.timeline));
  JVal pats = JVal::arr();
  for (auto& p : s.patterns) { JVal q = JVal::obj(); q.set("name", JVal::str(p.name)).set("bars", JVal::num(p.bars)).set("notes", notesJVal(p.notes)); pats.push(q); }
  d.set("patterns", pats);
  JVal pl = JVal::arr(); for (auto& x : s.placements) { pl.push(JVal::num(x.bar)); pl.push(JVal::num(x.pattern)); }
  d.set("placements", pl);
  if (auto* inst = e.instrument(m)) {
    JVal ij = JVal::obj(); ij.set("id", JVal::str(inst->sessionId()));
    const std::string st = inst->saveState(); if (!st.empty()) ij.set("state", JVal::str(st));
    d.set("instrument", ij);
  }
  return d;
}
static JVal midiJVal(Engine& e, const std::string& baseDir) {
  JVal a = JVal::arr();
  for (int m = 0; m < kMidiTracks; ++m) if (e.midiUsed(m)) a.push(midiTrackJVal(e, m, baseDir));
  return a;
}

void loadDrumKit(Engine& e, int m, const std::string& kit) {
  for (auto& k : synthKits())
    if (k.name == kit)
      for (int i = 0; i < kDrumPads && i < (int)k.sounds.size(); ++i) {
        e.setPadSound(m, i, "synth:" + kit + "/" + k.sounds[(size_t)i], k.sounds[(size_t)i]);
        auto& p = e.pad(m, i); p.gainDb = 0.f; p.pan = 0.f; p.tune = 0.f; p.mute = false;
        p.choke = (i == 3 || i == 4) ? 1 : 0;  // the closed hat cuts the open one
        if (p.midiNote < 0) p.midiNote = defaultDrumNote(i);
      }
}

// One MIDI track from its saved form (its channel settings come from "channels"). `undo`: an instrument of the same
// plugin is kept (only its state is set), so undoing a note edit doesn't rebuild the synth.
static void applyMidiTrack(Engine& e, int m, const JVal& d, const std::string& baseDir, std::vector<std::string>& warnings, bool undo) {
  DrumSong s;
  e.setMidiKind(m, (int)d.num("kind", kMidiDrums));
  s.mode = std::clamp((int)d.num("mode", 0), 0, 1);
  for (int i = 0; i < kDrumPads; ++i) {
    const JVal* pads = d.get("pads");
    const JVal* qp = pads && (size_t)i < pads->a.size() ? &pads->a[(size_t)i] : nullptr;
    const JVal none = JVal::obj(); const JVal& q = qp ? *qp : none;
    auto& p = e.pad(m, i);
    std::string src = q.text("source");
    if (!src.empty() && src.rfind("synth:", 0) != 0 && !P(src).is_absolute()) src = S(P(baseDir) / P(src));
    if (src != p.source || src.empty())
      if (!e.setPadSound(m, i, src, q.text("name"))) {
        warnings.push_back("MIDI track " + std::to_string(m + 1) + ", pad " + std::to_string(i + 1) + ": sound missing (" + src + ")");
        e.setPadSound(m, i, "", q.text("name"));
      }
    p.name = q.text("name", p.name);
    p.gainDb = (float)q.num("gainDb", 0); p.pan = (float)std::clamp(q.num("pan", 0), -1.0, 1.0); p.tune = (float)std::clamp(q.num("tune", 0), -24.0, 24.0);
    p.choke = std::clamp((int)q.num("choke", 0), 0, 4); p.mute = q.flag("mute", false); p.midiNote = std::clamp((int)q.num("midi", -1), -1, 127);
  }
  s.timeline = notesFrom(d.get("timeline"));
  if (auto* pats = d.get("patterns"))
    for (auto& q : pats->a) { DrumPattern p; p.name = q.text("name"); p.bars = std::clamp((int)q.num("bars", 1), 1, 8); p.notes = notesFrom(q.get("notes")); s.patterns.push_back(std::move(p)); }
  if (auto* pl = d.get("placements"))
    for (size_t i = 0; i + 1 < pl->a.size(); i += 2) s.placements.push_back({std::max(0, (int)pl->a[i].n), (int)pl->a[i + 1].n});
  e.setDrumSong(m, std::move(s));
  const JVal* ij = d.get("instrument");
  const std::string id = ij ? ij->text("id") : std::string(), st = ij ? ij->text("state") : std::string();
  auto* cur = e.instrument(m);
  if (id.empty()) { if (cur) e.setInstrument(m, nullptr); return; }
  if (!(undo && cur && cur->sessionId() == id)) {
    std::unique_ptr<InsertProcessor> p = e.insertFactory() ? e.insertFactory()(id, e.sampleRate(), e.maxBlock()) : nullptr;
    if (!p || !p->isInstrument() || !e.setInstrument(m, std::move(p))) {
      warnings.push_back("MIDI track " + std::to_string(m + 1) + ": instrument '" + id + "' could not be loaded");
      if (cur) e.setInstrument(m, nullptr);
      return;
    }
    cur = e.instrument(m);
  }
  if (!st.empty() && cur) cur->loadState(st);
}

// Every MIDI track from a session: the ones listed are set, the others emptied (their channels are left alone).
static void applyMidi(Engine& e, const JVal& root, const std::string& baseDir, std::vector<std::string>& warnings, bool undo) {
  std::array<const JVal*, kMidiTracks> by{};
  if (auto* arr = root.get("midi"))
    for (auto& d : arr->a) { const int m = (int)d.num("track", -1); if (m >= 0 && m < kMidiTracks) by[(size_t)m] = &d; }
  if (!root.get("midi"))
    if (auto* old = root.get("drums")) by[0] = old;  // the fixed drum machine of older sessions: MIDI track 1, a drum machine
  for (int m = 0; m < kMidiTracks; ++m) {
    if (by[(size_t)m]) { applyMidiTrack(e, m, *by[(size_t)m], baseDir, warnings, undo); continue; }
    e.setMidiKind(m, kMidiDrums);
    for (int i = 0; i < kDrumPads; ++i) {
      e.setPadSound(m, i, "", "");
      auto& p = e.pad(m, i); p.gainDb = 0.f; p.pan = 0.f; p.tune = 0.f; p.choke = 0; p.mute = false; p.midiNote = -1;
    }
    e.setDrumSong(m, {});
    if (e.instrument(m)) e.setInstrument(m, nullptr);
  }
}

static JVal sessionJVal(Engine& e, const std::string& baseDir) {
  JVal root = JVal::obj();
  root.set("format", JVal::str("airdaw-session")).set("version", JVal::num(1)).set("sampleRate", JVal::num(e.sampleRate()));
  auto& t = e.transport();
  JVal tj = JVal::obj();
  tj.set("loopOn", JVal::boolean(t.loopOn)).set("loopIn", JVal::num((double)t.loopIn.load())).set("loopOut", JVal::num((double)t.loopOut.load()))
    .set("punchOn", JVal::boolean(t.punchOn)).set("punchIn", JVal::num((double)t.punchIn.load())).set("punchOut", JVal::num((double)t.punchOut.load()))
    .set("pos", JVal::num((double)t.pos.load()));
  root.set("transport", tj);
  auto& m = e.metronome();
  JVal mj = JVal::obj();
  mj.set("enabled", JVal::boolean(m.enabled)).set("bpm", JVal::num(m.bpm)).set("beatsPerBar", JVal::num(m.beatsPerBar))
    .set("levelDb", JVal::num(m.levelDb)).set("countInBars", JVal::num(m.countInBars)).set("sound", JVal::num(m.sound));
  if (auto* tm = e.tempoMap()) {  // tempo / time-signature changes: [bar, bpm, beats per bar]
    JVal ch = JVal::arr();
    for (auto& c : tm->changes) { JVal q = JVal::arr(); q.push(JVal::num(c.bar)); q.push(JVal::num(c.bpm)); q.push(JVal::num(c.beatsPerBar)); ch.push(q); }
    mj.set("tempoMap", ch);
  }
  root.set("metronome", mj);
  { JVal cj = JVal::obj(); cj.set("crossfadeMs", JVal::num(e.compCrossfadeMs.load())); root.set("comping", cj); }
  {  // app-side per-project data (reference track, plugin MIDI mappings...), kept as a JSON object
    JVal app; if (e.appData.empty() || !JVal::parse(e.appData, app) || app.type != JVal::Obj) app = JVal::obj();
    root.set("app", app);
  }
  JVal chs = JVal::arr();
  for (int id : allIds()) chs.push(channelJVal(e, id, baseDir));
  root.set("channels", chs);
  { auto& d = e.dryMaster(); JVal dj = JVal::obj();
    dj.set("gainDb", JVal::num(d.gainDb)).set("mute", JVal::boolean(d.mute)).set("polarity", JVal::boolean(d.polarity)).set("out", JVal::num(e.masterOut));
    root.set("dryMaster", dj); }
  root.set("automation", automationJVal(e));
  root.set("midi", midiJVal(e, baseDir));
  return root;
}

std::string sessionToJson(Engine& e, const std::string& baseDir) { return sessionJVal(e, baseDir).dump(); }

// The channel's mixer settings (everything but its inserts and takes). `withArm`: also the record arm.
static void applyChannelSettings(Channel& c, const JVal& j, bool withArm) {
  c.name = j.text("name", c.name); c.gainDb = (float)j.num("gainDb", 0); c.trimDb = (float)j.num("trimDb", 0);
  c.pan = (float)j.num("pan", 0); c.mute = j.flag("mute", false); c.solo = j.flag("solo", false);
  c.route = (int)j.num("route", 0); c.stereo = j.flag("stereo", c.stereo.load());
  if (withArm) c.armed = j.flag("armed", false);
  c.monitor = j.flag("monitor", true); c.polarity = j.flag("polarity", false); c.chainMix = std::clamp((float)j.num("chainMix", 1.0), 0.f, 1.f);
  c.inputL = (int)j.num("inputL", -1); c.inputR = (int)j.num("inputR", -1); c.inputMix = j.flag("inputMix", false);
}

// Puts the insert `f` (as saved) into `slot`: creates the plugin, then its bypass, parallel and settings.
static void createInsert(Engine& e, int id, const JVal& f, std::vector<std::string>& warnings) {
  int slot = (int)f.num("slot", -1); std::string name = f.text("effect");
  bool made;
  if (name.find(':') != std::string::npos) {  // hosted plugin, e.g. "vst3:/path/Meter.vst3"
    std::unique_ptr<InsertProcessor> p = e.insertFactory() ? e.insertFactory()(name, e.sampleRate(), e.maxBlock()) : nullptr;
    made = p && e.setInsertProcessor(id, slot, std::move(p));
  } else made = e.setInsert(id, slot, name);
  if (!made) { warnings.push_back("plugin '" + name + "' on " + chan(e, id).name + " could not be loaded"); return; }
  if (auto* fx = e.insertAt(id, slot)) {
    fx->setBypass(f.flag("bypass", false));
    fx->setParallel(f.flag("parallel", false));
    std::string st = f.text("state");
    if (!st.empty()) fx->loadState(st);
    else if (auto* ps = f.get("params")) for (size_t p = 0; p < ps->a.size() && (int)p < fx->numParams(); ++p) fx->setParam((int)p, (float)ps->a[p].n);
  }
}

// The comp of a track from its saved form; `mapIdx`: saved take index -> loaded index.
static void applyComp(Engine& e, int id, const JVal& j, const std::vector<int>& mapIdx) {
  if (auto* cj = j.get("comp")) {
    if (auto* secs = cj->get("sections"))
      for (auto& q : secs->a) {
        const int k = (int)q.num("take", -1);
        if (k >= 0 && k < (int)mapIdx.size() && mapIdx[(size_t)k] >= 0)
          e.setCompSection(id, (int64_t)q.num("from", 0), (int64_t)q.num("to", 0), e.takeAt(id, mapIdx[(size_t)k]));
      }
    if (cj->flag("silenceOutside", false)) e.setCompSilenceOutside(id, true);
  }
}

static void applyChannel(Engine& e, int id, const JVal& j, const std::string& baseDir, std::vector<std::string>& warnings) {
  Channel& c = chan(e, id);
  applyChannelSettings(c, j, true);
  if (auto* ins = j.get("inserts")) for (auto& f : ins->a) createInsert(e, id, f, warnings);
  if (id < kMaxTracks) {
    std::vector<int> mapIdx;  // saved take index -> loaded index (a missing file shifts later ones)
    if (auto* tk = j.get("takes")) for (auto& q : tk->a) {
      std::string p = q.text("path"); if (!P(p).is_absolute()) p = S(P(baseDir) / P(p));
      int idx = e.addTake(id, p, (int64_t)q.num("start", 0));
      if (idx < 0) warnings.push_back((e.takeError().empty() ? "missing take: " : "take not loaded (" + e.takeError() + "): ") + p);
      else e.setTakeKeep(id, idx, q.flag("keep", false));
      mapIdx.push_back(idx);
    }
    int saved = (int)j.num("activeTake", -1);
    e.setActiveTake(id, saved >= 0 && saved < (int)mapIdx.size() ? mapIdx[saved] : -1);
    applyComp(e, id, j, mapIdx);
  }
}

SessionResult saveSession(Engine& e, const std::string& path) {
  SessionResult r;
  fs::path p = P(path); std::error_code ec;
  if (p.has_parent_path()) fs::create_directories(p.parent_path(), ec);
  std::string text = sessionToJson(e, S(p.parent_path()));
  fs::path tmp = p; tmp += ".tmp";
  { std::ofstream f(tmp, std::ios::binary | std::ios::trunc); f << text; f.flush(); if (!f) { r.error = "cannot write " + S(tmp); return r; } }
  if (fs::exists(p)) { fs::path bak = p; bak += ".bak"; fs::copy_file(p, bak, fs::copy_options::overwrite_existing, ec); }
  fs::rename(tmp, p, ec);
  if (ec) { r.error = "rename failed: " + ec.message(); return r; }
  r.ok = true; return r;
}

// The dry master and what leaves the master (older sessions: dry turned down, the wet master only).
static void applyDryMaster(Engine& e, const JVal* dj) {
  const JVal none = JVal::obj(); if (!dj) dj = &none;
  auto& d = e.dryMaster();
  d.gainDb = (float)dj->num("gainDb", -200); d.mute = dj->flag("mute", false); d.polarity = dj->flag("polarity", false);
  e.masterOut = std::clamp((int)dj->num("out", 0), 0, 2);
}

SessionResult loadSession(Engine& e, const std::string& path) {
  SessionResult r;
  std::ifstream f(P(path), std::ios::binary); if (!f) { r.error = "cannot open " + path; return r; }
  std::stringstream ss; ss << f.rdbuf();
  JVal root; if (!JVal::parse(ss.str(), root) || root.text("format") != "airdaw-session") { r.error = "not a valid AirDAW session"; return r; }
  if (root.num("version", 0) > 1) r.warnings.push_back("session is from a newer AirDAW; some settings may be ignored");
  if ((int)root.num("sampleRate", 0) != (int)e.sampleRate())
    r.warnings.push_back("session sample rate differs from the audio device; takes will play at the wrong speed until sample-rate conversion exists");
  std::string baseDir = S(P(path).parent_path());
  { const JVal none = JVal::obj(); const JVal* cj = root.get("comping"); if (!cj) cj = &none;
    e.compCrossfadeMs = std::clamp((float)cj->num("crossfadeMs", 5), 0.f, 50.f); }
  if (auto* t = root.get("transport")) {
    auto& tr = e.transport();
    tr.loopIn = (int64_t)t->num("loopIn", 0); tr.loopOut = (int64_t)t->num("loopOut", 0); tr.loopOn = t->flag("loopOn", false);
    tr.punchIn = (int64_t)t->num("punchIn", 0); tr.punchOut = (int64_t)t->num("punchOut", 0); tr.punchOn = t->flag("punchOn", false);
    tr.seek((int64_t)t->num("pos", 0));
  }
  {  // older sessions have no "metronome" block: fall back to the defaults
    auto& m = e.metronome(); const JVal none = JVal::obj(); const JVal* mj = root.get("metronome"); if (!mj) mj = &none;
    m.enabled = mj->flag("enabled", false); m.bpm = std::clamp((float)mj->num("bpm", 120), 20.f, 400.f);
    m.beatsPerBar = std::clamp((int)mj->num("beatsPerBar", 4), 1, 16); m.levelDb = (float)mj->num("levelDb", -6);
    m.countInBars = std::clamp((int)mj->num("countInBars", 0), 0, 4);
    m.sound = std::clamp((int)mj->num("sound", 0), 0, kNumClickSounds - 1);
    std::vector<TempoChange> ch;
    if (auto* tm = mj->get("tempoMap"))
      for (auto& q : tm->a)
        if (q.a.size() >= 3) ch.push_back({(int)q.a[0].n, (float)q.a[1].n, (int)q.a[2].n});
    e.setTempoMap(std::move(ch));
  }
  { const JVal* app = root.get("app"); e.appData = app && app->type == JVal::Obj ? app->dump() : std::string(); }  // "" = older session
  applyDryMaster(e, root.get("dryMaster"));
  // The loaded session's takes replace the current ones (not appended to them).
  for (int t = 0; t < kMaxTracks; ++t) e.clearTakeList(t);
  // Clear existing inserts (only occupied slots, to keep the command queue small).
  for (int id : allIds()) for (int s = 0; s < kMaxInserts; ++s) if (e.insertAt(id, s)) e.setInsert(id, s, "");
  e.collectGarbage();
  auto* chs = root.get("channels");
  if (chs) for (auto& j : chs->a) {
    int id = (int)j.num("id", -1);
    if (!validChannelId(id)) continue;
    applyChannel(e, id, j, baseDir, r.warnings);
  }
  e.setAutomation(automationFrom(e, root.get("automation")));  // after the plugins: plugin lanes refer to them
  applyMidi(e, root, baseDir, r.warnings, false);
  r.ok = true; return r;
}

// ---------------- auto-save ----------------
std::string channelToJson(Engine& e, int id, const std::string& baseDir) { return channelJVal(e, id, baseDir).dump(); }

SessionResult channelFromJson(Engine& e, int id, const std::string& json, const std::string& baseDir) {
  SessionResult r;
  if (!validChannelId(id)) { r.error = "no such channel"; return r; }
  JVal j; if (!JVal::parse(json, j) || j.type != JVal::Obj) { r.error = "not a channel"; return r; }
  // the channel starts fresh: its inserts, takes and comp are replaced, not added to
  for (int s = 0; s < kMaxInserts; ++s) if (e.insertAt(id, s)) e.setInsert(id, s, "");
  if (id < kMaxTracks) { e.clearComp(id); e.clearTakeList(id); }
  applyChannel(e, id, j, baseDir, r.warnings);
  r.ok = true; return r;
}

// ---------------------------------------------------------------- insert chain presets
std::string chainToJson(Engine& e, int id, int keepSlot) {
  JVal j = channelJVal(e, id, {});
  JVal out = JVal::obj(), ins = JVal::arr();
  out.set("airdawChain", JVal::num(1)).set("chainMix", JVal::num(j.num("chainMix", 1.0)));
  if (auto* a = j.get("inserts"))
    for (auto& f : a->a) {
      if ((int)f.num("slot", -1) == keepSlot) continue;
      JVal g = JVal::obj();
      for (auto& [k, v] : f.o) if (k != "slot") g.set(k, v);  // the order is the chain; slots are given on load
      ins.push(g);
    }
  out.set("inserts", ins);
  return out.dump();
}

SessionResult chainFromJson(Engine& e, int id, const std::string& json, int keepSlot) {
  SessionResult r;
  if (!validChannelId(id)) { r.error = "no such channel"; return r; }
  JVal j; if (!JVal::parse(json, j) || j.type != JVal::Obj || !j.get("inserts") || j.get("inserts")->type != JVal::Arr) {
    r.error = "not an insert chain preset"; return r;
  }
  for (int s = 0; s < kMaxInserts; ++s) if (s != keepSlot && e.insertAt(id, s)) e.setInsert(id, s, "");
  int slot = 0, left = 0;
  for (auto& f : j.get("inserts")->a) {
    if (slot == keepSlot) ++slot;
    if (slot >= kMaxInserts) { ++left; continue; }
    JVal g = JVal::obj(); g.set("slot", JVal::num(slot));
    for (auto& [k, v] : f.o) if (k != "slot") g.set(k, v);
    createInsert(e, id, g, r.warnings);
    ++slot;
  }
  if (left) r.warnings.push_back(std::to_string(left) + " plugin(s) did not fit and were left out");
  chan(e, id).chainMix = std::clamp((float)j.num("chainMix", 1.0), 0.f, 1.f);
  r.ok = true; return r;
}

// ---------------------------------------------------------------- undo
std::string undoState(Engine& e) {
  JVal root = sessionJVal(e, {});
  // Values that automation moves while the song plays are not undo steps: they are taken as the lane's first value.
  auto chanJ = [&](int id) -> JVal* {
    for (auto& [k, v] : root.o) if (k == "channels") for (auto& ch : v.a) if ((int)ch.num("id", -1) == id) return &ch;
    return nullptr;
  };
  for (auto& l : e.automation().lanes) {
    if (!l.on || l.points.empty()) continue;
    JVal* cj = chanJ(l.channelId); if (!cj) continue;
    const double v = std::max(l.points.front().v, -1000.f);
    if (l.what == AutoParam::Insert) {
      int slot = -1; for (int s = 0; s < kMaxInserts; ++s) if (e.insertAt(l.channelId, s) == l.fx) { slot = s; break; }
      for (auto& [k, ins] : cj->o)
        if (k == "inserts")
          for (auto& f : ins.a)
            if ((int)f.num("slot", -1) == slot)
              for (auto& [fk, ps] : f.o) if (fk == "params" && l.param >= 0 && l.param < (int)ps.a.size()) ps.a[(size_t)l.param].n = v;
      continue;
    }
    const char* key = l.what == AutoParam::Gain ? "gainDb" : l.what == AutoParam::Trim ? "trimDb" : l.what == AutoParam::Pan ? "pan" : "chainMix";
    for (auto& [k, x] : cj->o) if (k == key) x.n = v;
  }
  for (auto& [k, v] : root.o)
    if (k == "transport") { auto& o = v.o; o.erase(std::remove_if(o.begin(), o.end(), [](auto& p) { return p.first == "pos"; }), o.end()); }
    else if (k == "channels")
      for (auto& ch : v.a) { auto& o = ch.o; o.erase(std::remove_if(o.begin(), o.end(), [](auto& p) { return p.first == "armed"; }), o.end()); }
  return root.dump();
}

static std::string dumpOf(const JVal* v) { return v ? v->dump() : std::string(); }

// One channel: only what differs between `cur` and `tgt` is changed, so untouched plugins keep running and untouched
// takes are not read from disk again.
static void applyChannelDiff(Engine& e, int id, const JVal& tgt, const JVal& cur, std::vector<std::string>& warnings) {
  Channel& c = chan(e, id);
  applyChannelSettings(c, tgt, false);
  if (dumpOf(tgt.get("inserts")) != dumpOf(cur.get("inserts"))) {
    std::array<const JVal*, kMaxInserts> T{}, C{};
    if (auto* a = tgt.get("inserts")) for (auto& f : a->a) { int s = (int)f.num("slot", -1); if (s >= 0 && s < kMaxInserts) T[(size_t)s] = &f; }
    if (auto* a = cur.get("inserts")) for (auto& f : a->a) { int s = (int)f.num("slot", -1); if (s >= 0 && s < kMaxInserts) C[(size_t)s] = &f; }
    for (int s = 0; s < kMaxInserts; ++s) {
      const JVal* t = T[(size_t)s]; const JVal* k = C[(size_t)s];
      if (!t) { if (k || e.insertAt(id, s)) e.setInsert(id, s, ""); continue; }
      if (k && t->dump() == k->dump()) continue;
      auto* fx = e.insertAt(id, s);
      if (!k || !fx || t->text("effect") != k->text("effect")) { if (fx) e.setInsert(id, s, ""); createInsert(e, id, *t, warnings); continue; }
      fx->setBypass(t->flag("bypass", false)); fx->setParallel(t->flag("parallel", false));
      const std::string st = t->text("state");
      if (!st.empty()) { if (st != k->text("state")) fx->loadState(st); }
      else if (auto* ps = t->get("params")) {
        const JVal* pc = k->get("params");
        for (size_t p = 0; p < ps->a.size() && (int)p < fx->numParams(); ++p)
          if (!pc || p >= pc->a.size() || pc->a[p].n != ps->a[p].n) fx->setParam((int)p, (float)ps->a[p].n);
      }
    }
  }
  if (id >= kMaxTracks) return;
  auto takeList = [](const JVal& j) {  // path + start of each take (the star is not part of the list)
    std::string s; if (auto* tk = j.get("takes")) for (auto& q : tk->a) s += q.text("path") + "@" + std::to_string((long long)q.num("start", 0)) + ";";
    return s;
  };
  const bool sameTakes = takeList(tgt) == takeList(cur);
  const bool sameRest = dumpOf(tgt.get("takes")) == dumpOf(cur.get("takes")) && tgt.num("activeTake", -1) == cur.num("activeTake", -1)
                        && dumpOf(tgt.get("comp")) == dumpOf(cur.get("comp"));
  if (sameTakes && sameRest) return;
  std::vector<int> mapIdx;
  if (sameTakes) {  // the same takes: stars, the active one and the comp
    if (auto* tk = tgt.get("takes")) for (size_t i = 0; i < tk->a.size() && (int)i < e.numTakes(id); ++i) e.setTakeKeep(id, (int)i, tk->a[i].flag("keep", false));
    for (int i = 0; i < e.numTakes(id); ++i) mapIdx.push_back(i);
  } else {  // takes were added or removed: the list is read again (a deleted take's file may be in the Recycle Bin)
    e.clearComp(id); e.clearTakeList(id);
    if (auto* tk = tgt.get("takes")) for (auto& q : tk->a) {
      const std::string p = q.text("path");
      int idx = e.addTake(id, p, (int64_t)q.num("start", 0));
      if (idx < 0) warnings.push_back((e.takeError().empty() ? "missing take: " : "take not loaded (" + e.takeError() + "): ") + p);
      else e.setTakeKeep(id, idx, q.flag("keep", false));
      mapIdx.push_back(idx);
    }
  }
  const int saved = (int)tgt.num("activeTake", -1);
  e.setActiveTake(id, saved >= 0 && saved < (int)mapIdx.size() ? mapIdx[(size_t)saved] : -1);
  if (dumpOf(tgt.get("comp")) != dumpOf(cur.get("comp")) || !sameTakes) { e.clearComp(id); applyComp(e, id, tgt, mapIdx); }
}

std::vector<std::string> applyUndoState(Engine& e, const std::string& target, const std::string& current, std::vector<std::string>& warnings) {
  std::vector<std::string> what;
  JVal T, C;
  if (!JVal::parse(target, T) || !JVal::parse(current, C)) { warnings.push_back("undo state unreadable"); return what; }
  const JVal none = JVal::obj();
  auto part = [&](const char* k, const JVal& j) { const JVal* v = j.get(k); return v ? v : &none; };
  if (part("metronome", T)->dump() != part("metronome", C)->dump()) {
    const JVal* mj = part("metronome", T); auto& m = e.metronome();
    m.enabled = mj->flag("enabled", false); m.bpm = std::clamp((float)mj->num("bpm", 120), 20.f, 400.f);
    m.beatsPerBar = std::clamp((int)mj->num("beatsPerBar", 4), 1, 16); m.levelDb = (float)mj->num("levelDb", -6);
    m.countInBars = std::clamp((int)mj->num("countInBars", 0), 0, 4); m.sound = std::clamp((int)mj->num("sound", 0), 0, kNumClickSounds - 1);
    if (dumpOf(mj->get("tempoMap")) != dumpOf(part("metronome", C)->get("tempoMap"))) {
      std::vector<TempoChange> ch;
      if (auto* tm = mj->get("tempoMap")) for (auto& q : tm->a) if (q.a.size() >= 3) ch.push_back({(int)q.a[0].n, (float)q.a[1].n, (int)q.a[2].n});
      e.setTempoMap(std::move(ch)); what.push_back("tempo");
    } else what.push_back("click");
  }
  if (part("transport", T)->dump() != part("transport", C)->dump()) {
    const JVal* t = part("transport", T); auto& tr = e.transport();
    tr.loopIn = (int64_t)t->num("loopIn", 0); tr.loopOut = (int64_t)t->num("loopOut", 0); tr.loopOn = t->flag("loopOn", false);
    tr.punchIn = (int64_t)t->num("punchIn", 0); tr.punchOut = (int64_t)t->num("punchOut", 0); tr.punchOn = t->flag("punchOn", false);
    what.push_back("loop region");
  }
  if (part("comping", T)->dump() != part("comping", C)->dump()) {
    e.compCrossfadeMs = std::clamp((float)part("comping", T)->num("crossfadeMs", 5), 0.f, 50.f); what.push_back("crossfade");
  }
  if (part("app", T)->dump() != part("app", C)->dump()) { e.appData = part("app", T)->dump(); what.push_back("layout"); }
  if (part("dryMaster", T)->dump() != part("dryMaster", C)->dump()) { applyDryMaster(e, T.get("dryMaster")); what.push_back("dry master"); }
  const JVal* tc = T.get("channels"); const JVal* cc = C.get("channels");
  if (tc && cc)
    for (auto& tj : tc->a) {
      const int id = (int)tj.num("id", -1);
      if (!validChannelId(id)) continue;
      const JVal* cj = nullptr; for (auto& q : cc->a) if ((int)q.num("id", -2) == id) { cj = &q; break; }
      if (cj && cj->dump() == tj.dump()) continue;
      applyChannelDiff(e, id, tj, cj ? *cj : none, warnings);
      const std::string nm = tj.text("name", cj ? cj->text("name") : std::string());
      what.push_back(nm.empty() ? "a channel" : nm);
    }
  // Automation last (plugin lanes refer to the plugins); also when only plugins changed, since a plugin made again
  // has lost its lanes.
  if (dumpOf(T.get("midi")) != dumpOf(C.get("midi"))) { applyMidi(e, T, {}, warnings, true); what.push_back("MIDI tracks"); }
  const bool autoDiff = dumpOf(T.get("automation")) != dumpOf(C.get("automation"));
  if (autoDiff || !what.empty()) e.setAutomation(automationFrom(e, T.get("automation")));
  if (autoDiff) what.push_back("automation");
  return what;
}

void AutoSaver::configure(const AutoSaveSettings& s) {
  s_ = s; s_.intervalSec = std::clamp(s_.intervalSec, 30, 3600); s_.keep = std::clamp(s_.keep, 1, 999);
}
void AutoSaver::setLocation(const std::string& dir, const std::string& base) { dir_ = dir; base_ = base; haveHash_ = false; last_ = -1; }

std::string AutoSaver::saveNow() {
  if (dir_.empty()) return {};
  std::string text = sessionToJson(e_, dir_);
  std::error_code ec; fs::create_directories(P(dir_), ec);
  char stamp[32]; std::time_t t = std::time(nullptr); std::tm tmv{};
#ifdef _WIN32
  localtime_s(&tmv, &t);
#else
  localtime_r(&t, &tmv);
#endif
  std::strftime(stamp, sizeof stamp, "%Y%m%d_%H%M%S", &tmv);
  fs::path p = P(dir_) / P(base_ + "_autosave_" + stamp + ".airdaw");
  for (int n = 2; fs::exists(p); ++n) p = P(dir_) / P(base_ + "_autosave_" + stamp + "_" + std::to_string(n) + ".airdaw");
  fs::path tmp = p; tmp += ".tmp";
  { std::ofstream f(tmp, std::ios::binary | std::ios::trunc); f << text; f.flush(); if (!f) return {}; }
  fs::rename(tmp, p, ec); if (ec) return {};
  lastHash_ = std::hash<std::string>{}(text); haveHash_ = true;
  prune();
  return S(p);
}

std::string AutoSaver::tick(double now) {
  if (!s_.enabled || dir_.empty()) return {};
  if (last_ < 0) { last_ = now; return {}; }      // first tick starts the timer
  if (now - last_ < s_.intervalSec) return {};
  if (e_.transport().recording.load()) return {};  // never compete with a take for the disk; retry next tick
  last_ = now;
  std::string text = sessionToJson(e_, dir_);
  if (haveHash_ && std::hash<std::string>{}(text) == lastHash_) return {};  // unchanged since last autosave
  return saveNow();
}

static std::vector<fs::path> listAutosaves(const std::string& dir, const std::string& base) {
  std::vector<fs::path> v; std::error_code ec;
  for (auto& d : fs::directory_iterator(P(dir), ec)) {
    auto n = S(d.path().filename());
    if (n.rfind(base + "_autosave_", 0) == 0 && d.path().extension() == ".airdaw") v.push_back(d.path());
  }
  std::sort(v.begin(), v.end());  // timestamped names sort chronologically
  return v;
}
void AutoSaver::prune() {
  auto v = listAutosaves(dir_, base_); std::error_code ec;
  while ((int)v.size() > s_.keep) { fs::remove(v.front(), ec); v.erase(v.begin()); }
}
std::string AutoSaver::latestAutosave(const std::string& dir, const std::string& base) {
  auto v = listAutosaves(dir, base); return v.empty() ? std::string() : S(v.back());
}
}  // namespace airdaw

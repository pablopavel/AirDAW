#include "AutomationRecorder.h"

using airdaw::AutoParam;

static airdaw::Channel* chanOf(airdaw::Engine& e, int id) {
  if (id >= 0 && id < airdaw::kMaxTracks) return &e.track(id);
  if (id >= 100 && id < 100 + airdaw::kNumBuses) return &e.bus(id - 100);
  if (id == 200) return &e.master();
  if (airdaw::isMidiId(id)) return &e.midiChannel(id - airdaw::kMidiBase);
  return nullptr;
}

AutomationRecorder::AutomationRecorder(ui::AppCtx& ctx) : ctx_(ctx) {
  ui::DragControl::autoHooks = this;
  startTimerHz(60);
}
AutomationRecorder::~AutomationRecorder() { if (ui::DragControl::autoHooks == this) ui::DragControl::autoHooks = nullptr; }

bool AutomationRecorder::keyOf(const ui::AutoTarget& t, Key& k) const {
  auto* e = ctx_.engine(); if (!e || !t.valid() || !chanOf(*e, t.ch)) return false;
  k = {t.ch, (AutoParam)t.what, nullptr, -1};
  if (k.what == AutoParam::Insert) {
    k.fx = e->insertAt(t.ch, t.slot); k.param = t.param;
    if (!k.fx || t.param < 0 || t.param >= k.fx->numParams()) return false;
  }
  return true;
}

bool AutomationRecorder::read(const Key& k, float& v) const {
  auto* e = ctx_.engine(); if (!e) return false;
  auto* c = chanOf(*e, k.ch); if (!c) return false;
  switch (k.what) {
    case AutoParam::Gain: v = juce::jmax(-200.f, c->gainDb.load()); return true;
    case AutoParam::Trim: v = c->trimDb.load(); return true;
    case AutoParam::Pan: v = c->pan.load(); return true;
    case AutoParam::ChainMix: v = c->chainMix.load(); return true;
    case AutoParam::Insert:
      for (int s = 0; s < airdaw::kMaxInserts; ++s)
        if (e->insertAt(k.ch, s) == k.fx) { v = k.fx->getParam(k.param); return true; }
      return false;
  }
  return false;
}

bool AutomationRecorder::alive(const Key& k) const { float v; return read(k, v); }

int AutomationRecorder::state(const ui::AutoTarget& t) {
  Key k; if (!keyOf(t, k)) return 0;
  int s = 0;
  if (std::find(armed_.begin(), armed_.end(), k) != armed_.end()) s |= Armed;
  if (auto* l = ctx_.engine()->automation().find(k.ch, k.what, k.fx, k.param); l && !l->points.empty()) {
    s |= HasData; if (l->on) s |= On;
  }
  for (auto& p : passes_) if (p.key == k) s |= HasData | On;  // a first pass is being written
  return s;
}

void AutomationRecorder::menu(ui::DragControl& c) {
  Key k; if (!keyOf(c.autoTarget, k)) return;
  const int s = state(c.autoTarget);
  juce::PopupMenu m;
  m.addSectionHeader("Automation");
  m.addItem(1, "Record automation", true, (s & Armed) != 0);
  m.addItem(2, "Automation on", (s & HasData) != 0, (s & HasData) && (s & On));
  m.addItem(3, "Clear automation", (s & HasData) != 0);
  if (!armed_.empty()) { m.addSeparator(); m.addItem(4, "Stop recording automation on every control"); }
  juce::Component::SafePointer<ui::DragControl> sp(&c);
  m.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&c), [this, k, sp](int r) {
    auto* e = ctx_.engine(); if (!e || r == 0) return;
    if (r == 1) {
      auto it = std::find(armed_.begin(), armed_.end(), k);
      if (it != armed_.end()) {
        armed_.erase(it);
        for (size_t i = 0; i < passes_.size(); ++i) if (passes_[i].key == k) { commit(passes_[i]); passes_.erase(passes_.begin() + (long)i); break; }
        ctx_.note("Automation recording off for this control");
      } else {
        armed_.push_back(k);
        ctx_.note("Automation armed: play the song and move it. It keeps recording (Latch) until you stop");
      }
    } else if (r == 2) {
      airdaw::Automation a = e->automation();
      if (auto* l = a.find(k.ch, k.what, k.fx, k.param)) {
        l->on = !l->on; e->setAutomation(std::move(a));
        ctx_.note(juce::String("Automation ") + (l->on ? "on" : "off: the control stays where you put it"));
      }
    } else if (r == 3) {
      for (size_t i = 0; i < passes_.size(); ++i) if (passes_[i].key == k) { passes_.erase(passes_.begin() + (long)i); break; }
      airdaw::Automation a = e->automation();
      a.lanes.erase(std::remove_if(a.lanes.begin(), a.lanes.end(), [&](const airdaw::AutoLane& l) { return l.sameTarget(k.ch, k.what, k.fx, k.param); }),
                    a.lanes.end());
      e->setAutomation(std::move(a));
      ctx_.note("Automation cleared");
    } else if (r == 4) {
      for (auto& p : passes_) commit(p);
      passes_.clear(); armed_.clear();
      ctx_.note("Automation recording off on every control");
    }
    changed();
    if (sp) sp->repaint();
  });
}

void AutomationRecorder::setWriting(const Key& k, bool on) {
  auto* e = ctx_.engine(); if (!e) return;
  airdaw::Automation a = e->automation();
  auto* l = a.find(k.ch, k.what, k.fx, k.param);
  if (!l) { if (!on) return; airdaw::AutoLane n; n.channelId = k.ch; n.what = k.what; n.fx = k.fx; n.param = k.param; a.lanes.push_back(n); l = &a.lanes.back(); }
  if (l->writing == on) return;
  l->writing = on;
  if (!on && l->points.empty()) a.lanes.erase(a.lanes.begin() + (l - a.lanes.data()));
  e->setAutomation(std::move(a));
}

void AutomationRecorder::touched(const ui::AutoTarget& t) {
  auto* e = ctx_.engine(); if (!e) return;
  auto& tr = e->transport();
  if (!tr.playing.load() || tr.countingIn()) return;
  Key k; if (!keyOf(t, k)) return;
  if (std::find(armed_.begin(), armed_.end(), k) == armed_.end()) return;
  for (auto& p : passes_) if (p.key == k) return;  // already latched
  Pass p; p.key = k; p.from = p.last = tr.pos.load();
  add(p, p.from);
  passes_.push_back(std::move(p));
  setWriting(k, true);
  changed();
}

void AutomationRecorder::add(Pass& p, juce::int64 pos) {
  float v; if (!read(p.key, v)) return;
  auto& pts = p.points;
  if (!pts.empty() && pos <= pts.back().t) { pts.back().v = v; return; }
  // a flat stretch keeps two points: the last one moves along
  if (pts.size() >= 2 && pts[pts.size() - 1].v == v && pts[pts.size() - 2].v == v) { pts.back().t = pos; }
  else pts.push_back({pos, v});
  p.last = pos;
}

void AutomationRecorder::commit(Pass& p) {
  auto* e = ctx_.engine(); if (!e) return;
  airdaw::Automation a = e->automation();
  auto* l = a.find(p.key.ch, p.key.what, p.key.fx, p.key.param);
  if (!l) { airdaw::AutoLane n; n.channelId = p.key.ch; n.what = p.key.what; n.fx = p.key.fx; n.param = p.key.param; a.lanes.push_back(n); l = &a.lanes.back(); }
  if (alive(p.key) && !p.points.empty()) mergeAutomationPass(*l, p.from, juce::jmax(p.from, p.last), p.points);
  l->writing = false; l->on = true;
  if (l->points.empty()) a.lanes.erase(a.lanes.begin() + (l - a.lanes.data()));
  e->setAutomation(std::move(a));
}

void AutomationRecorder::timerCallback() {
  auto* e = ctx_.engine();
  if (!e) { armed_.clear(); passes_.clear(); return; }
  // controls whose plugin went away
  const auto before = armed_.size();
  armed_.erase(std::remove_if(armed_.begin(), armed_.end(), [this](const Key& k) { return !alive(k); }), armed_.end());
  if (passes_.empty()) { if (armed_.size() != before) changed(); return; }
  auto& tr = e->transport();
  const bool playing = tr.playing.load() && !tr.countingIn();
  if (!playing) {  // Latch ends when the song stops
    for (auto& p : passes_) commit(p);
    passes_.clear(); changed();
    return;
  }
  const juce::int64 pos = tr.pos.load();
  for (auto& p : passes_) {
    if (pos < p.last || (double)(pos - p.last) > e->sampleRate() * 0.5) {  // the loop went round, or a jump: this pass ends, a new one starts here
      commit(p);
      p.points.clear(); p.from = p.last = pos;
      setWriting(p.key, true);
    }
    add(p, pos);
  }
}

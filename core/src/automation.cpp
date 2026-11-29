#include "airdaw/automation.h"
#include <algorithm>

namespace airdaw {

float AutoLane::valueAt(int64_t t) const {
  if (t <= points.front().t) return points.front().v;
  if (t >= points.back().t) return points.back().v;
  auto it = std::upper_bound(points.begin(), points.end(), t, [](int64_t x, const AutoPoint& p) { return x < p.t; });
  const AutoPoint& b = *it; const AutoPoint& a = *(it - 1);
  if (b.t == a.t) return b.v;
  const double f = (double)(t - a.t) / (double)(b.t - a.t);
  return (float)(a.v + (b.v - a.v) * f);
}

const AutoLane* Automation::find(int ch, AutoParam w, const InsertProcessor* f, int p) const {
  for (auto& l : lanes) if (l.sameTarget(ch, w, f, p)) return &l;
  return nullptr;
}
AutoLane* Automation::find(int ch, AutoParam w, const InsertProcessor* f, int p) {
  for (auto& l : lanes) if (l.sameTarget(ch, w, f, p)) return &l;
  return nullptr;
}

void mergeAutomationPass(AutoLane& lane, int64_t from, int64_t to, const std::vector<AutoPoint>& pass) {
  if (to < from) std::swap(from, to);
  std::vector<AutoPoint> out;
  const bool had = !lane.points.empty();
  const bool before = had && lane.points.front().t < from;  // old curve before the pass
  const bool after = had && lane.points.back().t > to;      // old curve after it
  const float vBefore = before ? lane.valueAt(from - 1) : 0.f;
  const float vAfter = after ? lane.valueAt(to + 1) : 0.f;
  for (auto& p : lane.points) if (p.t < from - 1) out.push_back(p);
  if (before) out.push_back({from - 1, vBefore});
  for (auto& p : pass) if (p.t >= from && p.t <= to) out.push_back(p);
  if (after) out.push_back({to + 1, vAfter});
  for (auto& p : lane.points) if (p.t > to + 1) out.push_back(p);
  std::stable_sort(out.begin(), out.end(), [](const AutoPoint& a, const AutoPoint& b) { return a.t < b.t; });
  lane.points = std::move(out);
}

}  // namespace airdaw

#include "Hardware.h"
#include <cmath>

namespace ui {

using juce::Colour;
using juce::ColourGradient;
namespace Colours = juce::Colours;
using juce::Path;
using juce::PathStrokeType;
using juce::Point;
using juce::Rectangle;
static constexpr float kPi = juce::MathConstants<float>::pi, kTwoPi = juce::MathConstants<float>::twoPi;
static constexpr float kLamp = -0.8f;  // where the room's lamp is: above-left (JUCE angles, clockwise from 12 o'clock)

// ---------------------------------------------------------------- Anim
Anim& Anim::get() { static Anim* a = new Anim(); return *a; }  // kept for the whole run (a timer must not outlive JUCE)

float Anim::follow(juce::Component& c, int part, float target, float ms) {
  const auto key = std::make_pair(&c, part);
  auto it = map_.find(key);
  if (it == map_.end() || it->second.c == nullptr) {  // first time (or a new component where a deleted one was)
    E e; e.c = &c; e.v = e.target = target; e.ms = ms;
    map_[key] = e;
    return target;
  }
  auto& e = it->second;
  e.ms = juce::jmax(1.f, ms);
  if (e.target != target) {
    e.target = target;
    if (!isTimerRunning()) { last_ = juce::Time::getMillisecondCounterHiRes(); startTimerHz(60); }
  }
  return e.v;
}

void Anim::timerCallback() {
  const double now = juce::Time::getMillisecondCounterHiRes();
  const float dt = (float)juce::jlimit(1.0, 60.0, now - last_);
  last_ = now;
  bool moving = false;
  for (auto it = map_.begin(); it != map_.end();) {
    auto& e = it->second;
    if (e.c == nullptr) { it = map_.erase(it); continue; }
    if (e.v != e.target) {
      e.v += (e.target - e.v) * (1.f - std::exp(-dt / e.ms));
      if (std::abs(e.target - e.v) < 0.004f) e.v = e.target;
      e.c->repaint();
      moving = true;
    }
    ++it;
  }
  if (!moving) stopTimer();
}

juce::uint32 wearSeed(const juce::Component& c, const juce::String& extra) {
  juce::uint32 h = (juce::uint32)c.getX() * 73856093u ^ (juce::uint32)c.getY() * 19349663u ^ (juce::uint32)c.getWidth() * 83492791u;
  if (auto* b = dynamic_cast<const juce::Button*>(&c)) h ^= (juce::uint32)b->getButtonText().hashCode();
  if (auto* p = c.getParentComponent()) h ^= (juce::uint32)p->getX() * 2246822519u ^ (juce::uint32)p->getY() * 3266489917u;
  return h ^ (juce::uint32)extra.hashCode() * 2654435761u;
}

// ---------------------------------------------------------------- worn paint
juce::Image makeWornTile() {
  constexpr int N = 192;
  juce::Image img(juce::Image::ARGB, N, N, true);
  juce::Graphics g(img);
  juce::Random rng(1977);
  auto wrapped = [&](auto&& draw) { for (int dy = -N; dy <= N; dy += N) for (int dx = -N; dx <= N; dx += N) draw((float)dx, (float)dy); };
  for (int i = 0; i < 14; ++i) {  // grime clouds (and a few rubbed, lighter ones)
    const float x = rng.nextFloat() * N, y = rng.nextFloat() * N, r = 12.f + rng.nextFloat() * 34.f;
    const bool dark = rng.nextFloat() < 0.7f;
    const float a = dark ? 0.05f + rng.nextFloat() * 0.07f : 0.02f + rng.nextFloat() * 0.03f;
    const auto col = dark ? Colour(0xff0e0a06) : Colours::white;
    wrapped([&](float dx, float dy) {
      g.setGradientFill(ColourGradient(col.withAlpha(a), x + dx, y + dy, col.withAlpha(0.f), x + dx + r, y + dy, true));
      g.fillEllipse(x + dx - r, y + dy - r, 2.f * r, 2.f * r);
    });
  }
  for (int i = 0; i < 26; ++i) {  // fine scratches, mostly along the panel
    const float x = rng.nextFloat() * N, y = rng.nextFloat() * N, len = 6.f + rng.nextFloat() * (i < 4 ? 90.f : 32.f);
    const float ang = (rng.nextFloat() - 0.5f) * (rng.nextFloat() < 0.75f ? 0.5f : 2.6f);
    const float ex = x + std::cos(ang) * len, ey = y + std::sin(ang) * len, a = 0.04f + rng.nextFloat() * 0.07f;
    wrapped([&](float dx, float dy) {
      g.setColour(Colours::white.withAlpha(a)); g.drawLine(x + dx, y + dy, ex + dx, ey + dy, 0.7f);
      g.setColour(Colours::black.withAlpha(a * 0.8f)); g.drawLine(x + dx, y + dy + 0.8f, ex + dx, ey + dy + 0.8f, 0.6f);
    });
  }
  for (int i = 0; i < 60; ++i) {  // pits in the paint
    const float x = 2.f + rng.nextFloat() * (N - 4), y = 2.f + rng.nextFloat() * (N - 4), r = 0.5f + rng.nextFloat() * 1.1f;
    g.setColour(Colours::white.withAlpha(0.06f)); g.fillEllipse(x - r, y - r + 0.7f, 2.f * r, 2.f * r);
    g.setColour(Colours::black.withAlpha(0.3f)); g.fillEllipse(x - r, y - r, 2.f * r, 2.f * r);
  }
  for (int i = 0; i < 2600; ++i) {  // grain and dust
    const bool light = rng.nextFloat() < 0.45f;
    g.setColour((light ? Colours::white : Colours::black).withAlpha(light ? 0.03f + rng.nextFloat() * 0.05f : 0.05f + rng.nextFloat() * 0.1f));
    g.fillRect(rng.nextInt(N), rng.nextInt(N), 1, 1);
  }
  return img;
}

// A flake of paint gone from round `c`, bare metal showing (a little rust in it now and then).
static void chip(juce::Graphics& g, Point<float> c, float s, juce::Random& rng, Colour bare) {
  Path p;
  const float stretch = 0.6f + rng.nextFloat() * 0.9f, tilt = rng.nextFloat() * kPi;  // flakes are rarely round
  for (int i = 0; i < 10; ++i) {
    const float a = kTwoPi * (float)i / 10.f + rng.nextFloat() * 0.35f;
    const float rr = s * (0.35f + rng.nextFloat() * 0.8f) * (1.f + (stretch - 1.f) * std::abs(std::cos(a - tilt)));
    const auto pt = c.getPointOnCircumference(rr, a);
    if (i == 0) p.startNewSubPath(pt); else p.lineTo(pt);
  }
  p.closeSubPath();
  p = p.createPathWithRoundedCorners(s * 0.12f);
  g.setColour(Colours::black.withAlpha(0.45f)); g.fillPath(p, juce::AffineTransform::translation(0.f, -0.6f));  // the paint's broken edge
  g.setGradientFill(ColourGradient(bare.brighter(0.1f), c.x - s, c.y - s, bare.darker(0.6f), c.x + s, c.y + s, false));
  g.fillPath(p);
  g.setColour(Colours::white.withAlpha(0.16f)); g.strokePath(p, PathStrokeType(0.5f), juce::AffineTransform::translation(0.f, 0.5f));
  if (rng.nextFloat() < 0.35f) { g.setColour(Colour(0xff7a3a16).withAlpha(0.45f)); g.fillEllipse(Rectangle<float>(s * 0.6f, s * 0.6f).withCentre(c)); }
}

void Theme::drawWear(juce::Graphics& g, Rectangle<float> r, juce::uint32 seed, Colour bare) const {
  if (r.getWidth() < 30.f || r.getHeight() < 18.f) return;
  juce::Random rng((juce::int64)seed * 7919 + (juce::int64)(r.getWidth() * 131.f) + (juce::int64)(r.getHeight() * 17.f));
  juce::Graphics::ScopedSaveState ss(g);
  g.reduceClipRegion(r.getSmallestIntegerContainer());
  // rubbed back along the top edge by hands and racks; grime settled along the bottom
  g.setGradientFill(ColourGradient(Colours::white.withAlpha(0.07f), 0.f, r.getY(), Colours::white.withAlpha(0.f), 0.f, r.getY() + 4.f, false));
  g.fillRect(r.withHeight(4.f));
  const float gh = juce::jmin(40.f, r.getHeight() * 0.25f);
  g.setGradientFill(ColourGradient(Colour(0xff0e0a06).withAlpha(0.f), 0.f, r.getBottom() - gh, Colour(0xff0e0a06).withAlpha(0.24f), 0.f, r.getBottom(), false));
  g.fillRect(r.withTop(r.getBottom() - gh));
  // chips along the edges
  const float per = 2.f * (r.getWidth() + r.getHeight());
  const int n = juce::jlimit(1, 14, (int)(per / 170.f));
  for (int i = 0; i < n; ++i) {
    const float s = 1.6f + rng.nextFloat() * (rng.nextFloat() < 0.15f ? 6.f : 3.2f);
    float pos = rng.nextFloat() * per;
    Point<float> c;
    if (pos < r.getWidth()) c = {r.getX() + pos, r.getY() + s * 0.25f};
    else if ((pos -= r.getWidth()) < r.getHeight()) c = {r.getRight() - s * 0.25f, r.getY() + pos};
    else if ((pos -= r.getHeight()) < r.getWidth()) c = {r.getX() + pos, r.getBottom() - s * 0.25f};
    else c = {r.getX() + s * 0.25f, r.getY() + juce::jmin(pos - r.getWidth(), r.getHeight())};
    chip(g, c, s, rng, bare);
  }
  // a couple of small dings inside, and scuffs
  for (int i = 0, k = rng.nextInt(3); i < k; ++i)
    chip(g, {r.getX() + rng.nextFloat() * r.getWidth(), r.getY() + rng.nextFloat() * r.getHeight()}, 0.9f + rng.nextFloat() * 1.3f, rng, bare);
  for (int i = 0; i < 3; ++i) {
    const float x = r.getX() + rng.nextFloat() * r.getWidth(), y = r.getY() + rng.nextFloat() * r.getHeight(), len = 6.f + rng.nextFloat() * 22.f;
    const float a = (rng.nextFloat() - 0.5f) * 0.9f;
    g.setColour(Colours::white.withAlpha(0.05f + rng.nextFloat() * 0.05f));
    g.drawLine(x, y, x + std::cos(a) * len, y + std::sin(a) * len, 0.8f);
  }
  if (rng.nextFloat() < 0.35f) {  // rust blooming out of a corner
    const Point<float> c(rng.nextBool() ? r.getX() + 3.f : r.getRight() - 3.f, rng.nextBool() ? r.getY() + 3.f : r.getBottom() - 3.f);
    const float rr = 5.f + rng.nextFloat() * 9.f;
    g.setGradientFill(ColourGradient(Colour(0xff7a3a16).withAlpha(0.32f), c.x, c.y, Colour(0xff7a3a16).withAlpha(0.f), c.x + rr, c.y, true));
    g.fillEllipse(Rectangle<float>(2.f * rr, 2.f * rr).withCentre(c));
  }
}

void Theme::drawGrime(juce::Graphics& g, Rectangle<float> r, juce::uint32 seed, float amount) const {
  if (!grimeTile_.isValid()) {  // dirt specks, made once; each part shows its own patch of it
    constexpr int N = 96;
    grimeTile_ = juce::Image(juce::Image::ARGB, N, N, true);
    juce::Graphics tg(grimeTile_);
    juce::Random tr(4711);
    for (int i = 0; i < N * N / 45; ++i) {
      const float x = tr.nextFloat() * (N - 3), y = tr.nextFloat() * (N - 3);
      const float d = 0.6f + tr.nextFloat() * (tr.nextFloat() < 0.1f ? 2.2f : 0.9f);
      tg.setColour(Colour(0xff3b2a17).withAlpha(0.1f + tr.nextFloat() * 0.28f));
      tg.fillEllipse(x, y, d, d);
    }
  }
  juce::Random rng((juce::int64)seed);
  g.setTiledImageFill(grimeTile_, (int)r.getX() - (int)(seed % 96u), (int)r.getY() - (int)((seed >> 8) % 96u), juce::jlimit(0.f, 1.f, amount));
  g.fillRect(r);
  // the smudge where a finger lands, a little below the middle
  const Point<float> c(r.getCentreX() + (rng.nextFloat() - 0.5f) * r.getWidth() * 0.3f, r.getCentreY() + r.getHeight() * 0.12f);
  g.setGradientFill(ColourGradient(Colour(0xff4a3a24).withAlpha(0.16f * amount), c.x, c.y, Colour(0xff4a3a24).withAlpha(0.f),
                                   c.x + r.getWidth() * 0.4f, c.y, true));
  g.fillEllipse(Rectangle<float>(r.getWidth() * 0.8f, r.getHeight() * 0.7f).withCentre(c));
}

// ---------------------------------------------------------------- lamps, keys, rockers
void Theme::drawJewel(juce::Graphics& g, Rectangle<float> d, Colour col, float lit) const {
  const auto c = d.getCentre();
  const float R = d.getWidth() * 0.5f;
  g.setColour(Colours::black.withAlpha(0.6f)); g.fillEllipse(d.translated(0.f, 1.f).expanded(0.5f));
  ColourGradient bz(Colour(0xffe6e6ea), c.x - R * 0.6f, c.y - R * 0.8f, Colour(0xff3a3a3e), c.x + R * 0.6f, c.y + R * 0.9f, false);
  bz.addColour(0.5, Colour(0xff8e8e94));
  g.setGradientFill(bz); g.fillEllipse(d);  // chrome bezel
  const auto lens = d.reduced(R * 0.22f);
  const float L = lens.getWidth() * 0.5f;
  if (lit > 0.01f && glow > 0.f) drawGlow(g, lens, col, R * 1.6f, 0.55f * lit, L);
  const auto base = col.withMultipliedBrightness(0.3f).withMultipliedSaturation(0.9f).interpolatedWith(col.brighter(0.35f), juce::jlimit(0.f, 1.f, lit));
  g.setGradientFill(ColourGradient(base.brighter(0.3f), c.x - L * 0.3f, c.y - L * 0.4f, base.darker(0.6f), c.x + L, c.y + L, true));
  g.fillEllipse(lens);
  for (int i = 0; i < 8; ++i) {  // the cut facets, catching the lamp
    const float a = kTwoPi * (float)i / 8.f;
    const float f = 0.5f + 0.5f * std::cos(a - kLamp);
    g.setColour(Colours::white.withAlpha((0.06f + 0.22f * f) * (0.5f + 0.5f * lit)));
    g.fillEllipse(Rectangle<float>(L * 0.42f, L * 0.42f).withCentre(c.getPointOnCircumference(L * 0.55f, a)));
  }
  if (lit > 0.01f) { g.setColour(Colours::white.withAlpha(0.7f * lit)); g.fillEllipse(Rectangle<float>(L * 0.55f, L * 0.55f).withCentre(c)); }
  g.setColour(Colours::white.withAlpha(0.55f)); g.fillEllipse(Rectangle<float>(L * 0.4f, L * 0.3f).withCentre({c.x - L * 0.35f, c.y - L * 0.45f}));
  g.setColour(Colours::black.withAlpha(0.5f)); g.drawEllipse(lens, 0.6f);
}

Rectangle<float> Theme::hwKeyFace(Rectangle<float> r, float press) {
  auto c = r.reduced(juce::jlimit(2.f, 3.5f, r.getHeight() * 0.13f));
  const float travel = juce::jmin(2.5f, c.getHeight() * 0.12f);
  return c.withTrimmedTop(press * travel).withTrimmedBottom((1.f - press) * travel);
}

Rectangle<float> Theme::drawHwKey(juce::Graphics& g, Rectangle<float> r, Colour cap, bool neutral, float lamp, float press, bool hover,
                                  bool enabled, juce::uint32 seed) const {
  const float br = juce::jmin(rad(3.f) + 0.5f, r.getHeight() * 0.3f);
  // the bezel: a black housing let into the panel, its lower lip catching the light
  g.setColour(Colours::white.withAlpha(0.09f)); g.fillRoundedRectangle(r.translated(0.f, 1.f), br);
  g.setColour(Colour(0xff060606)); g.fillRoundedRectangle(r, br);
  g.setGradientFill(ColourGradient(Colour(0xff121212), 0.f, r.getY(), Colour(0xff222222), 0.f, r.getBottom(), false));
  g.fillRoundedRectangle(r.reduced(1.f), juce::jmax(0.5f, br - 1.f));
  const float inset = juce::jlimit(2.f, 3.5f, r.getHeight() * 0.13f);
  const auto housing = r.reduced(inset);
  const float cr = juce::jmax(1.f, br - inset * 0.6f);
  const auto face = hwKeyFace(r, press);
  const auto body = housing.withTrimmedTop(face.getY() - housing.getY());  // the cap with its side showing below the face
  g.setColour(Colours::black.withAlpha(0.7f)); g.fillRoundedRectangle(housing.translated(0.f, 1.f), cr);
  Colour off, lit;
  const bool dark = neutral && hwDark();
  if (dark) { off = Colour(0xff3a393b); lit = Colour(0xff4a4741); }  // graphite plastic: its legend lights, not the cap
  else if (neutral) { off = Colour(0xffd6ceb9); lit = Colour(0xfffff0c4); }  // cream plastic
  else { off = cap.withMultipliedBrightness(0.6f).withMultipliedSaturation(0.9f); lit = cap.brighter(0.25f); }  // tinted, translucent
  if (hover && enabled) off = off.brighter(0.08f);
  auto col = off.interpolatedWith(lit, juce::jlimit(0.f, 1.f, lamp));
  if (!enabled) col = col.withMultipliedSaturation(0.5f).withMultipliedBrightness(0.75f);
  if (body.getBottom() - face.getBottom() > 0.2f) { g.setColour(col.darker(0.9f)); g.fillRoundedRectangle(body, cr); }
  if (lamp > 0.01f && glow > 0.f) {  // light spilling into the housing round the cap
    juce::Graphics::ScopedSaveState ss(g);
    Path bz; bz.addRoundedRectangle(r.reduced(1.f), juce::jmax(0.5f, br - 1.f)); g.reduceClipRegion(bz);
    drawGlow(g, face, neutral ? Colour(0xffffc970) : cap, inset * 2.f, (dark ? 0.25f : 0.5f) * lamp, cr);
  }
  ColourGradient fg(col.brighter(0.18f), 0.f, face.getY(), col.darker(0.28f), 0.f, face.getBottom(), false);
  fg.addColour(0.5, col);
  g.setGradientFill(fg); g.fillRoundedRectangle(face, cr);
  {
    juce::Graphics::ScopedSaveState ss(g);
    Path cp; cp.addRoundedRectangle(face, cr); g.reduceClipRegion(cp);
    if (lamp > 0.01f) {  // the bulb behind the cap
      g.setGradientFill(ColourGradient((dark ? am() : Colours::white).withAlpha((dark ? 0.16f : 0.5f) * lamp), face.getCentreX(), face.getCentreY(), Colours::white.withAlpha(0.f),
                                       face.getCentreX() + face.getWidth() * 0.6f, face.getCentreY(), true));
      g.fillRect(face);
    }
    // a slightly dished top: in shade just under the top edge
    g.setGradientFill(ColourGradient(Colours::black.withAlpha(0.12f), 0.f, face.getY(), Colours::black.withAlpha(0.f), 0.f,
                                     face.getY() + face.getHeight() * 0.35f, false));
    g.fillRect(face);
    drawGrime(g, face, seed, dark ? 0.5f : neutral ? 1.f : 0.6f);
  }
  drawTopRim(g, face, cr, Colours::white.withAlpha(dark ? 0.18f : 0.35f));
  g.setColour(Colours::black.withAlpha(0.55f)); g.drawRoundedRectangle(face.reduced(0.4f), juce::jmax(0.5f, cr - 0.4f), 0.8f);
  return face;
}

Rectangle<float> Theme::rockerFace(Rectangle<float> r) { return r.reduced(juce::jlimit(1.5f, 2.5f, r.getWidth() * 0.1f)); }
float Theme::rockerSplit(Rectangle<float> face, float tilt) { return face.getY() + face.getHeight() * (0.63f - 0.26f * juce::jlimit(0.f, 1.f, tilt)); }

Rectangle<float> Theme::drawRocker(juce::Graphics& g, Rectangle<float> r, float tilt, Colour lamp, float lit, bool hover, juce::uint32 seed) const {
  const float br = juce::jmin(2.5f, r.getWidth() * 0.2f);
  g.setColour(Colours::white.withAlpha(0.08f)); g.fillRoundedRectangle(r.translated(0.f, 1.f), br);  // the slot
  g.setColour(Colour(0xff050505)); g.fillRoundedRectangle(r, br);
  const auto c = rockerFace(r);
  const float t = juce::jlimit(0.f, 1.f, tilt), split = rockerSplit(c, t);
  const auto up = c.withBottom(split), lo = c.withTop(split);
  const float cr = juce::jmax(1.f, br - 1.f);
  Path body; body.addRoundedRectangle(c, cr);
  {
  juce::Graphics::ScopedSaveState ss(g);
  g.reduceClipRegion(body);
  // cream plastic: the half standing out is lit, the half pressed in lies in shade
  const Colour hi(hover ? 0xfff8f2e3 : 0xffefe8d6), mid(0xffd0c7b1), low(0xff9c927b);
  auto half = [&](Rectangle<float> part, float out, bool upper) {
    const Colour a = hi.interpolatedWith(low.darker(0.15f), (1.f - out) * 0.9f), b = mid.interpolatedWith(low.darker(0.55f), (1.f - out) * 0.9f);
    g.setGradientFill(ColourGradient(upper ? a : b, 0.f, part.getY(), upper ? b : a.darker(0.12f), 0.f, part.getBottom(), false));
    g.fillRect(part);
  };
  half(up, 1.f - t, true);
  half(lo, t, false);
  // the half standing out throws a shadow over the other one, next to the ridge
  const float sh = std::abs(t - 0.5f) * 2.f;
  if (t < 0.5f) g.setGradientFill(ColourGradient(Colours::black.withAlpha(0.35f * sh), 0.f, split, Colours::black.withAlpha(0.f), 0.f, split + lo.getHeight() * 0.6f, false));
  else g.setGradientFill(ColourGradient(Colours::black.withAlpha(0.35f * sh), 0.f, split, Colours::black.withAlpha(0.f), 0.f, split - up.getHeight() * 0.6f, false));
  g.fillRect(c);
  g.setColour(Colours::black.withAlpha(0.45f)); g.fillRect(c.getX(), split - 0.5f, c.getWidth(), 1.f);  // the ridge
  g.setColour(Colours::white.withAlpha(0.25f)); g.fillRect(c.getX(), split + 0.5f, c.getWidth(), 0.8f);
  drawGrime(g, c, seed, 0.8f);
  // the lamp's lens in the upper half
  const float d = juce::jmin(up.getWidth() * 0.62f, up.getHeight() * 0.72f, 9.f);
  if (d >= 3.f) {
    const auto lens = Rectangle<float>(d, d).withCentre(up.getCentre());
    if (lit > 0.01f && glow > 0.f) drawGlow(g, lens, lamp, d * 0.9f, 0.7f * lit, d * 0.5f);
    const auto base = lamp.withMultipliedBrightness(0.24f).withMultipliedSaturation(0.75f).interpolatedWith(lamp.brighter(0.6f), juce::jlimit(0.f, 1.f, lit));
    g.setColour(Colours::black.withAlpha(0.4f)); g.fillEllipse(lens.expanded(0.8f));
    g.setGradientFill(ColourGradient(base.brighter(0.4f), lens.getX() + d * 0.3f, lens.getY() + d * 0.25f, base.darker(0.5f), lens.getRight(), lens.getBottom(), true));
    g.fillEllipse(lens);
    if (lit > 0.01f) { g.setColour(Colours::white.withAlpha(0.8f * lit)); g.fillEllipse(lens.reduced(d * 0.26f)); }
    g.setColour(Colours::white.withAlpha(0.5f)); g.fillEllipse(Rectangle<float>(d * 0.32f, d * 0.24f).withCentre({lens.getX() + d * 0.34f, lens.getY() + d * 0.3f}));
  }
  }
  g.setColour(Colours::black.withAlpha(0.5f)); g.strokePath(body, PathStrokeType(0.7f));
  return lo;
}

// ---------------------------------------------------------------- knob, screws
void drawFlutedKnob(juce::Graphics& g, Rectangle<float> k, float angle) {
  const auto c = k.getCentre();
  const float R = k.getWidth() * 0.5f;
  const int N = R > 20.f ? 10 : 8;  // lobes
  Path body;
  const int steps = N * 12;
  for (int i = 0; i <= steps; ++i) {
    const float a = kTwoPi * (float)i / (float)steps;
    const float w = 0.5f + 0.5f * std::cos((float)N * (a - angle));
    const auto p = c.getPointOnCircumference(R * (0.84f + 0.16f * std::sqrt(w)), a);
    if (i == 0) body.startNewSubPath(p); else body.lineTo(p);
  }
  body.closeSubPath();
  ColourGradient bg(Colour(0xff3c3c3f), c.x - R * 0.35f, c.y - R * 0.45f, Colour(0xff050505), c.x + R, c.y + R, true);
  bg.addColour(0.45, Colour(0xff141415));
  g.setGradientFill(bg); g.fillPath(body);  // glossy black bakelite
  for (int i = 0; i < N; ++i) {  // each lobe's rounded tip catches the lamp; they glint in turn as the knob turns
    const float la = angle + kTwoPi * (float)i / (float)N;
    const float f = 0.5f + 0.5f * std::cos(la - kLamp);
    g.setColour(Colours::white.withAlpha(0.04f + 0.3f * f * f));
    g.fillEllipse(Rectangle<float>(R * 0.16f, R * 0.16f).withCentre(c.getPointOnCircumference(R * 0.9f, la)));
  }
  g.setColour(Colours::black.withAlpha(0.8f)); g.strokePath(body, PathStrokeType(0.8f));
  // the raised boss in the middle, with a dished top
  const float rb = R * 0.62f;
  const auto boss = Rectangle<float>(2.f * rb, 2.f * rb).withCentre(c);
  g.setColour(Colours::black.withAlpha(0.6f)); g.fillEllipse(boss.translated(R * 0.03f, R * 0.06f).expanded(R * 0.04f));
  g.setGradientFill(ColourGradient(Colour(0xff2e2e31), boss.getX() + rb * 0.5f, boss.getY() + rb * 0.4f, Colour(0xff070707), boss.getRight(), boss.getBottom(), true));
  g.fillEllipse(boss);
  Path rim; rim.addCentredArc(c.x, c.y, rb - 0.8f, rb - 0.8f, 0.f, -2.2f, 0.4f, true);
  g.setColour(Colours::white.withAlpha(0.32f));
  g.strokePath(rim, PathStrokeType(juce::jmax(0.8f, R * 0.05f), PathStrokeType::curved, PathStrokeType::rounded));
  const float rd = rb * 0.62f;
  const auto dish = Rectangle<float>(2.f * rd, 2.f * rd).withCentre(c);
  g.setGradientFill(ColourGradient(Colour(0xff020202), dish.getX(), dish.getY(), Colour(0xff1c1c1e), dish.getRight(), dish.getBottom(), false));
  g.fillEllipse(dish);
  Path lip; lip.addCentredArc(c.x, c.y, rd, rd, 0.f, 1.2f, 3.4f, true);  // concave: its far (lower right) edge is lit
  g.setColour(Colours::white.withAlpha(0.14f)); g.strokePath(lip, PathStrokeType(juce::jmax(0.7f, R * 0.035f)));
  // years of fingers: a dull patch on the boss that turns with the knob; the lamp's reflection stays put
  g.setColour(Colour(0xff6a655c).withAlpha(0.09f));
  g.fillEllipse(Rectangle<float>(rb * 0.9f, rb * 0.6f).withCentre(c.getPointOnCircumference(rb * 0.45f, angle + 2.4f)));
  g.setGradientFill(ColourGradient(Colours::white.withAlpha(0.28f), c.x - rb * 0.45f, c.y - rb * 0.5f, Colours::white.withAlpha(0.f),
                                   c.x + rb * 0.05f, c.y - rb * 0.5f, true));
  g.fillEllipse(boss);
}

void drawWornScrew(juce::Graphics& g, Point<float> c, float R) {
  const juce::uint32 h = (juce::uint32)(c.x * 92821.f) * 2654435761u ^ (juce::uint32)(c.y * 68917.f) * 40503u;
  juce::Random rng((juce::int64)h);
  const float pick = rng.nextFloat();
  const int kind = pick < 0.66f ? 0 : pick < 0.86f ? 1 : 2;  // zinc Phillips, brass slotted, rusted Phillips
  const float rot = rng.nextFloat() * kPi;
  const auto s = Rectangle<float>(2.f * R, 2.f * R).withCentre(c);
  g.setColour(Colours::white.withAlpha(0.1f)); g.fillEllipse(s.expanded(1.4f).translated(0.f, 0.8f));  // the countersink
  g.setColour(Colours::black.withAlpha(0.75f)); g.fillEllipse(s.expanded(1.2f));
  static const juce::uint32 cols[3][3] = {{0xffe2e3e6, 0xff8d8f94, 0xff35363a}, {0xfff3dc8f, 0xffb08a3a, 0xff4f3a12}, {0xffb98a6a, 0xff7a4b2b, 0xff2e1a0d}};
  const auto& cc = cols[kind];
  ColourGradient cg(Colour(cc[0]), s.getX() + R * 0.6f, s.getY() + R * 0.5f, Colour(cc[2]), s.getRight(), s.getBottom(), true);
  cg.addColour(0.55, Colour(cc[1]));
  g.setGradientFill(cg); g.fillEllipse(s);
  for (int i = 0, n = kind == 2 ? 7 : kind == 1 ? 3 : 2; i < n; ++i) {  // tarnish and rust
    const float d = R * (0.2f + rng.nextFloat() * 0.35f);
    g.setColour(Colour(kind == 1 ? 0xff3a4a2a : 0xff6e3412).withAlpha(0.25f + rng.nextFloat() * 0.3f));
    g.fillEllipse(Rectangle<float>(d, d).withCentre(c.getPointOnCircumference(R * rng.nextFloat() * 0.85f, rng.nextFloat() * kTwoPi)));
  }
  Path rec;  // Phillips cross or a slot, its far edge lit
  const float L = R * 0.68f, W = juce::jmax(1.f, R * 0.26f);
  rec.addRoundedRectangle(-L, -W / 2.f, 2.f * L, W, W * 0.3f);
  if (kind != 1) rec.addRoundedRectangle(-W / 2.f, -L, W, 2.f * L, W * 0.3f);
  g.setColour(Colours::white.withAlpha(0.28f)); g.fillPath(rec, juce::AffineTransform::rotation(rot).translated(c.x + 0.5f, c.y + 0.6f));
  g.setColour(Colour(0xee0c0c0c)); g.fillPath(rec, juce::AffineTransform::rotation(rot).translated(c.x, c.y));
  if (rng.nextFloat() < 0.5f) {  // a screwdriver slip: a bright nick on the rim
    const float a = rng.nextFloat() * kTwoPi;
    Path nick; nick.addCentredArc(c.x, c.y, R * 0.82f, R * 0.82f, 0.f, a, a + 0.5f, true);
    g.setColour(Colours::white.withAlpha(0.45f)); g.strokePath(nick, PathStrokeType(0.7f));
  }
  g.setColour(Colours::black.withAlpha(0.6f)); g.drawEllipse(s, 0.7f);
}

// ---------------------------------------------------------------- dial VU
void paintDialVu(juce::Graphics& g, Rectangle<float> b, const juce::String& word, float lv) {
  auto& t = T();
  const float s = juce::jmin(b.getWidth() / 120.f, b.getHeight() / 70.f);
  const Rectangle<float> box(b.getX() + (b.getWidth() - 120.f * s) / 2.f, b.getY() + (b.getHeight() - 70.f * s) / 2.f, 120.f * s, 70.f * s);
  // grey-green enamel bezel, worn through at the edges
  const Colour paint(0xffa3b6ad);
  g.setColour(Colours::black.withAlpha(0.6f)); g.fillRoundedRectangle(box.translated(0.f, 1.5f), 4.f * s);
  g.setGradientFill(ColourGradient(paint.brighter(0.12f), 0.f, box.getY(), paint.darker(0.25f), 0.f, box.getBottom(), false));
  g.fillRoundedRectangle(box, 4.f * s);
  t.drawWear(g, box, (juce::uint32)word.hashCode(), Colour(0xff3c3b37));
  // the window: an arched top
  const auto w = box.reduced(6.f * s, 0.f).withTrimmedTop(5.f * s).withTrimmedBottom(6.f * s);
  Path win;
  win.startNewSubPath(w.getX(), w.getBottom());
  win.lineTo(w.getX(), w.getY() + w.getHeight() * 0.3f);
  win.cubicTo(w.getX() + w.getWidth() * 0.12f, w.getY(), w.getRight() - w.getWidth() * 0.12f, w.getY(), w.getRight(), w.getY() + w.getHeight() * 0.3f);
  win.lineTo(w.getRight(), w.getBottom());
  win.closeSubPath();
  win = win.createPathWithRoundedCorners(3.f * s);
  const Point<float> pv(w.getCentreX(), w.getBottom() + 4.f * s);  // the needle's pivot, under the cover
  const float Rs = w.getHeight() * 0.86f;
  auto ang = [](float p) { return juce::degreesToRadians(-48.f + 96.f * p); };
  auto pOfDb = [](float db) { return std::pow(10.f, db / 20.f) / 1.41254f; };  // VU law: 0 VU at 71 %, +3 VU at full scale
  const Colour ink(0xffefeee8), red(0xffd9472c);
  {
    juce::Graphics::ScopedSaveState ss(g);
    g.reduceClipRegion(win);
    g.setColour(Colour(0xff1b1c1a)); g.fillPath(win);
    g.setGradientFill(ColourGradient(Colours::transparentBlack, w.getCentreX(), w.getCentreY(), Colours::black.withAlpha(0.45f), w.getX(), w.getY(), true));
    g.fillPath(win);  // darker towards the edges
    juce::Random rng(31);
    for (int i = 0; i < 40; ++i) {  // dust under the glass
      g.setColour(Colours::white.withAlpha(0.04f + rng.nextFloat() * 0.08f));
      g.fillEllipse(w.getX() + rng.nextFloat() * w.getWidth(), w.getY() + rng.nextFloat() * w.getHeight(), 0.6f + rng.nextFloat(), 0.6f + rng.nextFloat());
    }
    auto tick = [&](float p, float len, float wid, Colour col) {
      const float a = ang(p);
      g.setColour(col); g.drawLine(juce::Line<float>(pv.getPointOnCircumference(Rs - len, a), pv.getPointOnCircumference(Rs, a)), wid);
    };
    Path band; band.addCentredArc(pv.x, pv.y, Rs - 1.5f * s, Rs - 1.5f * s, 0.f, ang(pOfDb(0.f)), ang(1.f), true);
    g.setColour(red); g.strokePath(band, PathStrokeType(2.2f * s));
    for (int k = 0; k <= 28; ++k) {  // minor ticks: every 5 % of the modulation scale
      const float p = 0.708f * (float)k / 20.f;
      if (p > 1.001f) break;
      tick(p, 3.5f * s, 0.8f * s, p > 0.709f ? red : ink.withAlpha(0.8f));
    }
    const float dbs[] = {-20.f, -10.f, -7.f, -5.f, -3.f, -2.f, -1.f, 0.f, 1.f, 2.f, 3.f};
    const auto font = juce::Font(juce::FontOptions("Georgia", 7.5f * s, juce::Font::bold));
    g.setFont(font);
    float lastEdge = -1e9f;
    for (float db : dbs) {
      const float p = pOfDb(db);
      tick(p, (db == 0.f ? 8.f : 6.5f) * s, (db == 0.f ? 1.8f : 1.3f) * s, db > 0.f ? red : ink);
      const juce::String txt(std::abs((int)db));
      const float tw = juce::GlyphArrangement::getStringWidth(font, txt);
      const auto pt = pv.getPointOnCircumference(Rs + 5.f * s, ang(p));
      if (pt.x - tw / 2.f < lastEdge + 1.5f * s) continue;  // too close to the last number (small meters)
      lastEdge = pt.x + tw / 2.f;
      g.setColour(db > 0.f ? red : ink);
      g.drawText(txt, Rectangle<float>(tw + 4.f, 9.f * s).withCentre(pt), juce::Justification::centred, false);
    }
    g.setFont(juce::Font(juce::FontOptions("Georgia", 9.f * s, juce::Font::bold)));
    if (s >= 1.15f) {  // the - and + at the ends (no room on small meters)
    g.setColour(ink);
    g.drawText(juce::String(juce::CharPointer_UTF8("\xe2\x88\x92")), Rectangle<float>(10.f * s, 10.f * s).withCentre(pv.getPointOnCircumference(Rs + 4.f * s, ang(0.f) - 0.13f)),
               juce::Justification::centred, false);
    g.setColour(red);
    g.drawText("+", Rectangle<float>(10.f * s, 10.f * s).withCentre(pv.getPointOnCircumference(Rs + 4.f * s, ang(1.f) + 0.1f)), juce::Justification::centred, false);
    }
    // the printing: the maker's line and the big word
    g.setColour(ink.withAlpha(0.9f));
    g.setFont(Theme::spaced(juce::Font(juce::FontOptions("Bahnschrift", 4.2f * s, juce::Font::bold)), 0.18f));
    g.drawText("AIRDAW", Rectangle<float>(w.getX(), box.getY() + 29.f * s, w.getWidth(), 4.5f * s), juce::Justification::centred, false);
    g.setFont(Theme::spaced(juce::Font(juce::FontOptions("Bahnschrift Condensed", 15.f * s, juce::Font::bold)), 0.04f));
    g.drawText(word.toUpperCase(), Rectangle<float>(w.getX(), box.getY() + 33.f * s, w.getWidth(), 14.f * s), juce::Justification::centred, false);
    if (s >= 0.95f) {  // the small print plate
      g.setFont(juce::Font(juce::FontOptions("Bahnschrift", 3.6f * s, juce::Font::bold)));
      g.drawText("TYPE VU-1", Rectangle<float>(w.getX() + 3.f * s, box.getY() + 52.f * s, 30.f * s, 4.f * s), juce::Justification::left, false);
      g.drawText(juce::String(juce::CharPointer_UTF8("0 VU = \xe2\x88\x92" "18 dBFS")), Rectangle<float>(w.getRight() - 33.f * s, box.getY() + 52.f * s, 30.f * s, 4.f * s),
                 juce::Justification::right, false);
    }
    // the needle: a thin rod from the pivot, a white lance towards the scale; it floats above the face and casts a shadow
    const float db = lv * 23.f - 20.f;
    const float a = ang(juce::jlimit(-0.03f, 1.05f, pOfDb(db)));
    const float L = Rs - 1.5f * s, sp0 = Rs * 0.56f, wMax = 2.8f * s;
    Path nd;
    nd.addRectangle(-0.45f * s, -sp0, 0.9f * s, sp0);
    nd.startNewSubPath(-0.55f * s, -sp0);
    nd.lineTo(-wMax / 2.f, -(sp0 + (L - sp0) * 0.18f));
    nd.lineTo(0.f, -L);
    nd.lineTo(wMax / 2.f, -(sp0 + (L - sp0) * 0.18f));
    nd.lineTo(0.55f * s, -sp0);
    nd.closeSubPath();
    const auto at = juce::AffineTransform::rotation(a).translated(pv.x, pv.y);
    g.setColour(Colours::black.withAlpha(0.45f)); g.fillPath(nd, at.translated(1.6f * s, 2.2f * s));
    g.setColour(Colour(0xffecebe6)); g.fillPath(nd, at);
    g.setColour(Colours::black.withAlpha(0.35f)); g.strokePath(nd, PathStrokeType(0.4f * s), at);
    // the painted cover over the pivot, rising into the window, with its zero-adjust screw
    const auto hump = Rectangle<float>(34.f * s, 34.f * s).withCentre(pv);
    g.setColour(Colours::black.withAlpha(0.5f)); g.fillEllipse(hump.expanded(1.4f * s).translated(0.f, -0.6f * s));
    g.setGradientFill(ColourGradient(paint.brighter(0.1f), 0.f, hump.getY(), paint.darker(0.3f), 0.f, pv.y, false));
    g.fillEllipse(hump);
    if (s >= 0.6f) drawWornScrew(g, {pv.x, pv.y - 11.f * s}, 2.4f * s);
    // the glass: a soft reflection across the upper left
    g.setGradientFill(ColourGradient(Colours::white.withAlpha(0.08f), w.getX(), w.getY(), Colours::white.withAlpha(0.f),
                                     w.getX() + w.getWidth() * 0.5f, w.getY() + w.getHeight() * 0.6f, false));
    g.fillPath(win);
  }
  g.setColour(Colours::black.withAlpha(0.7f)); g.strokePath(win, PathStrokeType(1.2f * s));  // the window's edge
  g.setColour(Colours::white.withAlpha(0.14f)); g.strokePath(win, PathStrokeType(0.6f * s), juce::AffineTransform::translation(0.f, 0.9f * s));
  if (s >= 0.7f) drawWornScrew(g, {w.getRight() - 2.f * s, box.getY() + 4.5f * s}, 2.6f * s);
  g.setColour(Colours::black); g.drawRoundedRectangle(box, 4.f * s, 1.2f);
}

}  // namespace ui

namespace ui {

// ---------------------------------------------------------------- worn fader caps and slots
// Every cap is its own: the plastic's shade, how much of the index paint is left, chips, scratches, and now and then
// one that sits crooked on a bent stem. Lit from above-left: the rounded sides pick up a highlight band on the left
// and fall into shade on the right, the slanted top catches the ceiling light, the grooves are cut in.
void Theme::drawWornFader(juce::Graphics& g, Rectangle<float> cap, juce::uint32 seed) const {
  juce::Random rng((juce::int64)seed * 48271 + 11);
  const float crookChance = rng.nextFloat();
  const float tiltDeg = crookChance < 0.18f ? (rng.nextBool() ? 1.f : -1.f) * (1.6f + rng.nextFloat() * 2.4f) : (rng.nextFloat() - 0.5f) * 0.9f;
  const float dx = (rng.nextFloat() - 0.5f) * 1.4f;
  static const juce::uint32 tones[] = {0xff161618, 0xff1d1a17, 0xff202124, 0xff121214, 0xff191a1c};
  static const juce::uint32 inks[] = {0xffe9e2cf, 0xfff1f0ec, 0xffd9c99e, 0xffe4dcc6};
  const Colour tone(tones[rng.nextInt(5)]), ink(inks[rng.nextInt(4)]);
  const float wear = 0.3f + rng.nextFloat() * 0.7f;
  cap = cap.translated(dx, 0.f);
  const auto c = cap.getCentre();
  // contact shadow on the panel: tight and dark under the cap, a softer one further out
  g.setColour(Colours::black.withAlpha(0.28f)); g.fillRoundedRectangle(cap.translated(1.5f, 6.f).expanded(3.f, 2.f), 6.f);
  g.setColour(Colours::black.withAlpha(0.5f)); g.fillRoundedRectangle(cap.translated(0.8f, 3.f).expanded(0.5f, 0.5f), 4.f);
  juce::Graphics::ScopedSaveState ss(g);
  g.addTransform(juce::AffineTransform::rotation(juce::degreesToRadians(tiltDeg), c.x, c.y));
  // the silhouette: a touch narrower at the top (we look down onto its slanted top)
  Path body;
  const float inT = 1.6f, rc = 3.5f;
  body.startNewSubPath(cap.getX() + inT, cap.getY());
  body.lineTo(cap.getRight() - inT, cap.getY());
  body.lineTo(cap.getRight(), cap.getBottom());
  body.lineTo(cap.getX(), cap.getBottom());
  body.closeSubPath();
  body = body.createPathWithRoundedCorners(rc);
  ColourGradient hg(tone.brighter(0.35f), cap.getX(), 0.f, tone.darker(0.7f), cap.getRight(), 0.f, false);
  hg.addColour(0.13, tone.brighter(0.75f));  // the highlight band down the rounded left side
  hg.addColour(0.3, tone.brighter(0.12f));
  hg.addColour(0.7, tone);
  hg.addColour(0.9, tone.darker(0.4f));
  g.setGradientFill(hg); g.fillPath(body);
  g.reduceClipRegion(body);
  const float H = cap.getHeight(), top = cap.getY(), frontY = cap.getBottom() - H * 0.2f;
  // the slanted top catches the ceiling light; the front face below is in shade, with a lit chamfer edge above it
  g.setGradientFill(ColourGradient(Colours::white.withAlpha(0.2f), 0.f, top, Colours::white.withAlpha(0.f), 0.f, top + H * 0.34f, false));
  g.fillRect(cap.withHeight(H * 0.34f));
  g.setGradientFill(ColourGradient(Colours::black.withAlpha(0.25f), 0.f, frontY, Colours::black.withAlpha(0.55f), 0.f, cap.getBottom(), false));
  g.fillRect(cap.withTop(frontY));
  g.setColour(Colours::white.withAlpha(0.16f)); g.fillRect(cap.getX(), frontY - 0.5f, cap.getWidth(), 1.f);
  // grooves cut across the top, bowed a little (the top is dished)
  for (float y = top + 5.f; y < frontY - 4.f; y += 3.4f) {
    if (std::abs(y - c.y) < 4.f) continue;  // the index line goes there
    Path gr; gr.startNewSubPath(cap.getX() + 2.f, y); gr.quadraticTo(c.x, y + 1.2f, cap.getRight() - 2.f, y);
    g.setColour(Colours::black.withAlpha(0.5f)); g.strokePath(gr, PathStrokeType(0.9f));
    g.setColour(Colours::white.withAlpha(0.09f)); g.strokePath(gr, PathStrokeType(0.7f), juce::AffineTransform::translation(0.f, 0.9f));
  }
  // the index line: paint in a cut groove, worn away in places
  const float iy = c.y - 1.5f;
  g.setColour(Colours::black.withAlpha(0.75f)); g.fillRect(cap.getX(), iy - 0.6f, cap.getWidth(), 4.2f);
  g.setColour(ink); g.fillRect(cap.getX(), iy, cap.getWidth(), 2.8f);
  g.setColour(Colours::white.withAlpha(0.35f)); g.fillRect(cap.getX(), iy, cap.getWidth(), 0.7f);
  for (int i = 0, n = 1 + (int)(wear * 4.f); i < n; ++i) {  // worn through to the plastic
    const float x = cap.getX() + rng.nextFloat() * cap.getWidth(), w = 1.f + rng.nextFloat() * 4.f * wear;
    g.setColour(tone.brighter(0.15f).withAlpha(0.85f)); g.fillRect(x, iy + (rng.nextBool() ? 0.f : 1.2f), w, 1.6f + rng.nextFloat() * 1.2f);
  }
  g.setColour(Colour(0xff3b2a17).withAlpha(0.25f * wear)); g.fillRect(cap.getX(), iy + 2.f, cap.getWidth(), 0.8f);  // grime along its lower edge
  // gloss: the lamp's streak on the upper left, and a polished patch where the finger rests
  g.setGradientFill(ColourGradient(Colours::white.withAlpha(0.22f), cap.getX() + cap.getWidth() * 0.28f, top + H * 0.18f, Colours::white.withAlpha(0.f),
                                   cap.getX() + cap.getWidth() * 0.62f, top + H * 0.18f, true));
  g.fillEllipse(cap.getX() + 2.f, top + 2.f, cap.getWidth() * 0.55f, H * 0.3f);
  g.setGradientFill(ColourGradient(Colours::white.withAlpha(0.07f + 0.08f * wear), c.x, c.y + H * 0.12f, Colours::white.withAlpha(0.f),
                                   c.x + cap.getWidth() * 0.45f, c.y + H * 0.12f, true));
  g.fillRect(cap);
  // scratches, dust in the grooves, a chip or two off the edges
  for (int i = 0, n = 1 + rng.nextInt(4); i < n; ++i) {
    const float x = cap.getX() + rng.nextFloat() * cap.getWidth(), y = top + rng.nextFloat() * H, l = 3.f + rng.nextFloat() * 9.f;
    const float a = (rng.nextFloat() - 0.5f) * 1.6f;
    g.setColour(Colours::white.withAlpha(0.08f + rng.nextFloat() * 0.12f)); g.drawLine(x, y, x + std::cos(a) * l, y + std::sin(a) * l, 0.5f);
  }
  for (int i = 0; i < 14; ++i) {
    g.setColour(Colour(0xffbdb6a6).withAlpha(0.12f + rng.nextFloat() * 0.18f));
    g.fillEllipse(cap.getX() + 2.f + rng.nextFloat() * (cap.getWidth() - 4.f), top + 5.f + 3.4f * (float)rng.nextInt(juce::jmax(1, (int)((frontY - top - 9.f) / 3.4f))), 0.8f, 0.8f);
  }
  for (int i = 0, n = rng.nextFloat() < 0.6f * wear ? 1 + rng.nextInt(2) : 0; i < n; ++i) {
    const bool left = rng.nextBool(), upper = rng.nextBool();
    const Point<float> p(left ? cap.getX() + 1.f : cap.getRight() - 1.f, upper ? top + 2.f + rng.nextFloat() * 6.f : cap.getBottom() - 2.f - rng.nextFloat() * 6.f);
    const float s = 1.2f + rng.nextFloat() * 1.6f;
    g.setColour(tone.brighter(0.9f).withAlpha(0.55f)); g.fillEllipse(Rectangle<float>(s * 1.4f, s).withCentre(p));
  }
  g.setColour(Colours::white.withAlpha(0.2f)); g.fillRect(cap.getX() + inT + 1.f, top + 0.5f, cap.getWidth() - 2.f * inT - 2.f, 1.f);
  g.setColour(Colours::black.withAlpha(0.85f)); g.strokePath(body, PathStrokeType(1.6f));  // (half of it inside the clip)
}

void Theme::drawFaderSlot(juce::Graphics& g, Rectangle<float> slot) const {
  // a slot cut in the panel: dark, a glimpse of the rail deep inside, the lower lip catching the light
  g.setColour(Colours::white.withAlpha(0.09f)); g.fillRoundedRectangle(slot.translated(0.f, 1.f).expanded(0.5f), 2.5f);
  g.setColour(Colour(0xff020202)); g.fillRoundedRectangle(slot, 2.5f);
  g.setGradientFill(ColourGradient(Colours::black, slot.getX(), 0.f, Colour(0xff1a1a1a), slot.getRight(), 0.f, false));
  g.fillRect(slot.reduced(1.5f, 3.f));
  g.setColour(Colour(0xff3a3936).withAlpha(0.7f)); g.fillRect(slot.getCentreX() + 0.5f, slot.getY() + 4.f, 0.8f, slot.getHeight() - 8.f);
  g.setColour(Colour(0xff8a8170).withAlpha(0.18f));  // dust caught at the ends
  g.fillRect(slot.reduced(1.f, 0.f).withHeight(3.f).translated(0.f, 1.f));
  g.fillRect(slot.reduced(1.f, 0.f).withTop(slot.getBottom() - 4.f));
}

// ---------------------------------------------------------------- Hardware II: bat toggles, fin knob, lamp-lit VU
Rectangle<float> Theme::batLegend(Rectangle<float> r) { return r.withWidth(r.getWidth() * 0.4f); }

Rectangle<float> Theme::drawBatToggle(juce::Graphics& g, Rectangle<float> r, float pos, Colour lamp, float lit, bool hover, juce::uint32 seed) const {
  // a printed legend on the left; on the right the lamp over a chrome bat-handle toggle
  const auto right = r.withTrimmedLeft(r.getWidth() * 0.36f);
  const float jd = juce::jmin(right.getWidth() * 0.62f, 7.5f);
  drawJewel(g, Rectangle<float>(jd, jd).withCentre({right.getCentreX(), right.getY() + jd * 0.5f + 0.5f}), lamp, lit);
  const auto area = right.withTrimmedTop(jd + 1.f);
  const float s = juce::jmin(area.getWidth(), area.getHeight());
  const Point<float> c(area.getCentreX(), area.getCentreY());
  const float n = s * 0.3f;
  Path hex;  // the nut
  for (int i = 0; i < 6; ++i) {
    const auto p = c.getPointOnCircumference(n * 1.12f, kPi / 6.f + (float)i * kPi / 3.f);
    if (i == 0) hex.startNewSubPath(p); else hex.lineTo(p);
  }
  hex.closeSubPath();
  g.setColour(Colours::black.withAlpha(0.6f)); g.fillPath(hex, juce::AffineTransform::translation(0.6f, 1.2f));
  g.setGradientFill(ColourGradient(Colour(0xffd4d4d8), c.x - n, c.y - n, Colour(0xff3e3f44), c.x + n, c.y + n, false));
  g.fillPath(hex);
  g.setColour(Colours::black.withAlpha(0.7f)); g.strokePath(hex, PathStrokeType(0.6f));
  g.setGradientFill(ColourGradient(Colour(0xff161618), c.x, c.y - n * 0.6f, Colour(0xff5a5a60), c.x, c.y + n * 0.6f, false));
  g.fillEllipse(Rectangle<float>(n * 1.15f, n * 1.15f).withCentre(c));
  // the bat: up (pos 0) or down (pos 1); on its way through the middle it points at you and looks short
  const float d = -1.f + 2.f * juce::jlimit(0.f, 1.f, pos);
  const float dir = d >= 0.f ? 1.f : -1.f, len = juce::jmax(s * 0.5f, r.getHeight() * 0.42f) * juce::jmax(0.2f, std::abs(d));
  const float baseW = n * 0.5f, tipW = n * 0.85f;
  const Point<float> tip(c.x, c.y + dir * len);
  Path bat;
  bat.startNewSubPath(c.x - baseW / 2.f, c.y); bat.lineTo(tip.x - tipW / 2.f, tip.y); bat.lineTo(tip.x + tipW / 2.f, tip.y);
  bat.lineTo(c.x + baseW / 2.f, c.y); bat.closeSubPath();
  bat.addEllipse(tip.x - tipW * 0.62f, tip.y - tipW * 0.55f, tipW * 1.24f, tipW * 1.1f);
  g.setColour(Colours::black.withAlpha(0.55f)); g.fillPath(bat, juce::AffineTransform::translation(1.f, 1.8f));
  ColourGradient bg(Colour(0xff6c6d72), tip.x - tipW, 0.f, Colour(0xff3a3b40), tip.x + tipW, 0.f, false);
  bg.addColour(0.38, Colour(hover ? 0xffffffff : 0xffe8e8ec)); bg.addColour(0.62, Colour(0xff9a9ba0));
  g.setGradientFill(bg); g.fillPath(bat);
  juce::Random rng((juce::int64)seed);
  g.setColour(Colour(0xff4a4030).withAlpha(0.2f + 0.2f * rng.nextFloat()));  // tarnish near the ball
  g.fillEllipse(Rectangle<float>(tipW * 0.7f, tipW * 0.5f).withCentre(tip.translated((rng.nextFloat() - 0.5f) * tipW * 0.5f, 0.f)));
  g.setColour(Colours::black.withAlpha(0.6f)); g.strokePath(bat, PathStrokeType(0.6f));
  return batLegend(r);
}

void drawFinKnob(juce::Graphics& g, Rectangle<float> k, float angle) {
  const auto c = k.getCentre();
  const float R = k.getWidth() * 0.5f, rb = R * 0.8f;
  // the round black body, a fine knurl round its edge (it turns with the knob)
  g.setGradientFill(ColourGradient(Colour(0xff3a3a3d), c.x - rb * 0.35f, c.y - rb * 0.45f, Colour(0xff050505), c.x + rb, c.y + rb, true));
  g.fillEllipse(Rectangle<float>(2.f * rb, 2.f * rb).withCentre(c));
  const int N = juce::jmax(24, (int)(rb * 2.2f));
  for (int i = 0; i < N; ++i) {
    const float a = angle + kTwoPi * (float)i / (float)N;
    g.setColour(i % 2 ? Colours::black.withAlpha(0.45f) : Colours::white.withAlpha(0.06f + 0.12f * (0.5f + 0.5f * std::cos(a - kLamp))));
    g.drawLine(juce::Line<float>(c.getPointOnCircumference(rb * 0.86f, a), c.getPointOnCircumference(rb - 0.4f, a)), 0.8f);
  }
  Path rim; rim.addCentredArc(c.x, c.y, rb - 0.6f, rb - 0.6f, 0.f, -2.2f, 0.4f, true);
  g.setColour(Colours::white.withAlpha(0.25f)); g.strokePath(rim, PathStrokeType(0.9f));
  // the fin: an oxblood bar across the knob, broad at the back, tapering to the pointer
  const float wb = R * 0.26f, wf = R * 0.13f;
  Path fin, lft, rgt;
  fin.startNewSubPath(-wb, R * 0.8f); fin.lineTo(-wf, -R * 0.8f); fin.lineTo(0.f, -R * 0.98f); fin.lineTo(wf, -R * 0.8f); fin.lineTo(wb, R * 0.8f);
  fin.quadraticTo(0.f, R * 1.02f, -wb, R * 0.8f); fin.closeSubPath();
  lft.startNewSubPath(-wb, R * 0.8f); lft.lineTo(-wf, -R * 0.8f); lft.lineTo(0.f, -R * 0.98f); lft.lineTo(0.f, R * 0.95f); lft.closeSubPath();
  rgt.startNewSubPath(wb, R * 0.8f); rgt.lineTo(wf, -R * 0.8f); rgt.lineTo(0.f, -R * 0.98f); rgt.lineTo(0.f, R * 0.95f); rgt.closeSubPath();
  const auto at = juce::AffineTransform::rotation(angle).translated(c.x, c.y);
  g.setColour(Colours::black.withAlpha(0.55f)); g.fillPath(fin, at.translated(R * 0.06f, R * 0.11f));
  // its two slopes: the one facing the lamp is lit, the other in shade (they swap as the knob turns)
  const float fl = std::cos(angle - kPi * 0.5f - kLamp);  // the left slope's normal against the lamp
  const Colour base(0xff74161f);
  g.setColour(base.withMultipliedBrightness(0.75f + 0.55f * fl)); g.fillPath(lft, at);
  g.setColour(base.withMultipliedBrightness(0.75f - 0.55f * fl)); g.fillPath(rgt, at);
  Path ridge; ridge.startNewSubPath(0.f, R * 0.9f); ridge.lineTo(0.f, -R * 0.95f);
  g.setColour(Colours::white.withAlpha(0.22f)); g.strokePath(ridge, PathStrokeType(0.7f), at);
  g.setColour(Colours::black.withAlpha(0.6f)); g.strokePath(fin, PathStrokeType(0.7f), at);
  g.setGradientFill(ColourGradient(Colours::white.withAlpha(0.3f), c.x - R * 0.3f, c.y - R * 0.35f, Colours::white.withAlpha(0.f), c.x + R * 0.05f, c.y - R * 0.35f, true));
  g.fillPath(fin, at);  // the lamp's reflection, fixed while the knob turns
}

void paintLampVu(juce::Graphics& g, Rectangle<float> b, const juce::String& word, float lv) {
  auto& t = T();
  const float s = juce::jmin(b.getWidth() / 120.f, b.getHeight() / 70.f);
  const Rectangle<float> box(b.getX() + (b.getWidth() - 120.f * s) / 2.f, b.getY() + (b.getHeight() - 70.f * s) / 2.f, 120.f * s, 70.f * s);
  // a black bezel, scuffed
  g.setColour(Colours::black.withAlpha(0.6f)); g.fillRoundedRectangle(box.translated(0.f, 1.5f), 3.f * s);
  g.setGradientFill(ColourGradient(Colour(0xff2c2c2e), 0.f, box.getY(), Colour(0xff0c0c0d), 0.f, box.getBottom(), false));
  g.fillRoundedRectangle(box, 3.f * s);
  t.drawWear(g, box, (juce::uint32)word.hashCode() ^ 0x5a5au, Colour(0xff55534e));
  const auto w = box.reduced(7.f * s, 6.f * s);
  g.setColour(Colours::black); g.fillRoundedRectangle(w.expanded(1.2f * s), 2.5f * s);
  juce::Graphics::ScopedSaveState ss(g);
  g.reduceClipRegion(w.getSmallestIntegerContainer());
  // the cream face, lit by a warm bulb from below
  g.setColour(Colour(0xffeed8a8)); g.fillRect(w);
  const float lamp = juce::jlimit(0.25f, 1.f, t.glow);
  g.setGradientFill(ColourGradient(Colour(0xffffa640).withAlpha(0.55f * lamp), w.getCentreX(), w.getBottom() + 4.f * s, Colour(0xffffa640).withAlpha(0.f),
                                   w.getCentreX() + w.getWidth() * 0.75f, w.getBottom() + 4.f * s, true));
  g.fillRect(w);
  g.setGradientFill(ColourGradient(Colours::black.withAlpha(0.f), w.getCentreX(), w.getCentreY() + w.getHeight() * 0.3f, Colours::black.withAlpha(0.3f), w.getX(), w.getY(), true));
  g.fillRect(w);
  const Point<float> pv(w.getCentreX(), w.getBottom() + 14.f * s);
  const float Rs = w.getHeight() * 1.18f;
  auto ang = [](float p) { return juce::degreesToRadians(-44.f + 88.f * p); };
  auto pOfDb = [](float db) { return std::pow(10.f, db / 20.f) / 1.41254f; };  // the VU law, as on the dial meter
  const Colour ink(0xff1e1a14), red(0xffc8281e);
  Path arc; arc.addCentredArc(pv.x, pv.y, Rs - 6.f * s, Rs - 6.f * s, 0.f, ang(0.f), ang(pOfDb(0.f)), true);
  g.setColour(ink); g.strokePath(arc, PathStrokeType(0.7f * s));
  Path band; band.addCentredArc(pv.x, pv.y, Rs - 5.2f * s, Rs - 5.2f * s, 0.f, ang(pOfDb(0.f)), ang(1.f), true);
  g.setColour(red); g.strokePath(band, PathStrokeType(2.4f * s));
  const float dbs[] = {-20.f, -10.f, -7.f, -5.f, -3.f, -2.f, -1.f, 0.f, 1.f, 2.f, 3.f};
  const auto font = juce::Font(juce::FontOptions("Georgia", 7.f * s, juce::Font::plain));
  g.setFont(font);
  float lastEdge = -1e9f;
  for (float db : dbs) {
    const float a = ang(pOfDb(db));
    g.setColour(db > 0.f ? red : ink);
    g.drawLine(juce::Line<float>(pv.getPointOnCircumference(Rs - 6.f * s, a), pv.getPointOnCircumference(Rs - (db == 0.f ? 0.f : 1.5f) * s, a)), (db == 0.f ? 1.4f : 1.f) * s);
    const juce::String txt(std::abs((int)db));
    const float tw = juce::GlyphArrangement::getStringWidth(font, txt);
    const auto pt = pv.getPointOnCircumference(Rs + 3.5f * s, a);
    if (pt.x - tw / 2.f < lastEdge + 1.5f * s) continue;
    lastEdge = pt.x + tw / 2.f;
    g.drawText(txt, Rectangle<float>(tw + 4.f, 8.f * s).withCentre(pt), juce::Justification::centred, false);
  }
  for (int k = 0; k <= 28; ++k) {  // the % scale's small dots under the arc
    const float p = 0.708f * (float)k / 20.f; if (p > 1.001f) break;
    g.setColour(p > 0.709f ? red : ink);
    g.fillEllipse(Rectangle<float>(1.1f * s, 1.1f * s).withCentre(pv.getPointOnCircumference(Rs - 9.f * s, ang(p))));
  }
  g.setColour(ink);
  g.setFont(juce::Font(juce::FontOptions("Georgia", 10.f * s, juce::Font::bold | juce::Font::italic)));
  g.drawText(word.toUpperCase(), Rectangle<float>(w.getX(), w.getY() + w.getHeight() * 0.5f, w.getWidth(), 11.f * s), juce::Justification::centred, false);
  const float uw = juce::GlyphArrangement::getStringWidth(g.getCurrentFont(), word.toUpperCase());
  g.fillRect(w.getCentreX() - uw * 0.5f, w.getY() + w.getHeight() * 0.5f + 11.f * s, uw, 0.7f * s);  // underlined, like the old makers' marks
  g.setColour(red); g.setFont(juce::Font(juce::FontOptions("Georgia", 9.f * s, juce::Font::bold)));
  g.drawText("VU", Rectangle<float>(w.getRight() - 18.f * s, w.getBottom() - 12.f * s, 16.f * s, 10.f * s), juce::Justification::centred, false);
  // the needle: thin and black, its shadow falling on the lit face
  const float a = ang(juce::jlimit(-0.03f, 1.05f, pOfDb(lv * 23.f - 20.f)));
  const juce::Line<float> nl(pv.getPointOnCircumference(Rs * 0.35f, a), pv.getPointOnCircumference(Rs - 1.f * s, a));
  g.setColour(Colours::black.withAlpha(0.22f)); g.drawLine(nl.getStart().x + 1.5f * s, nl.getStart().y + 2.f * s, nl.getEnd().x + 1.5f * s, nl.getEnd().y + 2.f * s, 0.9f * s);
  g.setColour(Colour(0xff121212)); g.drawLine(nl, 0.8f * s);
  // the glass
  g.setGradientFill(ColourGradient(Colours::white.withAlpha(0.14f), w.getX(), w.getY(), Colours::white.withAlpha(0.f), w.getX() + w.getWidth() * 0.45f, w.getBottom(), false));
  g.fillRect(w);
}

}  // namespace ui

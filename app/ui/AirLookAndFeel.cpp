#include "AirLookAndFeel.h"
#include "Hardware.h"

namespace ui {

AirLookAndFeel::AirLookAndFeel() { refreshColours(); }

void AirLookAndFeel::refreshColours() {
  auto& t = T();
  setColour(juce::ResizableWindow::backgroundColourId, juce::Colours::black);
  setColour(juce::Label::textColourId, Theme::tx());
  setColour(juce::TextButton::textColourOffId, Theme::tx());
  setColour(juce::TextButton::textColourOnId, juce::Colour(0xff2a1800));
  setColour(juce::ToggleButton::textColourId, Theme::tx());
  setColour(juce::ToggleButton::tickColourId, t.am());
  setColour(juce::ComboBox::textColourId, t.am());
  setColour(juce::ComboBox::backgroundColourId, juce::Colour(0xff080808));
  setColour(juce::ComboBox::arrowColourId, t.am());
  setColour(juce::ComboBox::outlineColourId, juce::Colours::black);
  setColour(juce::PopupMenu::backgroundColourId, juce::Colour(0xff121213));
  setColour(juce::PopupMenu::textColourId, Theme::tx());
  setColour(juce::PopupMenu::highlightedBackgroundColourId, t.am());
  setColour(juce::PopupMenu::highlightedTextColourId, juce::Colour(0xff2a1800));
  setColour(juce::TextEditor::backgroundColourId, juce::Colour(0xff080808));
  setColour(juce::TextEditor::textColourId, Theme::tx());
  setColour(juce::TextEditor::highlightColourId, t.am().withAlpha(0.35f));
  setColour(juce::TextEditor::outlineColourId, juce::Colours::black);
  setColour(juce::TextEditor::focusedOutlineColourId, t.amd());
  setColour(juce::CaretComponent::caretColourId, t.am());
  setColour(juce::ScrollBar::thumbColourId, juce::Colour(0xff3a3a3c));
  setColour(juce::Slider::thumbColourId, t.am());
  setColour(juce::Slider::trackColourId, t.am());
  setColour(juce::Slider::backgroundColourId, juce::Colour(0xff050505));
  setColour(juce::AlertWindow::backgroundColourId, juce::Colour(0xff161617));
  setColour(juce::AlertWindow::textColourId, Theme::tx());
  setColour(juce::AlertWindow::outlineColourId, juce::Colours::black);
  setColour(juce::ListBox::backgroundColourId, juce::Colour(0xff0b0b0c));
  setColour(juce::ListBox::textColourId, Theme::tx());
  setColour(juce::DirectoryContentsDisplayComponent::highlightColourId, t.am().withAlpha(0.4f));
  setColour(juce::TooltipWindow::backgroundColourId, juce::Colour(0xff161617));
  setColour(juce::TooltipWindow::textColourId, Theme::tx());
  setColour(juce::GroupComponent::outlineColourId, juce::Colour(0xff2a2a2c));
  setColour(juce::GroupComponent::textColourId, Theme::cream());
}

// Colours of a lit button by kind (top, bottom, text). Amber-family ones follow the accent. (Classic look.)
static void litColours(const juce::String& kind, juce::Colour& top, juce::Colour& bot, juce::Colour& txt, juce::Colour& glow) {
  auto& t = T();
  if (kind == "m") { top = t.c(0xffffd27a); bot = t.c(0xffe0a02a); txt = juce::Colour(0xff2a1800); glow = t.am(); }
  else if (kind == "s") { top = juce::Colour(0xff9fd6ff); bot = juce::Colour(0xff3b8fd6); txt = juce::Colour(0xff00182c); glow = juce::Colour(0xff4aa3ff); }
  else if (kind == "r") { top = juce::Colour(0xffff6b6f); bot = juce::Colour(0xffc22b30); txt = juce::Colours::white; glow = juce::Colour(0xffe5484d); }
  else if (kind == "t") { top = juce::Colour(0xffd9c8ff); bot = juce::Colour(0xff8b6fd6); txt = juce::Colour(0xff120a2a); glow = juce::Colour(0xffb38cff); }
  else { top = t.c(0xffffc46b); bot = t.c(0xffd98e24); txt = juce::Colour(0xff2a1800); glow = t.am(); }
}

static bool classicLook() { return T().buttons == "classic"; }

// Console look: the cap colour of a button. `coloured` false = a neutral cap (grey, the accent when lit).
static juce::Colour capColour(const juce::Button& b, bool& coloured) {
  auto& t = T();
  const auto& pr = b.getProperties();
  coloured = true;
  if (pr.contains("cap")) { const juce::int64 v = pr["cap"]; return v == 0 ? t.am() : juce::Colour((juce::uint32)v); }
  const auto kind = pr["kind"].toString();
  if (kind == "m") return t.c(0xffffc04a);
  if (kind == "s") return juce::Colour(0xff4aa3ff);
  if (kind == "r") return juce::Colour(0xffe5484d);
  if (kind == "t") return juce::Colour(0xffb38cff);
  if (kind == "mon") return juce::Colour(0xff5cc977);
  coloured = false;
  return t.c(0xffffbe55);
}
static bool consoleLit(const juce::Button& b, bool down) {  // deck menu keys light while held, like real console keys
  return b.getToggleState() || (down && b.getProperties()["kind"].toString() == "key");
}
static juce::Colour consoleFace(const juce::Button& b, bool down) {
  bool coloured; const auto cap = capColour(b, coloured);
  if (consoleLit(b, down)) return cap;
  return coloured ? cap.withMultipliedBrightness(0.42f).withMultipliedSaturation(0.85f) : juce::Colour(0xff47474c);
}

// Hardware look: a key's cap (tinted plastic for the strip keys, else cream), its rocker, its movement and lamp.
static bool hwLook() { return T().hwKeys(); }
static juce::Colour hwCap(const juce::Button& b, bool& neutral) {
  const auto& pr = b.getProperties();
  neutral = false;
  if (pr.contains("cap")) { const juce::int64 v = pr["cap"]; if (v != 0) return juce::Colour((juce::uint32)v); }
  const auto kind = pr["kind"].toString();
  if (T().gsKeys()) {  // the junk drawer's lit rockers: red, orange, green, yellow
    if (kind == "m" || kind == "t") return juce::Colour(kind == "m" ? 0xffe8892a : 0xffd9b632);
    if (kind == "s" || kind == "mon") return juce::Colour(0xff2fa065);
    if (kind == "r") return juce::Colour(0xffd8302a);
  }
  if (kind == "m") return juce::Colour(0xffe39a2e);
  if (kind == "s") return juce::Colour(0xff2f7fc6);
  if (kind == "r") return juce::Colour(0xffd0262c);
  if (kind == "t") return juce::Colour(0xff8f74d2);
  if (kind == "mon") return juce::Colour(0xff3fae62);
  neutral = true;
  return juce::Colour(0xffffc970);
}
static bool hwRocker(const juce::Button& b) { return (bool)b.getProperties()["sw"]; }
static juce::Rectangle<float> hwRockerRect(const juce::Button& b) {
  const auto r = b.getLocalBounds().toFloat().reduced(0.5f);
  return r.withSizeKeepingCentre(juce::jmin(r.getWidth(), r.getHeight() * 0.78f), r.getHeight());
}
static float hwPress(juce::Button& b, bool down) {  // latched keys sit a little lower than free ones
  return anim(b, 0, down ? 1.f : b.getToggleState() ? 0.6f : 0.f, down ? 22.f : 60.f);
}
static float hwTilt(juce::Button& b) { return anim(b, 0, b.getToggleState() ? 1.f : 0.f, 55.f); }
static float hwLampOf(juce::Button& b, bool lit) { return anim(b, 1, lit ? 1.f : 0.f, lit ? 45.f : 190.f); }  // a bulb: quick on, slow off

bool AirLookAndFeel::isSwitch(const juce::Button& b) { return T().buttons == "toggle" && (bool)b.getProperties()["sw"]; }

// A toggle's printed label strip, taken off the top of `r` (the switch goes below it).
static juce::Rectangle<float> switchLabel(juce::Rectangle<float>& r) { return r.removeFromTop(juce::jmax(9.f, r.getHeight() * 0.3f)); }

juce::Rectangle<float> AirLookAndFeel::legendArea(juce::Button& b, bool down) {
  auto r = b.getLocalBounds().toFloat();
  const auto kind = b.getProperties()["kind"].toString();
  if (isSwitch(b)) return switchLabel(r);
  if (kind == "flat" || kind == "lcd") return r.reduced(4.f, 1.f);
  if (hwLook()) {
    if (hwRocker(b)) {
      if (T().hwDark()) return Theme::batLegend(b.getLocalBounds().toFloat());
      const auto f = Theme::rockerFace(hwRockerRect(b));
      return f.withTop(Theme::rockerSplit(f, hwTilt(b))).reduced(0.5f, 1.f);
    }
    return Theme::hwKeyFace(r.reduced(0.5f), hwPress(b, down));
  }
  if (classicLook()) {
    r = r.reduced(4.f, 1.f);
    if (kind == "key") { r = r.withTrimmedBottom(4.f); if (down || b.getToggleState()) r = r.translated(0.f, 3.f); }
    else if (down) r = r.translated(0.f, 1.f);
    return r;
  }
  r = r.reduced(0.5f);
  const float inset = juce::jlimit(1.5f, 3.f, r.getHeight() * 0.1f);
  auto c = r.reduced(inset);
  return (down || b.getToggleState()) ? c.withTrimmedTop(1.f) : c.withTrimmedBottom(1.5f);
}

juce::Colour AirLookAndFeel::legendColour(juce::Button& b, bool down) {
  const auto kind = b.getProperties()["kind"].toString();
  juce::Colour col;
  if (kind == "flat") col = Theme::dim();
  else if (isSwitch(b)) {
    bool coloured; const auto cap = capColour(b, coloured);
    col = b.getToggleState() ? cap.interpolatedWith(juce::Colours::white, 0.35f) : Theme::dim();
  } else if (hwLook()) {
    bool neutral; const auto cap = hwCap(b, neutral);
    if (hwRocker(b)) col = T().gsKeys() ? juce::Colour(0xfff3ede0) : T().hwDark() ? juce::Colour(0xffd9d3c3) : juce::Colour(0xff2a2419);  // printed white / on the panel / ink on cream
    else if (neutral && T().hwDark()) col = juce::Colour(0xffe0dacb).interpolatedWith(T().am().brighter(0.35f), hwLampOf(b, consoleLit(b, down)));  // lit legend
    else if (neutral) col = juce::Colour(0xff2a2419);
    else {
      const float lamp = hwLampOf(b, consoleLit(b, down));
      col = juce::Colour(0xfff1ebdd).interpolatedWith(cap.brighter(0.25f).getPerceivedBrightness() > 0.62f ? juce::Colour(0xff1a1206) : juce::Colours::white, lamp);
    }
  } else if (classicLook()) {
    col = b.findColour(juce::TextButton::textColourOffId);
    if (b.getToggleState() || (down && kind == "key")) { juce::Colour a, c, txt, gl; litColours(kind, a, c, txt, gl); col = txt; }
  } else if (consoleLit(b, down)) {
    col = consoleFace(b, down).getPerceivedBrightness() > 0.55f ? juce::Colour(0xff1a1206) : juce::Colours::white;
  } else {
    bool coloured; const auto cap = capColour(b, coloured);
    col = coloured ? cap.interpolatedWith(juce::Colours::white, 0.45f) : b.findColour(juce::TextButton::textColourOffId);
  }
  return b.isEnabled() ? col : col.withMultipliedAlpha(0.7f);
}

void AirLookAndFeel::drawButtonBackground(juce::Graphics& g, juce::Button& b, const juce::Colour&, bool over, bool down) {
  auto r = b.getLocalBounds().toFloat().reduced(0.5f);
  const auto kind = b.getProperties()["kind"].toString();
  const float corner = T().rad(4.f);
  if (kind == "flat") {
    g.setColour(juce::Colour(over ? 0x22ffffff : 0x10ffffff));
    float dash[] = {5.f, 4.f};
    juce::Path p; p.addRoundedRectangle(r, corner);
    juce::PathStrokeType(1.f).createDashedStroke(p, p, dash, 2);
    g.setColour(Theme::dim().withAlpha(over ? 0.9f : 0.5f)); g.fillPath(p);
    return;
  }
  if (kind == "lcd") {  // a small amber readout that opens a menu (rack module presets)
    g.setColour(juce::Colour(0xff100a03)); g.fillRoundedRectangle(r, 3.f);
    g.setColour(juce::Colours::black.withAlpha(0.8f)); g.drawHorizontalLine((int)r.getY() + 1, r.getX() + 2, r.getRight() - 2);
    g.setColour(over ? T().amd() : juce::Colours::black); g.drawRoundedRectangle(r, 3.f, 1.f);
    return;
  }
  if (hwLook()) {  // keys travel when pressed, rockers tip over, lamps warm up and fade
    bool neutral; const auto cap = hwCap(b, neutral);
    if (hwRocker(b)) {
      if (T().gsKeys()) T().drawLitRocker(g, hwRockerRect(b), hwTilt(b), neutral ? T().am() : cap, hwLampOf(b, b.getToggleState()), over && b.isEnabled(), wearSeed(b));
      else if (T().hwDark()) T().drawBatToggle(g, b.getLocalBounds().toFloat(), hwTilt(b), neutral ? T().am() : cap, hwLampOf(b, b.getToggleState()), over && b.isEnabled(), wearSeed(b));
      else T().drawRocker(g, hwRockerRect(b), hwTilt(b), neutral ? T().am() : cap, hwLampOf(b, b.getToggleState()), over && b.isEnabled(), wearSeed(b));
      return;
    }
    T().drawHwKey(g, r, cap, neutral, hwLampOf(b, consoleLit(b, down)), hwPress(b, down), over, b.isEnabled(), wearSeed(b));
    return;
  }
  if (isSwitch(b)) {  // bat-handle toggle under a small printed label
    bool coloured; const auto cap = capColour(b, coloured);
    auto sw = b.getLocalBounds().toFloat();
    switchLabel(sw);  // (removed from the top; the legend goes there)
    T().drawToggleSwitch(g, sw.reduced(1.f, 0.f), b.getToggleState(), cap, over && b.isEnabled());
    return;
  }
  if (!classicLook()) {  // console: coloured cap in a bezel
    T().drawConsoleButton(g, r, consoleFace(b, down), consoleLit(b, down), down || b.getToggleState(), over, b.isEnabled());
    return;
  }
  if (kind == "key") {  // deck menu keys: the transport keys' look at button size (classic)
    const bool on = b.getToggleState() || down, pressed = on;  // lit while on, and while held down
    auto k = r.withTrimmedBottom(4.f);
    const float kc = T().rad(4.f);
    if (!pressed) { g.setColour(juce::Colours::black.withAlpha(0.5f)); g.fillRoundedRectangle(k.translated(0, 3), kc);
                    g.setColour(juce::Colours::black.withAlpha(0.35f)); g.fillRoundedRectangle(k.translated(0, 1.5f), kc); }
    else k = k.translated(0, 3);
    auto& t = T();
    if (on) {
      juce::ColourGradient cg(t.c(0xffffe3a3), 0, k.getY(), t.c(0xffe3952a), 0, k.getBottom(), false); cg.addColour(0.45, t.c(0xffffbe55));
      g.setGradientFill(cg);
    } else {
      const bool hot = over && b.isEnabled();
      juce::ColourGradient cg(juce::Colour(hot ? 0xff66666c : 0xff5c5c62), 0, k.getY(), juce::Colour(0xff252528), 0, k.getBottom(), false);
      cg.addColour(0.14, juce::Colour(hot ? 0xff4a4a50 : 0xff404045)); cg.addColour(0.58, juce::Colour(0xff303034));
      g.setGradientFill(cg);
    }
    g.fillRoundedRectangle(k, kc);
    g.setColour(juce::Colour(on ? 0x1f000000 : 0x2a000000));
    {  // fine grooves across the cap, kept inside its corners
      juce::Graphics::ScopedSaveState ss(g);
      juce::Path kp; kp.addRoundedRectangle(k.reduced(1.f), juce::jmax(0.5f, kc - 1.f)); g.reduceClipRegion(kp);
      for (float y = k.getY() + 3.f; y < k.getBottom(); y += 4.f) g.fillRect(k.getX() + 1.f, y, k.getWidth() - 2.f, 1.f);
    }
    T().drawTopRim(g, k, kc, juce::Colour(on ? 0xccffffff : 0x6effffff));
    g.setColour(juce::Colours::black.withAlpha(0.6f)); g.drawRoundedRectangle(k.reduced(0.5f), juce::jmax(0.5f, kc - 0.5f), 1.f);
    return;
  }
  if (down) r = r.translated(0.f, 1.f);
  const bool on = b.getToggleState();
  if (on) {
    juce::Colour top, bot, txt, glow; litColours(kind, top, bot, txt, glow);
    g.setGradientFill(juce::ColourGradient(top, r.getX(), r.getY(), bot, r.getX(), r.getBottom(), false));
    g.fillRoundedRectangle(r, corner);
    T().drawTopRim(g, r, corner, juce::Colour(0x66ffffff));
  } else {
    g.setColour(juce::Colour(0x55000000)); g.fillRoundedRectangle(r.translated(0.f, 1.5f), corner);  // drop shadow
    const bool en = b.isEnabled();
    g.setGradientFill(juce::ColourGradient(juce::Colour(over && en ? 0xff47474b : 0xff3c3c3f), r.getX(), r.getY(),
                                           juce::Colour(over && en ? 0xff2d2d30 : 0xff262628), r.getX(), r.getBottom(), false));
    g.fillRoundedRectangle(r, corner);
    T().drawTopRim(g, r, corner, juce::Colour(0x1effffff));
  }
  g.setColour(juce::Colours::black.withAlpha(0.6f)); g.drawRoundedRectangle(r.reduced(0.5f), juce::jmax(0.5f, corner - 0.5f), 1.f);
}

juce::Font AirLookAndFeel::getTextButtonFont(juce::TextButton& b, int) {
  const float h = (float)b.getProperties().getWithDefault("fontH", 12.0);
  return Theme::spaced(Theme::uiFont(h), b.getProperties()["noUpper"] ? 0.f : 0.06f);
}

void AirLookAndFeel::drawButtonText(juce::Graphics& g, juce::TextButton& b, bool, bool down) {
  auto font = getTextButtonFont(b, b.getHeight());
  auto text = b.getButtonText();
  if (!b.getProperties()["noUpper"]) text = text.toUpperCase();
  if (b.getProperties()["kind"].toString() == "lcd") {
    auto r = b.getLocalBounds().reduced(4, 1);
    g.setFont(Theme::monoFont((float)b.getProperties().getWithDefault("fontH", 11.0), false));
    auto arrow = r.removeFromRight(10);
    T().drawGlowText(g, text, r.toFloat().withTrimmedLeft(3.f), juce::Justification::centredLeft, T().am(), 0.5f);
    g.setColour(T().amd()); g.setFont(Theme::uiFont(10.f));
    g.drawText(juce::String(juce::CharPointer_UTF8("\xe2\x96\xbe")), arrow, juce::Justification::centred);
    return;
  }
  auto r = legendArea(b, down);
  if (isSwitch(b)) font = Theme::spaced(Theme::uiFont(juce::jmin(10.f, r.getHeight()), true), 0.06f);
  if (hwLook() && hwRocker(b) && T().hwDark()) {  // printed beside the toggle: small, bold, never squeezed into "..."
    g.setFont(Theme::uiFont(juce::jmin(10.f, r.getWidth() * 1.15f), true));
    g.setColour(legendColour(b, down));
    g.drawText(text, r.expanded(3.f, 0.f), juce::Justification::centred, false);
    return;
  }
  g.setFont(font);
  g.setColour(legendColour(b, down));
  g.drawFittedText(text, r.toNearestInt().reduced(classicLook() || isSwitch(b) ? 0 : 2, 0), juce::Justification::centred, 3, 0.7f);
}

void AirLookAndFeel::drawToggleButton(juce::Graphics& g, juce::ToggleButton& b, bool over, bool) {
  auto r = b.getLocalBounds().toFloat();
  if (hwLook()) {  // a small rocker with its lamp
    const bool on = b.getToggleState();
    const float pos = anim(b, 0, on ? 1.f : 0.f, 55.f), lit = anim(b, 1, on ? 1.f : 0.f, on ? 45.f : 190.f);
    if (T().hwDark()) T().drawBatToggle(g, r.removeFromLeft(r.getHeight() * 0.95f), pos, T().am(), lit, over, wearSeed(b));
    else T().drawRocker(g, r.removeFromLeft(r.getHeight() * 0.72f).reduced(1.f, 0.f), pos, T().am(), lit, over, wearSeed(b));
    g.setColour(Theme::tx()); g.setFont(Theme::uiFont(13.f));
    g.drawText(b.getButtonText(), r.withTrimmedLeft(5.f), juce::Justification::centredLeft, true);
    return;
  }
  if (T().buttons == "toggle") {  // a small bat-handle switch in place of the tick box
    T().drawToggleSwitch(g, r.removeFromLeft(r.getHeight() * 0.9f).reduced(1.f), b.getToggleState(), T().am(), over);
    g.setColour(Theme::tx()); g.setFont(Theme::uiFont(13.f));
    g.drawText(b.getButtonText(), r.withTrimmedLeft(4.f), juce::Justification::centredLeft, true);
    return;
  }
  auto box = r.removeFromLeft(r.getHeight()).reduced(r.getHeight() * 0.22f);
  g.setColour(juce::Colour(0xff080808)); g.fillRoundedRectangle(box, 3.f);
  g.setColour(over ? T().amd() : juce::Colour(0xff3a3a3c)); g.drawRoundedRectangle(box, 3.f, 1.f);
  if (b.getToggleState()) {
    T().drawGlow(g, box.reduced(3.f), T().am(), 8.f, 0.4f);
    g.setColour(T().am()); g.fillRoundedRectangle(box.reduced(3.5f), 2.f);
  }
  g.setColour(Theme::tx()); g.setFont(Theme::uiFont(13.f));
  g.drawText(b.getButtonText(), r.withTrimmedLeft(4.f), juce::Justification::centredLeft, true);
}

void AirLookAndFeel::drawComboBox(juce::Graphics& g, int w, int h, bool, int, int, int, int, juce::ComboBox& box) {
  juce::Rectangle<float> r(0.f, 0.f, (float)w, (float)h);
  g.setColour(box.findColour(juce::ComboBox::backgroundColourId)); g.fillRoundedRectangle(r.reduced(0.5f), T().rad(4.f));
  g.setColour(juce::Colours::black); g.drawRoundedRectangle(r.reduced(0.5f), T().rad(4.f), 1.f);
  juce::Path arrow; const float ax = (float)w - 14.f, ay = (float)h * 0.5f;
  arrow.addTriangle(ax - 4.f, ay - 2.f, ax + 4.f, ay - 2.f, ax, ay + 3.f);
  g.setColour(box.findColour(juce::ComboBox::arrowColourId).withAlpha(box.isEnabled() ? 1.f : 0.4f)); g.fillPath(arrow);
}
juce::Font AirLookAndFeel::getComboBoxFont(juce::ComboBox&) { return Theme::uiFont(13.f); }
void AirLookAndFeel::positionComboBoxText(juce::ComboBox& box, juce::Label& l) {
  l.setBounds(6, 1, box.getWidth() - 26, box.getHeight() - 2);
  l.setFont(getComboBoxFont(box));
}

void AirLookAndFeel::drawPopupMenuBackground(juce::Graphics& g, int w, int h) {
  g.fillAll(juce::Colour(0xff121213));
  g.setColour(juce::Colours::black); g.drawRect(0, 0, w, h);
}
void AirLookAndFeel::drawPopupMenuItem(juce::Graphics& g, const juce::Rectangle<int>& area, bool sep, bool active, bool hi,
                                       bool ticked, bool hasSub, const juce::String& text, const juce::String& shortcut,
                                       const juce::Drawable* icon, const juce::Colour* tc) {
  if (sep) { g.setColour(juce::Colour(0x22ffffff)); g.fillRect(area.reduced(8, 0).withHeight(1).withY(area.getCentreY())); return; }
  auto r = area.reduced(1);
  if (hi && active) { g.setColour(T().am()); g.fillRect(r); }
  g.setColour(hi && active ? juce::Colour(0xff2a1800) : tc ? *tc : Theme::tx().withAlpha(active ? 1.f : 0.4f));
  g.setFont(getPopupMenuFont());
  auto tr = r.reduced(10, 0);
  if (ticked) { g.drawText(juce::CharPointer_UTF8("\xe2\x97\x8f"), tr.removeFromLeft(14), juce::Justification::centredLeft); }
  else tr.removeFromLeft(14);
  g.drawFittedText(text, tr, juce::Justification::centredLeft, 1);
  if (shortcut.isNotEmpty()) { g.setColour(Theme::dim()); g.drawText(shortcut, tr, juce::Justification::centredRight); }
  if (hasSub) g.drawText(">", tr, juce::Justification::centredRight);
  juce::ignoreUnused(icon);
}
void AirLookAndFeel::drawPopupMenuSectionHeader(juce::Graphics& g, const juce::Rectangle<int>& area, const juce::String& name) {
  g.setColour(T().amd()); g.setFont(Theme::spaced(Theme::uiFont(11.f, true), 0.15f));
  g.drawText(name.toUpperCase(), area.reduced(12, 0), juce::Justification::bottomLeft);
}

void AirLookAndFeel::drawScrollbar(juce::Graphics& g, juce::ScrollBar&, int x, int y, int w, int h, bool vertical,
                                   int ts, int tsz, bool over, bool down) {
  g.setColour(juce::Colour(0xff050505)); g.fillRect(x, y, w, h);
  juce::Rectangle<float> th = vertical ? juce::Rectangle<float>((float)x + 2, (float)ts, (float)w - 4, (float)tsz)
                                       : juce::Rectangle<float>((float)ts, (float)y + 2, (float)tsz, (float)h - 4);
  g.setColour(over || down ? T().amd() : juce::Colour(0xff3a3a3c)); g.fillRoundedRectangle(th, 3.f);
}

void AirLookAndFeel::fillTextEditorBackground(juce::Graphics& g, int w, int h, juce::TextEditor&) {
  g.setColour(juce::Colour(0xff080808)); g.fillRoundedRectangle(0.f, 0.f, (float)w, (float)h, 3.f);
}
void AirLookAndFeel::drawTextEditorOutline(juce::Graphics& g, int w, int h, juce::TextEditor& e) {
  g.setColour(e.hasKeyboardFocus(true) ? T().amd() : juce::Colours::black);
  g.drawRoundedRectangle(0.5f, 0.5f, (float)w - 1.f, (float)h - 1.f, 3.f, 1.f);
}

// Horizontal sliders (Display panel scale, click level): thin dark track, amber fill, glowing round thumb.
void AirLookAndFeel::drawLinearSlider(juce::Graphics& g, int x, int y, int w, int h, float pos, float, float,
                                      juce::Slider::SliderStyle style, juce::Slider& s) {
  if (style != juce::Slider::LinearHorizontal) { LookAndFeel_V4::drawLinearSlider(g, x, y, w, h, pos, 0, 0, style, s); return; }
  const float cy = (float)y + h * 0.5f;
  juce::Rectangle<float> track((float)x, cy - 2.f, (float)w, 4.f);
  g.setColour(juce::Colour(0xff050505)); g.fillRoundedRectangle(track, 2.f);
  g.setColour(juce::Colour(0x12ffffff)); g.drawRoundedRectangle(track, 2.f, 1.f);
  g.setColour(T().am().withAlpha(0.8f)); g.fillRoundedRectangle(track.withRight(pos), 2.f);
  juce::Rectangle<float> th(pos - 7.5f, cy - 7.5f, 15.f, 15.f);
  T().drawGlow(g, th.reduced(2.f), T().am(), 9.f, 0.6f);
  g.setGradientFill(juce::ColourGradient(juce::Colour(0xffffe9bd), th.getX() + 4.f, th.getY() + 4.f, T().am(), th.getCentreX(),
                                         th.getBottom(), true));
  g.fillEllipse(th);
}

void AirLookAndFeel::drawTooltip(juce::Graphics& g, const juce::String& text, int w, int h) {
  g.fillAll(juce::Colour(0xff161617)); g.setColour(juce::Colours::black); g.drawRect(0, 0, w, h);
  g.setColour(Theme::tx()); g.setFont(Theme::uiFont(13.f));
  g.drawFittedText(text, juce::Rectangle<int>(w, h).reduced(6, 3), juce::Justification::centredLeft, 4);
}

void AirLookAndFeel::drawCallOutBoxBackground(juce::CallOutBox&, juce::Graphics& g, const juce::Path& path, juce::Image&) {
  g.setColour(juce::Colour(0xff161617)); g.fillPath(path);
  g.setColour(juce::Colours::black); g.strokePath(path, juce::PathStrokeType(1.f));
}

}  // namespace ui

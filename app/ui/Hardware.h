// The Hardware look (Display > Look > Classics > Hardware): worn painted steel, Pultec-style fluted bakelite knobs,
// zinc / brass / rusted screws, cream keys in black bezels, cream rocker switches with jewel lamps and a dial VU meter.
// Its keys and switches move: they travel down when pressed, rockers tip over, lamps warm up and fade like bulbs.
// Anim runs those movements: a control asks for the animated value of one of its parts while it paints; the first
// time it gets the target at once (so nothing animates on load), after that the value glides to each new target and
// Anim repaints the control until it has settled.
#pragma once
#include <map>
#include "Theme.h"

namespace ui {

class Anim : private juce::Timer {
 public:
  static Anim& get();
  // `ms`: the time constant (about two thirds of the way there after `ms`).
  float follow(juce::Component& c, int part, float target, float ms);

 private:
  struct E { juce::Component::SafePointer<juce::Component> c; float v = 0.f, target = 0.f, ms = 60.f; };
  std::map<std::pair<juce::Component*, int>, E> map_;
  double last_ = 0.0;
  void timerCallback() override;
};
inline float anim(juce::Component& c, int part, float target, float ms) { return Anim::get().follow(c, part, target, ms); }

// A seed that stays the same for a component between runs (its text and place), so each part wears in its own way.
juce::uint32 wearSeed(const juce::Component& c, const juce::String& extra = {});

// The worn-paint texture tile (speckle, pits, fine scratches, grime).
juce::Image makeWornTile();

// Fluted black bakelite knob (Pultec style) turned to `angle` (radians, 0 = pointing up): its lobes turn with it while
// the reflections of the lamp stay put.
void drawFlutedKnob(juce::Graphics&, juce::Rectangle<float> k, float angle);
// A screw in worn hardware: mostly zinc Phillips, some brass slotted, the odd rusted one; each turned its own way.
void drawWornScrew(juce::Graphics&, juce::Point<float> c, float radius = 5.5f);
// Dial VU meter: black face, white scale on the true VU law (needle travel follows the voltage, 0 VU at 71 %), red
// above 0, a white spade needle on a painted bezel with chipped paint. `lv`: the level as the meters send it,
// (VU + 20) / 23 (0 = -20 VU, 1 = +3 VU; below 0 the needle drops to its rest).
void paintDialVu(juce::Graphics&, juce::Rectangle<float> bounds, const juce::String& word, float lv);
// Hardware II: a black knob with an oxblood fin pointer (its slopes lit by the fixed lamp as it turns), and a lamp-lit
// cream VU (same VU law) in a black bezel.
void drawFinKnob(juce::Graphics&, juce::Rectangle<float> k, float angle);
void paintLampVu(juce::Graphics&, juce::Rectangle<float> bounds, const juce::String& word, float lv);

// --- Garage Sale Find
float hash01(juce::uint32 seed);  // 0..1, well mixed
void drawGarageScrew(juce::Graphics&, juce::Point<float> c);  // some missing (a rusty hole), some green with verdigris
// A knob from the junk drawer, picked by `seed`: fluted, fin, chrome-skirted, chicken head, or gone (the bare shaft).
// True when it drew its own pointer (the caller draws none).
bool drawMismatchedKnob(juce::Graphics&, juce::Rectangle<float> k, float angle, juce::uint32 seed);
void paintSalvagedVu(juce::Graphics&, juce::Rectangle<float> bounds, const juce::String& word, float lv);  // mismatched pair, dusty, cracked
void drawTapeLabel(juce::Graphics&, juce::Rectangle<float> r, const juce::String& text, juce::uint32 seed, float leftInset);  // masking tape + marker
void drawDeadAirSticker(juce::Graphics&, juce::Point<float> c, float radius);  // a faded, half-torn tour sticker
void drawPriceSticker(juce::Graphics&, juce::Point<float> c, float radius);    // the garage sale's $5 dot
void drawCobweb(juce::Graphics&, juce::Point<float> corner, float size, bool rightCorner);

}  // namespace ui

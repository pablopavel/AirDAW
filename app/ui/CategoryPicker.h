// A two-pane picker: categories on the left open as soon as the pointer is over them (a popup menu's submenus wait
// and guess where the pointer is heading, which feels sticky); the items of the one under the pointer show on the
// right. Typing searches every item. Used for plugins (insert slots) and drum sounds.
#pragma once
#include <set>
#include "Theme.h"

namespace ui {

struct CategoryGroup { juce::String name; std::vector<std::pair<int, juce::String>> items; };

class PickRows : public juce::Component {
 public:
  static constexpr int kH = 22;
  juce::StringArray rows; juce::StringArray right;  // right: a dim note at the row's right edge (counts, categories)
  int hot = -1, sel = -1;
  std::function<void(int)> onHover, onClick;
  void setRows(juce::StringArray r, juce::StringArray rt, int width) {
    rows = std::move(r); right = std::move(rt); hot = -1;
    setSize(width, juce::jmax(kH, rows.size() * kH)); repaint();
  }
  void paint(juce::Graphics& g) override {
    for (int i = 0; i < rows.size(); ++i) {
      auto r = juce::Rectangle<int>(0, i * kH, getWidth(), kH);
      if (i == sel) { g.setColour(T().am().withAlpha(0.22f)); g.fillRoundedRectangle(r.reduced(2, 1).toFloat(), 3.f); }
      if (i == hot) { g.setColour(juce::Colours::white.withAlpha(0.08f)); g.fillRoundedRectangle(r.reduced(2, 1).toFloat(), 3.f); }
      g.setColour(i == sel ? T().amLight() : Theme::tx()); g.setFont(Theme::uiFont(13.f, i == sel));
      auto t = r.reduced(8, 0);
      if (i < right.size() && right[i].isNotEmpty()) {
        g.setColour(Theme::dim()); g.setFont(Theme::uiFont(11.f));
        g.drawText(right[i], t, juce::Justification::centredRight);
        t.removeFromRight(juce::GlyphArrangement::getStringWidthInt(Theme::uiFont(11.f), right[i]) + 6);
        g.setColour(i == sel ? T().amLight() : Theme::tx()); g.setFont(Theme::uiFont(13.f, i == sel));
      }
      g.drawText(rows[i], t, juce::Justification::centredLeft, true);
    }
  }
  int rowAt(int y) const { const int i = y / kH; return y >= 0 && i < rows.size() ? i : -1; }
  void mouseMove(const juce::MouseEvent& e) override {
    const int i = rowAt(e.y);
    if (i != hot) { hot = i; repaint(); if (i >= 0 && onHover) onHover(i); }
  }
  void mouseExit(const juce::MouseEvent&) override { hot = -1; repaint(); }
  void mouseUp(const juce::MouseEvent& e) override {
    const int i = rowAt(e.y);
    if (i >= 0 && e.mouseWasClicked() && onClick) onClick(i);
  }
};

class CategoryBrowser : public juce::Component {
 public:
  CategoryBrowser(std::vector<CategoryGroup> groups, int startGroup, std::function<void(int)> pick, std::function<void()> closed,
                  const juce::String& hint = "Search plugins")
      : groups_(std::move(groups)), pick_(std::move(pick)), closed_(std::move(closed)) {
    search_.setTextToShowWhenEmpty(hint, Theme::dim());
    search_.setFont(Theme::uiFont(13.f));
    search_.onTextChange = [this] { show(); };
    search_.onReturnKey = [this] { if (!shown_.empty()) choose(shown_.front()); };
    search_.onEscapeKey = [this] { dismiss(); };
    addAndMakeVisible(search_);
    for (auto* v : {&leftV_, &rightV_}) { v->setScrollBarsShown(true, false); v->setScrollBarThickness(6); addAndMakeVisible(*v); }
    leftV_.setViewedComponent(&left_, false); rightV_.setViewedComponent(&right_, false);
    left_.onHover = [this](int i) { if (search_.isEmpty() && i != group_) { group_ = i; show(); } };
    left_.onClick = left_.onHover;
    right_.onClick = [this](int i) { if (i < (int)shown_.size()) choose(shown_[(size_t)i]); };
    group_ = juce::jlimit(0, juce::jmax(0, (int)groups_.size() - 1), startGroup);
    setSize(560, 440);
  }
  ~CategoryBrowser() override { if (closed_) closed_(); }
  void visibilityChanged() override { if (isShowing()) search_.grabKeyboardFocus(); }
  void resized() override {
    auto r = getLocalBounds().reduced(6);
    search_.setBounds(r.removeFromTop(28)); r.removeFromTop(6);
    leftV_.setBounds(r.removeFromLeft(230)); r.removeFromLeft(6);
    rightV_.setBounds(r);
    show();
    if ((group_ + 1) * PickRows::kH > leftV_.getHeight())  // the first category shown is further down: scroll to it
      leftV_.setViewPosition(0, (group_ + 1) * PickRows::kH - leftV_.getHeight());
  }
  void paint(juce::Graphics& g) override {
    if (!findParentComponentOfClass<juce::CallOutBox>()) g.fillAll(juce::Colour(0xff141311));  // shown inline (snapshots)
    g.setColour(juce::Colours::white.withAlpha(0.06f));
    g.fillRect(rightV_.getX() - 4, rightV_.getY(), 1, rightV_.getHeight());
  }

 private:
  void show() {
    juce::StringArray l, lr;
    for (auto& gp : groups_) { l.add(gp.name); lr.add(juce::String((int)gp.items.size())); }
    const auto q = search_.getText().trim();
    left_.sel = q.isEmpty() ? group_ : -1;
    left_.setRows(l, lr, leftV_.getMaximumVisibleWidth());
    juce::StringArray r, rr; shown_.clear();
    if (q.isEmpty()) {
      if (group_ < (int)groups_.size()) for (auto& it : groups_[(size_t)group_].items) { r.add(it.second); shown_.push_back(it.first); }
    } else {
      std::set<int> seen;  // a favourite is also in its category (same id): list it once
      for (auto& gp : groups_)
        for (auto& it : gp.items)
          if (it.second.containsIgnoreCase(q) && seen.insert(it.first).second) { r.add(it.second); rr.add(gp.name); shown_.push_back(it.first); }
    }
    right_.setRows(r, rr, rightV_.getMaximumVisibleWidth());
    rightV_.setViewPosition(0, 0);
  }
  void choose(int id) { auto p = pick_; dismiss(); if (p) p(id); }
  void dismiss() { if (auto* b = findParentComponentOfClass<juce::CallOutBox>()) b->dismiss(); }
  std::vector<CategoryGroup> groups_;
  std::function<void(int)> pick_; std::function<void()> closed_;
  juce::TextEditor search_;
  juce::Viewport leftV_, rightV_;
  PickRows left_, right_;
  std::vector<int> shown_;
  int group_ = 0;
};

// A ComboBox that opens the CategoryBrowser instead of its popup menu (its items still give the shown text).
class CategoryCombo : public juce::ComboBox {
 public:
  std::vector<CategoryGroup> groups;
  int startGroup = 0;           // the category shown first
  juce::String searchHint = "Search plugins";
  void showPopup() override {
    juce::Component::SafePointer<CategoryCombo> sp(this);
    auto b = std::make_unique<CategoryBrowser>(groups, startGroup,
        [sp](int id) { if (sp) sp->setSelectedId(id); },
        [sp] { if (sp) sp->hidePopup(); }, searchHint);
    if (getProperties()["inline"]) {  // snapshot runs (a background app's call-out closes at once): show it in the window
      auto* top = getTopLevelComponent();
      b->setTopLeftPosition(top->getLocalPoint(this, juce::Point<int>(0, getHeight() + 4)));
      top->addAndMakeVisible(b.release());  // leaked on purpose: the snapshot run quits right after
      return;
    }
    juce::CallOutBox::launchAsynchronously(std::move(b), getScreenBounds(), nullptr);
  }
};

}  // namespace ui

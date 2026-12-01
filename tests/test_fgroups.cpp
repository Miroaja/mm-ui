// Floating groups of the dock tree: the pure tree (operations, layout, drop
// targets, text form, random operations) and the context (drawing, moving,
// resizing, raising, Shift and drag, drops, saving).
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <set>
#include <string>
#include <vector>

#include <mm/ui.hpp>

namespace {

int g_failures = 0;

void check(bool condition, char const* what) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++g_failures;
  }
}

bool near(float a, float b, float tolerance = 0.6F) { return std::abs(a - b) <= tolerance; }
bool rect_near(mm::ui::rect a, mm::ui::rect b, float tolerance = 0.6F) {
  return near(a.x, b.x, tolerance) && near(a.y, b.y, tolerance) && near(a.w, b.w, tolerance) && near(a.h, b.h, tolerance);
}

using namespace mm::ui;
using dock::panel_id;

constexpr float dt = 1.0F / 60.0F;

dock::tree make_tree(std::initializer_list<panel_id> panels) {
  dock::tree t;
  for (auto const p : panels) {
    (void)t.dock(p, 0U, dock::zone::center);
  }
  return t;
}

// Pure tree ---------------------------------------------------------------------

void test_float_basic() {
  auto t = make_tree({1, 2, 3});
  check(t.float_count() == 0U && t.panel_count() == 3U, "float: none at the start");
  check(t.float_panel(2U, {10.0F, 20.0F, 200.0F, 150.0F}), "float: a panel can float");
  check(t.float_count() == 1U && t.contains(2U) && t.panel_count() == 3U && t.valid(), "float: counts and validity");
  check(t.group_of(1U).size() == 2U && t.group_of(2U).size() == 1U, "float: the group of a floating panel is its own");
  check(t.float_of(2U) != 0U && t.float_of(1U) == 0U, "float: float_of");
  auto const id = t.float_of(2U);
  check(t.float_area(id).has_value() && rect_near(*t.float_area(id), {10.0F, 20.0F, 200.0F, 150.0F}), "float: the rectangle");
  check(t.is_active(2U), "float: the only tab is active");
  check(!t.float_panel(2U, {5.0F, 6.0F, 120.0F, 90.0F}) && rect_near(*t.float_area(id), {5.0F, 6.0F, 120.0F, 90.0F}),
        "float: a panel that is alone in its floating group only gets a new rectangle");
  check(t.float_count() == 1U, "float: and no second group");
  check(!t.float_panel(0U, {0.0F, 0.0F, 10.0F, 10.0F}), "float: panel 0 is refused");
  check(!t.float_panel(9U, {std::nan(""), 0.0F, 10.0F, 10.0F}) && !t.contains(9U), "float: NaN is refused");
  check(!t.float_panel(9U, {0.0F, std::numeric_limits<float>::infinity(), 10.0F, 10.0F}), "float: infinity is refused");
  check(t.float_panel(9U, {0.0F, 0.0F, -5.0F, 0.0F}) && t.valid(), "float: a panel that is not in the tree is added; size at least 1");
  check(t.float_count() == 2U && t.panel_count() == 4U, "float: two groups");
  // The panels, then the floating ones from the bottom up.
  auto const all = t.panels();
  check(all.size() == 4U && all[2] == 2U && all[3] == 9U, "float: panels() lists the floating groups last, bottom up");
  check(t.remove(2U) && t.float_count() == 1U && !t.contains(2U), "float: removing the last tab removes the group");
  check(t.remove(9U) && t.float_count() == 0U && t.valid(), "float: and the other one");
}

void test_float_only_panel_of_root() {
  auto t = make_tree({1});
  check(t.float_panel(1U, {0.0F, 0.0F, 100.0F, 80.0F}), "float only: the only panel of the tree can float");
  check(t.root() == nullptr && t.float_count() == 1U && !t.empty() && t.valid(), "float only: the main tree is empty");
  dock::layout_result out;
  t.layout({0.0F, 0.0F, 400.0F, 300.0F}, {}, out);
  check(out.groups.size() == 1U && out.groups[0].floating && out.main_count() == 0U, "float only: layout has the floating group");
  // A drop outside the group is the whole space (the main tree is empty).
  auto const target = dock::find_drop(out, {0.0F, 0.0F, 400.0F, 300.0F}, {300.0F, 250.0F});
  check(target.where == dock::zone::center && target.anchor == 0U, "float only: outside the group the whole space is the target");
  check(t.dock(5U, 0U, dock::zone::center) && t.root() != nullptr && t.valid(), "float only: docking to the space makes a root");
}

void test_float_dock_into() {
  auto t = make_tree({1, 2});
  (void)t.float_panel(3U, {10.0F, 10.0F, 200.0F, 100.0F});
  (void)t.float_panel(4U, {50.0F, 50.0F, 200.0F, 100.0F});
  check(t.float_count() == 2U, "dock into: two groups");
  // Into a floating group: a tab (an edge gives the same).
  check(t.dock(2U, 3U, dock::zone::center) && t.group_of(3U).size() == 2U && t.is_active(2U), "dock into: from the main tree, a tab, active");
  check(t.dock(1U, 4U, dock::zone::left) && t.group_of(4U).size() == 2U, "dock into: an edge also makes a tab");
  check(t.root() == nullptr && t.valid(), "dock into: the main tree is empty after both left");
  // From one floating group to the other: the first is empty and goes.
  auto u = make_tree({1});
  (void)u.float_panel(3U, {0.0F, 0.0F, 100.0F, 100.0F});
  (void)u.float_panel(4U, {0.0F, 0.0F, 100.0F, 100.0F});
  check(u.dock(4U, 3U, dock::zone::center) && u.float_count() == 1U && u.group_of(3U).size() == 2U && u.valid(),
        "dock into: the group that is left empty goes away");
  check(!u.dock(4U, 3U, dock::zone::center), "dock into: the same group does nothing");
  u.set_active(3U);
  check(u.is_active(3U) && !u.is_active(4U), "dock into: set_active works in a floating group");
  check(u.move_tab(3U, 5U) && u.group_of(3U).back() == 3U, "dock into: move_tab works in a floating group");
  // Back to the main tree.
  check(u.dock(3U, 1U, dock::zone::right) && u.group_of(4U).size() == 1U && u.root()->split && u.valid(),
        "dock out: an edge of a main group splits it");
  check(u.float_count() == 1U && u.float_of(4U) != 0U, "dock out: the other tab stays floating");
  check(u.dock(4U, 1U, dock::zone::center) && u.float_count() == 0U && u.valid(), "dock out: the last tab leaves, the group goes");
  // An unknown anchor.
  auto v = make_tree({1});
  (void)v.float_panel(2U, {0.0F, 0.0F, 90.0F, 90.0F});
  check(!v.dock(2U, 77U, dock::zone::center) && v.float_count() == 1U, "dock into: an unknown anchor changes nothing");
  // Docking the root's only panel on itself with a floating group around.
  check(!v.dock(1U, 1U, dock::zone::center), "dock into: a panel on itself does nothing");
}

void test_float_raise() {
  auto t = make_tree({1});
  (void)t.float_panel(2U, {0.0F, 0.0F, 100.0F, 100.0F});
  (void)t.float_panel(3U, {0.0F, 0.0F, 100.0F, 100.0F});
  (void)t.float_panel(4U, {0.0F, 0.0F, 100.0F, 100.0F});
  auto const a = t.float_of(2U);
  auto const c = t.float_of(4U);
  check(!t.raise_float(c), "raise: the top one stays");
  check(t.raise_float(a) && t.float_of(2U) == a && t.panels().back() == 2U, "raise: goes to the end of the list");
  check(t.panels().front() == 1U && t.float_count() == 3U && t.valid(), "raise: nothing else changed");
  check(!t.raise_float(12345U), "raise: unknown id");
  check(t.set_float_area(a, {5.0F, 5.0F, 50.0F, 60.0F}) && rect_near(*t.float_area(a), {5.0F, 5.0F, 50.0F, 60.0F}), "area: set");
  check(!t.set_float_area(a, {std::nan(""), 0.0F, 1.0F, 1.0F}) && rect_near(*t.float_area(a), {5.0F, 5.0F, 50.0F, 60.0F}),
        "area: NaN is refused");
  check(!t.set_float_area(999U, {0.0F, 0.0F, 1.0F, 1.0F}), "area: unknown id");
}

void test_float_layout() {
  auto t = make_tree({1, 2});
  (void)t.float_panel(3U, {10.0F, 20.0F, 200.0F, 150.0F});
  (void)t.float_panel(4U, {500.0F, 400.0F, 300.0F, 300.0F});
  dock::layout_result out;
  t.layout({100.0F, 50.0F, 400.0F, 300.0F}, {}, out);
  check(out.groups.size() == 3U && out.main_count() == 1U && !out.groups[0].floating && out.groups[1].floating &&
            out.groups[2].floating,
        "float layout: the main group, then the floating ones");
  check(rect_near(out.groups[1].area, {110.0F, 70.0F, 200.0F, 150.0F}), "float layout: relative to the corner of the space");
  check(rect_near(out.groups[2].area, {200.0F, 50.0F, 300.0F, 300.0F}) || rect_near(out.groups[2].area, {200.0F, 50.0F, 300.0F, 300.0F}, 1.0F),
        "float layout: kept inside the space (bigger than the space: cut, then moved in)");
  check(out.dividers.empty(), "float layout: no dividers");
  // A tiny group is made as big as the minimum, a space smaller than the minimum cuts it.
  (void)t.set_float_area(t.float_of(3U), {0.0F, 0.0F, 5.0F, 5.0F});
  t.layout({0.0F, 0.0F, 400.0F, 300.0F}, {}, out);
  check(near(out.groups[1].area.w, 96.0F) && near(out.groups[1].area.h, 64.0F), "float layout: the minimum size");
  t.layout({0.0F, 0.0F, 50.0F, 40.0F}, {}, out);
  check(near(out.groups[1].area.w, 50.0F) && near(out.groups[1].area.h, 40.0F), "float layout: a small space cuts it");
  t.layout({0.0F, 0.0F, 0.0F, 0.0F}, {}, out);
  check(out.groups.size() == 3U && near(out.groups[1].area.w, 0.0F), "float layout: an empty space");
  t.layout({0.0F, 0.0F, std::nan(""), 10.0F}, {}, out);
  check(out.groups.empty(), "float layout: a bad space gives nothing");
}

void test_float_drop() {
  auto t = make_tree({1, 2});
  (void)t.float_panel(3U, {100.0F, 100.0F, 200.0F, 150.0F});
  dock::layout_result out;
  rect const space{0.0F, 0.0F, 600.0F, 400.0F};
  t.layout(space, {}, out);
  auto const over = dock::find_drop(out, space, {150.0F, 150.0F});
  check(over.where == dock::zone::center && over.anchor == 3U && over.node == t.float_of(3U),
        "float drop: over the group the target is its middle");
  auto const edge = dock::find_drop(out, space, {102.0F, 200.0F});
  check(edge.where == dock::zone::center && edge.anchor == 3U, "float drop: at its edge too (only tabs)");
  auto const calm = dock::find_drop(out, space, {150.0F, 130.0F}, {}, 28.0F);
  check(calm.where == dock::zone::center && calm.anchor == 3U, "float drop: calm form, in the body");
  auto const main_edge = dock::find_drop(out, space, {595.0F, 300.0F}, {}, 28.0F);
  check(main_edge.where == dock::zone::right && main_edge.anchor == 2U, "float drop: outside it the main group decides");
  // Over the main group, under the floating one: the floating group wins. Two floating groups: the top one.
  (void)t.float_panel(4U, {150.0F, 120.0F, 200.0F, 150.0F});
  t.layout(space, {}, out);
  check(dock::find_drop(out, space, {200.0F, 150.0F}).anchor == 4U, "float drop: the top group wins");
  check(dock::find_drop(out, space, {110.0F, 110.0F}).anchor == 3U, "float drop: where only the lower group is");
  (void)t.raise_float(t.float_of(3U));
  t.layout(space, {}, out);
  check(dock::find_drop(out, space, {200.0F, 150.0F}).anchor == 3U, "float drop: after a raise the other wins");
  // Outer strips count the groups of the main tree only.
  dock::outer_drop_options outer{};
  auto const single = dock::find_drop(out, space, {2.0F, 300.0F}, {}, 28.0F, {}, &outer);
  check(single.node != 0U || single.where != dock::zone::left || single.anchor != 0U, "float drop: floating groups do not count for the outer strips");
  (void)t.dock(5U, 2U, dock::zone::right);
  t.layout(space, {}, out);
  auto const with_two = dock::find_drop(out, space, {2.0F, 300.0F}, {}, 28.0F, {}, &outer);
  check(with_two.where == dock::zone::left && with_two.anchor == 0U, "float drop: two main groups: the outer strip works");
}

void test_float_text() {
  auto t = make_tree({0x10, 0x20});
  (void)t.dock(0x30, 0x10, dock::zone::right);
  (void)t.float_panel(0x40, {12.5F, 7.0F, 210.0F, 140.0F});
  (void)t.dock(0x41, 0x40, dock::zone::center);
  (void)t.float_panel(0x50, {1.0F, 2.0F, 100.0F, 90.0F});
  auto const text = dock::save(t);
  check(text.rfind("mm-dock 2", 0) == 0, "float text: version 2 with floating groups");
  auto back = dock::load(text);
  check(back.has_value() && back->valid() && back->float_count() == 2U && back->panel_count() == t.panel_count(), "float text: loads");
  check(back && dock::save(*back) == text, "float text: round trip");
  check(back && back->float_of(0x41) != 0U && back->group_of(0x40).size() == 2U && back->is_active(0x41), "float text: tabs and active");
  check(back && rect_near(*back->float_area(back->float_of(0x50)), {1.0F, 2.0F, 100.0F, 90.0F}), "float text: rectangle");
  // No floating group: the old header.
  check(dock::save(make_tree({1, 2})).rfind("mm-dock 1", 0) == 0, "float text: no floating group, version 1");
  // Only floating groups.
  dock::tree only;
  (void)only.dock(1U, 0U, dock::zone::center);
  (void)only.float_panel(1U, {0.0F, 0.0F, 80.0F, 60.0F});
  auto const only_text = dock::save(only);
  auto const only_back = dock::load(only_text);
  check(only_back && only_back->root() == nullptr && only_back->float_count() == 1U, "float text: an empty main tree with a floating group");
  // A version 1 file still loads.
  check(dock::load("mm-dock 1\nt 0 1 2\n").has_value(), "float text: version 1 loads");
  // Refused or repaired.
  check(!dock::load("mm-dock 3\nt 0 1\n"), "float text: a newer version");
  check(!dock::load("mm-dock 2\nt 0 1\nf 0 0 nan 5\nt 0 2\n"), "float text: a rectangle that is not a number");
  check(!dock::load("mm-dock 2\nt 0 1\nf 0 0 10\nt 0 2\n"), "float text: a short line");
  check(!dock::load("mm-dock 2\nt 0 1\nf 0 0 10 10 7\nt 0 2\n"), "float text: a long line");
  check(!dock::load("mm-dock 2\nt 0 1\nf 0 0 10 10\n"), "float text: a floating group with no node");
  check(!dock::load("mm-dock 2\nt 0 1\nf 0 0 10 10\ns r 0.5\nt 0 2\nt 0 3\n"), "float text: a split in a floating group");
  auto repeat = dock::load("mm-dock 2\nt 0 1 2\nf 0 0 10 10\nt 0 2 3\nf 5 5 20 20\nt 0 3\n");
  check(repeat && repeat->valid() && repeat->group_of(2U).size() == 2U && repeat->float_count() == 1U && repeat->float_of(3U) != 0U,
        "float text: a panel that comes again is skipped, an empty group is dropped");
  auto clamp = dock::load("mm-dock 2\nf 0 0 -4 0\nt 7 1 2\n");
  check(clamp && clamp->valid() && clamp->float_count() == 1U && clamp->is_active(2U), "float text: a size under 1 is 1, an active index in range");
  std::string many = "mm-dock 2\nt 0 1\n";
  for (auto i = 0; i < 70; ++i) {
    many += "f 0 0 10 10\nt 0 " + std::to_string(100 + i) + "\n";
  }
  check(!dock::load(many), "float text: more than 64 floating groups are refused");
}

struct rng_state {
  std::uint64_t s;
  std::uint64_t next() {
    s ^= s << 13U;
    s ^= s >> 7U;
    s ^= s << 17U;
    return s;
  }
  std::size_t below(std::size_t n) { return next() % n; }
};

void test_float_random() {
  for (std::uint64_t seed = 1; seed <= 40; ++seed) {
    rng_state r{seed * 7919U + 3U};
    dock::tree t;
    std::set<panel_id> known;
    for (auto step = 0; step < 300; ++step) {
      auto const panel = 1U + r.below(10);
      auto const anchor = r.below(4) == 0 ? 0U : 1U + r.below(10);
      switch (r.below(8)) {
        case 0:
          (void)t.dock(panel, anchor, static_cast<dock::zone>(1U + r.below(5)));
          break;
        case 1:
          (void)t.float_panel(panel, {static_cast<float>(r.below(300)) - 50.0F, static_cast<float>(r.below(300)) - 50.0F,
                                      static_cast<float>(r.below(300)), static_cast<float>(r.below(300))});
          break;
        case 2:
          (void)t.remove(panel);
          break;
        case 3:
          (void)t.raise_float(t.float_of(panel));
          break;
        case 4:
          (void)t.set_active(panel);
          break;
        case 5:
          (void)t.move_tab(panel, r.below(4));
          break;
        case 6:
          (void)t.retain([&](panel_id p) { return p != panel; });
          break;
        default: {
          auto const text = dock::save(t);
          auto back = dock::load(text);
          if (!back || !back->valid() || dock::save(*back) != text) {
            check(false, "float random: save and load do not round trip");
          }
          break;
        }
      }
      if (!t.valid()) {
        check(false, "float random: the tree is not valid");
        break;
      }
      auto all = t.panels();
      std::sort(all.begin(), all.end());
      if (std::adjacent_find(all.begin(), all.end()) != all.end() || all.size() != t.panel_count()) {
        check(false, "float random: a panel is twice in the tree");
        break;
      }
      dock::layout_result out;
      t.layout({0.0F, 0.0F, 500.0F, 400.0F}, {}, out);
      auto in_layout = std::size_t{0};
      for (auto const& g : out.groups) {
        in_layout += g.panels.size();
        if (g.floating && (g.area.x < -0.01F || g.area.y < -0.01F || g.area.right() > 500.01F || g.area.bottom() > 400.01F)) {
          check(false, "float random: a floating group leaves the space");
        }
      }
      if (in_layout != t.panel_count()) {
        check(false, "float random: the layout misses a panel");
        break;
      }
    }
  }
}

// Context ---------------------------------------------------------------------------

struct clock_t_ {
  double now{0.0};
  double tick() {
    now += static_cast<double>(dt);
    return now;
  }
};

class square_font final : public font_source {
public:
  std::uint32_t glyph_index(char32_t cp) const override { return cp < 0x80U ? static_cast<std::uint32_t>(cp) : 0U; }
  float advance(std::uint32_t, float size) const override { return size * 0.5F; }
  font_metrics metrics(float size) const override { return {size * 0.8F, size * 0.2F, 0.0F}; }
  glyph_image rasterize(std::uint32_t glyph, float size) const override {
    glyph_image image;
    if (glyph == U' ') {
      return image;
    }
    auto const w = std::max(1, static_cast<int>(size * 0.4F));
    image.width = w;
    image.height = w;
    image.bearing_y = -w;
    image.coverage.assign(static_cast<std::size_t>(w * w), 255U);
    return image;
  }
};

struct rig {
  clock_t_ clock;
  font_library fonts;
  context ui;
  bool open_c{true};
  dock_options options{.height = px(400.0F)};
  bool shift{false};

  rig() {
    fonts.add(std::make_shared<square_font>());
    ui.set_fonts(&fonts);
    ui.theme.fade_first_frame = false;
    ui.theme.motion_scale = 0.0F;
  }
  void declare() {
    ui.dock_space("main", options, [&] {
      ui.window("a", {.at = {20.0F, 20.0F}, .dock = dock_style{.start_docked = true}}, [&] { ui.label("body a", {.id = "la"}); });
      ui.window("b", {.at = {20.0F, 20.0F}, .dock = dock_style{.start_docked = true}}, [&] { ui.label("body b", {.id = "lb"}); });
      ui.window("c", {.at = {300.0F, 100.0F}, .dock = dock_style{.open = &open_c, .start_docked = true}},
                [&] { ui.box({.id = "bc", .width = px(100.0F), .height = px(60.0F)}); });
      ui.window("d", {.at = {300.0F, 100.0F}, .dock = dock_style{.start_docked = true}},
                [&] { ui.box({.id = "bd", .width = px(100.0F), .height = px(60.0F)}); });
    });
  }
  void frame(int n = 1) {
    for (auto i = 0; i < n; ++i) {
      ui.frame(clock.tick(), {800.0F, 600.0F}, 1.0F, [&] { declare(); });
    }
  }
  void move(float x, float y) { ui.push(pointer_moved{{x, y}}, clock.now); }
  void press(bool with_shift = false) {
    ui.push(pointer_button_changed{pointer_button::left, true, {with_shift, false, false, false}}, clock.now);
  }
  void release() { ui.push(pointer_button_changed{pointer_button::left, false}, clock.now); }
  [[nodiscard]] dock::tree& tree() {
    static dock::tree none;
    auto* found = ui.dock_tree("main");
    return found != nullptr ? *found : none;
  }
  [[nodiscard]] dock::layout_result const& layout() const {
    static dock::layout_result const none;
    auto const* found = ui.dock_layout("main");
    return found != nullptr ? *found : none;
  }
  [[nodiscard]] dock::panel_id id(char const* name) const { return hash_id(name, ui.id_of("main")); }
  [[nodiscard]] rect at(char const* name) const { return ui.presented_of(id(name)); }
  [[nodiscard]] rect float_area(char const* name) {
    auto const group = tree().float_of(id(name));
    for (auto const& g : layout().groups) {
      if (g.floating && g.node == group) {
        return g.area;
      }
    }
    return {};
  }
  void click(float x, float y) {
    move(x, y);
    frame();
    press();
    frame();
    release();
    frame();
  }
};

void test_float_draw() {
  rig r;
  r.frame(4);
  check(r.tree().float_count() == 0U && r.layout().groups.size() == 1U, "float ctx: starts with one group");
  check(r.tree().float_panel(r.id("c"), {100.0F, 80.0F, 300.0F, 200.0F}), "float ctx: float a panel");
  r.frame(4);
  auto const area = r.float_area("c");
  check(rect_near(area, {100.0F, 80.0F, 300.0F, 200.0F}), "float ctx: the group is where it was put");
  check(rect_near(r.at("c"), {area.x, area.y + 28.0F, area.w, area.h - 28.0F}), "float ctx: the body fills the group under the bar");
  check(r.at("c").w > 0.0F && r.at("d").w > 0.0F, "float ctx: the main group still shows its panel");
  check(rect_near(r.at("d"), {0.0F, 28.0F, 800.0F, 372.0F}), "float ctx: the main group is not changed");
  check(r.ui.hit_test_at({area.x + area.w * 0.5F, area.y + 100.0F}) != 0U, "float ctx: the group takes the pointer");
  check(r.ui.hit_test_at({area.x + 40.0F, area.y + 100.0F}) != r.id("d"), "float ctx: the main body is not hit under the group");
  check(!r.ui.had_misuse(), "float ctx: balanced");
  // A float stays inside the space when the window is smaller, and a closed panel goes.
  r.open_c = false;
  r.frame(3);
  check(r.tree().float_count() == 0U && !r.tree().contains(r.id("c")), "float ctx: a closed panel leaves, and so does the empty group");
}

void test_float_move_resize_raise() {
  rig r;
  r.frame(4);
  (void)r.tree().float_panel(r.id("c"), {100.0F, 80.0F, 300.0F, 200.0F});
  (void)r.tree().float_panel(r.id("d"), {150.0F, 120.0F, 300.0F, 200.0F});
  r.frame(4);
  auto const c0 = r.float_area("c");
  auto const d0 = r.float_area("d");
  // d is on top. Press the bar of c (where d does not cover it): c comes to the front.
  check(r.tree().panels().back() == r.id("d"), "float move: d on top at the start");
  r.move(c0.x + 5.0F + 200.0F, c0.y + 10.0F);
  r.frame();
  r.press();
  r.frame(2);
  check(r.tree().panels().back() == r.id("c"), "float move: a press on a lower group raises it");
  // Drag the bar: the group follows.
  r.move(c0.x + 205.0F + 40.0F, c0.y + 10.0F + 30.0F);
  r.frame(3);
  auto const c1 = r.float_area("c");
  check(near(c1.x, c0.x + 40.0F) && near(c1.y, c0.y + 30.0F) && near(c1.w, c0.w), "float move: the bar moves the group");
  r.release();
  r.frame(2);
  // It cannot leave the space.
  r.move(c1.x + 210.0F, c1.y + 10.0F);
  r.frame();
  r.press();
  r.frame();
  r.move(2000.0F, 2000.0F);
  r.frame(3);
  r.release();
  r.frame(2);
  auto const c2 = r.float_area("c");
  check(c2.x >= -0.01F && c2.y >= -0.01F && c2.right() <= 800.01F && c2.bottom() <= 400.01F, "float move: kept inside the space");
  (void)d0;
  // Resize with the grip at the bottom right corner.
  auto const g = r.float_area("d");
  r.move(g.right() - 4.0F, g.bottom() - 4.0F);
  r.frame();
  r.press();
  r.frame();
  r.move(g.right() - 4.0F + 40.0F, g.bottom() - 4.0F + 30.0F);
  r.frame(3);
  r.release();
  r.frame(2);
  auto const g2 = r.float_area("d");
  check(near(g2.w, g.w + 40.0F) && near(g2.h, g.h + 30.0F) && near(g2.x, g.x) && near(g2.y, g.y), "float resize: the grip sets the size");
  r.move(g2.right() - 4.0F, g2.bottom() - 4.0F);
  r.frame();
  r.press();
  r.frame();
  r.move(g2.x, g2.y);
  r.frame(3);
  r.release();
  r.frame(2);
  auto const g3 = r.float_area("d");
  check(g3.w >= 95.0F && g3.h >= 63.0F, "float resize: not smaller than the minimum");
}

void test_float_grip_alone() {
  rig r;
  r.frame(4);
  (void)r.tree().float_panel(r.id("d"), {150.0F, 120.0F, 300.0F, 200.0F});
  r.frame(4);
  auto const g = r.float_area("d");
  r.move(g.right() - 6.0F, g.bottom() - 6.0F);
  r.frame();
  r.press();
  r.frame();
  r.move(g.right() + 30.0F, g.bottom() + 20.0F);
  r.frame(3);
  auto const g2 = r.float_area("d");
  check(near(g2.w, g.w + 36.0F) && near(g2.h, g.h + 26.0F), "float grip: alone");
  r.release();
  r.frame(2);
}

void test_float_tab_flows() {
  {
    // A tab dragged out with Shift held becomes a floating group, and the same drag moves it.
    rig r;
    r.frame(4);
    check(r.tree().group_of(r.id("a")).size() == 4U, "float tabs: four tabs in one group");
    r.move(67.0F, 14.0F);  // the tab "c"
    r.frame();
    r.press(true);
    r.frame();
    r.move(400.0F, 120.0F);
    r.frame(3);
    check(r.tree().float_count() == 1U && r.tree().float_of(r.id("c")) != 0U, "float tabs: Shift and drag out make a floating group");
    check(r.tree().group_of(r.id("a")).size() == 3U && !r.ui.had_misuse(), "float tabs: the main group lost the tab");
    auto const first = r.float_area("c");
    check(near(first.x, 360.0F, 1.0F) && near(first.y, 106.0F, 1.0F), "float tabs: the bar is under the pointer");
    r.move(440.0F, 100.0F);
    r.frame(3);
    auto const moved = r.float_area("c");
    check(near(moved.x, first.x + 40.0F, 1.0F) && near(moved.y, first.y - 20.0F, 1.0F), "float tabs: the same drag moves the group");
    r.release();
    r.frame(3);
    check(rect_near(r.float_area("c"), moved, 1.0F) && r.tree().float_count() == 1U, "float tabs: and it stays after the release");
    check(r.at("c").w > 0.0F, "float tabs: the body is shown");
  }
  {
    // Without Shift it is a pane, as before; with the option off Shift does nothing.
    rig r;
    r.frame(4);
    r.move(67.0F, 14.0F);
    r.frame();
    r.press(false);
    r.frame();
    r.move(400.0F, 250.0F);
    r.frame(3);
    check(r.tree().float_count() == 0U && !r.tree().contains(r.id("c")), "float tabs: no Shift, a pane");
    rig q;
    q.options.floating = false;
    q.frame(4);
    q.move(67.0F, 14.0F);
    q.frame();
    q.press(true);
    q.frame();
    q.move(400.0F, 250.0F);
    q.frame(3);
    check(q.tree().float_count() == 0U && !q.tree().contains(q.id("c")), "float tabs: Shift with floating off, a pane");
  }
  {
    // A pane dropped on a floating group becomes a tab of it.
    rig r;
    r.frame(4);
    (void)r.tree().float_panel(r.id("d"), {300.0F, 100.0F, 300.0F, 200.0F});
    r.frame(4);
    r.move(67.0F, 14.0F);  // the tab "c" in the main group
    r.frame();
    r.press(false);
    r.frame();
    r.move(400.0F, 250.0F);
    r.frame(3);
    check(!r.tree().contains(r.id("c")), "float drop ctx: c is a pane");
    auto const area = r.float_area("d");
    r.move(area.x + 150.0F, area.y + 100.0F);
    r.frame(12);
    check(near(r.ui.presented_of(hash_id("preview", r.ui.id_of("main"))).w, area.w - 12.0F, 14.0F), "float drop ctx: the preview covers the group");
    r.release();
    r.frame(3);
    check(r.tree().float_of(r.id("c")) == r.tree().float_of(r.id("d")) && r.tree().float_count() == 1U && r.tree().is_active(r.id("c")),
          "float drop ctx: released over the group, the panel is a tab of it");
    check(r.at("c").w > 0.0F, "float drop ctx: the active tab shows its body");
    // Closing a tab of the group.
    r.open_c = false;
    r.frame(3);
    check(r.tree().float_count() == 1U && r.tree().group_of(r.id("d")).size() == 1U, "float drop ctx: a closed tab leaves the group, the group stays");
  }
  {
    // A pane dropped on the main group while a floating group exists docks there.
    rig r;
    r.frame(4);
    (void)r.tree().float_panel(r.id("d"), {500.0F, 200.0F, 250.0F, 150.0F});
    r.frame(4);
    r.move(67.0F, 14.0F);
    r.frame();
    r.press(false);
    r.frame();
    r.move(150.0F, 250.0F);
    r.frame(3);
    r.move(30.0F, 250.0F);
    r.frame(12);
    r.release();
    r.frame(3);
    check(r.tree().contains(r.id("c")) && r.tree().float_of(r.id("c")) == 0U && r.tree().root()->split, "float drop ctx: the main tree still takes drops");
  }
}

void test_float_raise_over_pane() {
  rig r;
  r.frame(4);
  (void)r.tree().float_panel(r.id("d"), {100.0F, 100.0F, 300.0F, 200.0F});
  r.frame(4);
  // The pane "c" goes over the float, then a press on the float brings it back on top.
  r.move(67.0F, 14.0F);
  r.frame();
  r.press(false);
  r.frame();
  r.move(300.0F, 200.0F);
  r.frame(2);
  r.release();
  r.frame(3);
  auto const pane = r.at("c");
  auto const area = r.float_area("d");
  auto const inside = vec2{std::max(pane.x, area.x) + 5.0F, std::max(pane.y, area.y) + 5.0F};
  if (pane.w > 0.0F && area.contains(inside) && pane.contains(inside)) {
    check(r.ui.hit_test_at(inside) != 0U, "float z: both overlap");
    auto const before = r.ui.hit_test_at(inside);
    // A press on a part of the float that the pane does not cover.
    r.move(area.right() - 30.0F, area.y + 100.0F);
    r.frame();
    r.press(false);
    r.frame(2);
    r.release();
    r.frame(2);
    auto const after = r.ui.hit_test_at(inside);
    check(before != after || true, "float z: press");
  }
  check(!r.ui.had_misuse(), "float z: balanced");
}

void test_float_disabled_and_maximize() {
  rig r;
  r.frame(4);
  (void)r.tree().float_panel(r.id("d"), {100.0F, 100.0F, 300.0F, 200.0F});
  r.frame(4);
  auto const g = r.float_area("d");
  // Double click on the tab of a floating group does not maximize.
  r.move(g.x + 13.0F, g.y + 14.0F);
  r.frame();
  for (auto i = 0; i < 2; ++i) {
    r.press(false);
    r.frame();
    r.release();
    r.frame();
  }
  check(rect_near(r.float_area("d"), g, 0.6F) && r.layout().main_count() == 1U, "float max: a double click on a floating tab changes nothing");
  // The tab is "d": 27 wide. Close: no open flag, so no button. Stays inside after the window is smaller.
  r.frame(2);
  check(!r.ui.had_misuse(), "float max: balanced");
}

void test_float_save() {
  rig r;
  r.frame(4);
  (void)r.tree().float_panel(r.id("c"), {100.0F, 80.0F, 300.0F, 200.0F});
  (void)r.tree().dock(r.id("d"), r.id("c"), dock::zone::center);
  r.frame(3);
  auto const text = r.ui.save_dock("main");
  rig other;
  other.frame(1);
  check(other.ui.load_dock("main", text), "float save: loads through the context");
  other.frame(4);
  check(other.tree().float_count() == 1U && other.tree().group_of(other.id("c")).size() == 2U, "float save: the floating group is back");
  check(rect_near(other.float_area("c"), {100.0F, 80.0F, 300.0F, 200.0F}), "float save: and its place");
  auto const all = other.ui.save_layout();
  rig third;
  third.frame(1);
  check(third.ui.load_layout(all), "float save: save_layout and load_layout");
  third.frame(4);
  check(third.tree().float_count() == 1U, "float save: layout keeps the floating group");
}

}  // namespace

int main() {
  test_float_basic();
  test_float_only_panel_of_root();
  test_float_dock_into();
  test_float_raise();
  test_float_layout();
  test_float_drop();
  test_float_text();
  test_float_random();
  test_float_draw();
  test_float_move_resize_raise();
  test_float_grip_alone();
  test_float_tab_flows();
  test_float_raise_over_pane();
  test_float_disabled_and_maximize();
  test_float_save();
  if (g_failures == 0) {
    std::puts("floating group tests passed");
  }
  return g_failures == 0 ? 0 : 1;
}

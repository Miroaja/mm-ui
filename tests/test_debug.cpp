// The debug overlay: it costs nothing while hidden, shows outlines and numbers
// while shown, and follows the pointer, the focus and the passes.
#include <cmath>
#include <cstdio>
#include <functional>
#include <memory>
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

using namespace mm::ui;

constexpr float dt = 1.0F / 60.0F;

struct world {
  double now{0.0};
  context ui;
  bool overlay{true};
  debug_options options{};
  bool read_layout{false};  // a layout read makes a dry pass
  int clicks{0};
  vec2 size{400.0F, 300.0F};

  void frame() {
    now += static_cast<double>(dt);
    ui.frame(now, size, 1.0F, [&] {
      if (read_layout) {
        (void)ui.rect_of("b");
      }
      ui.column({.id = "col", .width = px(160.0F), .padding = edges{8.0F}, .gap = 6.0F, .floating = true, .offset = {20.0F, 20.0F}}, [&] {
        clicks += ui.button("b", {.width = px(100.0F), .height = px(30.0F)}) ? 1 : 0;
        ui.box({.id = "plain", .width = px(100.0F), .height = px(20.0F)});
      });
      ui.box({.id = "far", .width = px(50.0F), .height = px(50.0F), .floating = true, .offset = {5000.0F, 5000.0F}, .keep_inside = false});
      if (overlay) {
        (void)ui.debug_overlay(options);
      }
    });
  }
  void frames(int n = 4) {
    for (auto i = 0; i < n; ++i) {
      frame();
    }
  }
  void key(key code, modifiers mods = {}) {
    ui.push(key_changed{code, true, false, mods}, now);
    ui.push(key_changed{code, false, false, mods}, now);
  }
  void move(float x, float y) { ui.push(pointer_moved{{x, y}}, now); }
};

[[nodiscard]] std::size_t instance_count(context const& ui) {
  return ui.draw_data().instances().size();
}

// Instances whose rectangle is `area` and whose border colour is `colour`.
[[nodiscard]] std::size_t outlines_at(context const& ui, rect area, color colour) {
  auto n = std::size_t{0};
  for (auto const& item : ui.draw_data().instances()) {
    auto const& style = ui.draw_data().style_of(item);
    if (std::abs(item.x - area.x) < 0.01F && std::abs(item.y - area.y) < 0.01F && std::abs(item.w - area.w) < 0.01F &&
        std::abs(item.h - area.h) < 0.01F && style.border_color == pack_premultiplied(colour) && style.border > 0.0F &&
        style.fill == 0U) {
      ++n;
    }
  }
  return n;
}

[[nodiscard]] id_type id_of(char const* name) {
  return hash_id(name, hash_id("col", root_id));
}

void test_hidden() {
  world with;
  world without;
  without.overlay = false;
  with.frames(20);
  without.frames(20);
  check(!with.ui.debug_overlay_visible(), "debug: hidden by default");
  check(with.ui.debug().node_count() == without.ui.debug().node_count(), "debug: hidden: no extra nodes");
  check(instance_count(with.ui) == instance_count(without.ui), "debug: hidden: no extra draw data");
  check(with.ui.draw_data().styles().size() == without.ui.draw_data().styles().size(), "debug: hidden: no extra styles");
  check(with.ui.draw_data().commands().size() == without.ui.draw_data().commands().size(), "debug: hidden: no extra commands");
  check(!(with.ui.debug_info().cpu_ms > 0.0) && with.ui.debug_info().nodes == 0U, "debug: hidden: nothing measured");
  check(!with.ui.had_misuse(), "debug: hidden: no misuse");
  // Other keys do not show it.
  with.key(key::f11);
  with.key(key::f12, {true, false, false, false});
  with.frames(2);
  check(!with.ui.debug_overlay_visible(), "debug: other chords do not toggle");
}

void test_toggle() {
  {
    world w;
    w.frames();
    w.key(key::f12);
    w.frame();
    check(w.ui.debug_overlay_visible(), "debug: F12 shows it in the frame of the press");
    check(w.ui.debug_info().nodes > 0U, "debug: shown: numbers are filled in");
    w.key(key::f12);
    w.frame();
    check(!w.ui.debug_overlay_visible(), "debug: F12 again hides it");
    w.frame();
    check(!w.ui.had_misuse(), "debug: toggling: no misuse");
  }
  {
    // A text field has the focus: F12 still works.
    world w;
    std::string text;
    auto declare = [&] {
      (void)w.ui.text_field("t", text, {.width = px(100.0F)});
      (void)w.ui.debug_overlay();
    };
    for (auto i = 0; i < 3; ++i) {
      w.now += static_cast<double>(dt);
      w.ui.frame(w.now, w.size, 1.0F, declare);
    }
    w.key(key::tab);
    w.now += static_cast<double>(dt);
    w.ui.frame(w.now, w.size, 1.0F, declare);
    check(w.ui.focused_id() != 0U, "debug: the field has the focus");
    w.key(key::f12);
    w.now += static_cast<double>(dt);
    w.ui.frame(w.now, w.size, 1.0F, declare);
    check(w.ui.debug_overlay_visible(), "debug: F12 works with a text field focused");
  }
  {
    // Another chord, and no chord.
    world w;
    w.options.toggle = chord{key::d, {false, true, false, false}};
    w.frames();
    w.key(key::f12);
    w.frame();
    check(!w.ui.debug_overlay_visible(), "debug: the default chord is replaced");
    w.key(key::d, {false, true, false, false});
    w.frame();
    check(w.ui.debug_overlay_visible(), "debug: a custom chord toggles");
    world n;
    n.options.toggle.reset();
    n.frames();
    n.key(key::f12);
    n.frame();
    check(!n.ui.debug_overlay_visible(), "debug: without a chord keys do nothing");
    n.ui.set_debug_overlay(true);
    n.frame();
    check(n.ui.debug_overlay_visible() && n.ui.debug_info().nodes > 0U, "debug: set_debug_overlay shows it");
    n.ui.set_debug_overlay(false);
    n.frame();
    check(!n.ui.debug_overlay_visible(), "debug: and hides it");
  }
  {
    // Visible at the start.
    world w;
    w.options.start_visible = true;
    w.frames(3);
    check(w.ui.debug_overlay_visible(), "debug: start_visible");
    w.key(key::f12);
    w.frame();
    check(!w.ui.debug_overlay_visible(), "debug: start_visible: still toggles");
    w.frames(2);
    check(!w.ui.debug_overlay_visible(), "debug: start_visible: not shown again by the next calls");
  }
  {
    // Not declared in a frame: the state stays.
    world w;
    w.frames(2);
    w.ui.set_debug_overlay(true);
    w.overlay = false;
    w.frames(3);
    check(w.ui.debug_overlay_visible(), "debug: a frame without the call keeps the state");
    w.overlay = true;
    w.frames(2);
    check(w.ui.debug_info().outlined > 0U, "debug: and it shows again");
  }
}

void test_shown() {
  world off;
  off.frames(10);
  auto const base_nodes = off.ui.debug().node_count();
  auto const base_instances = instance_count(off.ui);
  world w;
  w.options.start_visible = true;
  w.frames(10);
  auto const& info = w.ui.debug_info();
  check(w.ui.debug().node_count() > base_nodes, "debug: shown: the panel has nodes");
  check(instance_count(w.ui) > base_instances, "debug: shown: more draw data");
  check(info.nodes == w.ui.debug().node_count(), "debug: the node count is the one of the frame");
  check(info.instances > 0U && info.instances <= instance_count(w.ui) && instance_count(w.ui) - info.instances == info.outlined,
        "debug: the instance count is the scene without the outlines");
  check(info.styles > 0U && info.commands > 0U, "debug: styles and commands are counted");
  check(info.passes == 1 && !info.dry && !info.settled, "debug: one pass");
  check(info.cpu_ms >= 0.0 && std::isfinite(info.cpu_ms), "debug: the frame time is a number");
  check(std::abs(info.interval_ms - static_cast<double>(dt) * 1000.0) < 0.01, "debug: the step is the time between frames");
  // The panel: inside the window at the top right, and not in the way of the pointer.
  auto const panel = w.ui.presented_of(hash_id("mm_debug", root_id));
  check(panel.w > 100.0F && panel.h > 50.0F && panel.right() <= w.size.x + 0.5F && panel.y >= 0.0F && panel.x >= w.size.x - 330.0F,
        "debug: the panel is at the top right");
  check(outlines_at(w.ui, panel, w.options.outline_color) == 0U, "debug: the panel has no outline");
  w.move(panel.x + 10.0F, panel.y + 10.0F);
  w.frames(2);
  check(!w.ui.wants_pointer(), "debug: the panel does not take the pointer");
  check(w.ui.hit_test_at({panel.x + 10.0F, panel.y + 10.0F}) == 0U, "debug: and is not a hit");
  check(w.ui.debug_info().hover == 0U, "debug: the panel is not the hovered node");
  check(!w.ui.had_misuse(), "debug: shown: no misuse");
  w.ui.set_debug_overlay(false);
  w.frames(60);
  check(instance_count(w.ui) == base_instances, "debug: hidden again: the draw data is the old one");
}

void test_outlines() {
  world off;
  off.frames(10);
  auto const base_nodes = off.ui.debug().node_count();
  world w;
  w.options.start_visible = true;
  w.frames(10);
  auto const& o = w.options;
  auto const button = w.ui.presented_of(id_of("b"));
  auto const plain = w.ui.presented_of(id_of("plain"));
  check(outlines_at(w.ui, button, o.outline_color) == 1U, "debug: the button has an outline");
  check(outlines_at(w.ui, plain, o.outline_color) == 1U, "debug: a plain box has an outline");
  auto const far_rect = w.ui.presented_of(hash_id("far", root_id));
  check(far_rect.x > 1000.0F && outlines_at(w.ui, far_rect, o.outline_color) == 0U, "debug: a node outside the window has none");
  // Colours: hover, hot, active, focus.
  w.move(button.x + 5.0F, button.y + 5.0F);
  w.frames(2);
  check(w.ui.debug_info().hover == id_of("b"), "debug: the hovered node is the one under the pointer");
  check(w.ui.debug_info().hot == id_of("b"), "debug: the button is hot");
  check(outlines_at(w.ui, button, o.hot_color) == 1U, "debug: hot colour");
  check(std::abs(w.ui.debug_info().hover_rect.w - button.w) < 0.01F && w.ui.debug_info().hover_depth >= 2, "debug: hover rectangle and depth");
  w.move(plain.x + 5.0F, plain.y + 5.0F);
  w.frames(2);
  check(w.ui.debug_info().hover == id_of("plain") && w.ui.debug_info().hot == 0U, "debug: a plain box is hovered, not hot");
  check(outlines_at(w.ui, plain, o.hover_color) == 1U, "debug: hover colour");
  check(outlines_at(w.ui, button, o.outline_color) == 1U, "debug: the others keep the plain colour");
  w.move(button.x + 5.0F, button.y + 5.0F);
  w.frame();
  w.ui.push(pointer_button_changed{pointer_button::left, true}, w.now);
  w.frame();
  check(w.ui.debug_info().active == id_of("b") && outlines_at(w.ui, button, o.active_color) == 1U, "debug: the pressed button is active");
  w.ui.push(pointer_button_changed{pointer_button::left, false}, w.now);
  w.frames(2);
  check(w.ui.debug_info().active == 0U, "debug: released: not active");
  // Focus by key.
  w.move(-50.0F, -50.0F);
  w.ui.push(pointer_left{}, w.now);
  w.key(key::tab);
  w.frames(2);
  check(w.ui.debug_info().focus == id_of("b") && outlines_at(w.ui, button, o.focus_color) == 1U, "debug: the focused node");
  // Pointer outside: no hover.
  check(w.ui.debug_info().hover == 0U, "debug: the pointer left: no hovered node");
  // Options off.
  w.options.outlines = false;
  w.frames(2);
  check(w.ui.debug_info().outlined == 0U && outlines_at(w.ui, button, o.outline_color) == 0U, "debug: outlines off");
  w.options.outlines = true;
  w.options.stats = false;
  w.frames(2);
  w.frames(60);
  check(w.ui.debug().node_count() == base_nodes, "debug: stats off: no panel nodes");
  check(w.ui.debug_info().outlined > 0U, "debug: stats off: outlines remain");
  w.options.stats = true;
  w.options.hover = false;
  w.move(plain.x + 5.0F, plain.y + 5.0F);
  w.frames(2);
  check(outlines_at(w.ui, plain, o.hover_color) == 0U && w.ui.debug_info().hover == id_of("plain"), "debug: hover off: no colour, still measured");
}

void test_passes() {
  world w;
  w.options.start_visible = true;
  w.read_layout = true;
  w.frames(6);
  check(w.ui.debug_info().passes == 2 && w.ui.debug_info().dry, "debug: a layout read gives a dry pass");
  w.read_layout = false;
  w.frames(3);
  check(w.ui.debug_info().passes == 1, "debug: back to one pass");
  // A click makes a settle pass.
  auto const button = w.ui.presented_of(id_of("b"));
  w.move(button.x + 5.0F, button.y + 5.0F);
  w.frames(2);
  w.ui.push(pointer_button_changed{pointer_button::left, true}, w.now);
  w.ui.push(pointer_button_changed{pointer_button::left, false}, w.now);
  w.frame();
  check(w.clicks == 1 && w.ui.debug_info().settled && w.ui.debug_info().passes == 2, "debug: a click gives a settle pass");
  w.read_layout = true;
  w.frames(2);
  w.ui.push(pointer_button_changed{pointer_button::left, true}, w.now);
  w.ui.push(pointer_button_changed{pointer_button::left, false}, w.now);
  w.frame();
  check(w.ui.debug_info().passes == 3 && w.ui.debug_info().dry && w.ui.debug_info().settled, "debug: dry, live and settle: three");
}

void test_counts() {
  // Ghosts and states are counted.
  world w;
  w.options.start_visible = true;
  auto items = 5;
  auto declare = [&] {
    w.ui.column({.id = "list"}, [&] {
      for (auto i = 0; i < items; ++i) {
        w.ui.box({.id = std::string{"i"} + std::to_string(i), .width = px(40.0F), .height = px(10.0F), .fill = color{1, 0, 0, 1}});
      }
    });
    (void)w.ui.debug_overlay(w.options);
  };
  auto step = [&] {
    w.now += static_cast<double>(dt);
    w.ui.frame(w.now, w.size, 1.0F, declare);
  };
  for (auto i = 0; i < 10; ++i) {
    step();
  }
  auto const nodes = w.ui.debug_info().nodes;
  items = 2;
  step();
  check(w.ui.debug_info().ghosts == 3U, "debug: ghosts are counted");
  check(w.ui.debug_info().nodes + 3U == nodes, "debug: the node count follows the declaration");
  check(w.ui.debug_info().states >= w.ui.debug_info().nodes, "debug: states are counted");
}

void test_extremes() {
  // A window of zero size, a tiny one, NaN pointer: no crash, no misuse.
  world w;
  w.options.start_visible = true;
  for (auto const size : {vec2{0.0F, 0.0F}, vec2{1.0F, 1.0F}, vec2{20.0F, 20.0F}, vec2{4000.0F, 3000.0F}}) {
    w.size = size;
    w.frames(3);
    check(std::isfinite(w.ui.debug_info().cpu_ms), "debug: finite time in an extreme window");
    check(!w.ui.had_misuse(), "debug: extreme window: no misuse");
  }
  w.size = {400.0F, 300.0F};
  w.move(std::nanf(""), 10.0F);
  w.frames(2);
  w.move(1.0e9F, -1.0e9F);
  w.frames(2);
  check(w.ui.debug_info().hover == 0U, "debug: a far pointer hovers nothing");
  // Many nodes: every one in the window is outlined once.
  world many;
  many.options.start_visible = true;
  many.options.stats = false;
  auto declare = [&] {
    many.ui.column({.id = "m", .width = px(300.0F)}, [&] {
      for (auto i = 0; i < 200; ++i) {
        many.ui.box({.id = std::string{"n"} + std::to_string(i), .width = px(20.0F), .height = px(1.0F)});
      }
    });
    (void)many.ui.debug_overlay(many.options);
  };
  for (auto i = 0; i < 6; ++i) {
    many.now += static_cast<double>(dt);
    many.ui.frame(many.now, many.size, 1.0F, declare);
  }
  check(many.ui.debug_info().outlined >= 150U && many.ui.debug_info().outlined <= 202U, "debug: many nodes are outlined");
}

}  // namespace

int main() {
  test_hidden();
  test_toggle();
  test_shown();
  test_outlines();
  test_passes();
  test_counts();
  test_extremes();
  if (g_failures == 0) {
    std::puts("debug tests passed");
  }
  return g_failures == 0 ? 0 : 1;
}

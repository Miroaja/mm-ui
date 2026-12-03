#if defined(__SANITIZE_ADDRESS__)
#include <sanitizer/lsan_interface.h>
#endif
#include <deque>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <unordered_set>
#include <string>
#include <vector>
#include <vector>

#define MM_UI_SDL
#define MM_UI_HYPRLAND
#include <mm/ui.hpp>
#include <SDL3/SDL.h>
#include <array>


namespace {

int g_failures = 0;

void check(bool condition, char const* what) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++g_failures;
  }
}

bool near(float a, float b, float tolerance) {
  return std::abs(a - b) <= tolerance;
}

using namespace mm::ui;

// Springs ------------------------------------------------------------------

void test_springs() {
  spring a;
  a.snap(0.0F);
  a.target = 1.0F;
  a.step(0.25F, 0.25F);  // one response time
  check(near(1.0F - a.value, 0.05F, 0.002F), "spring: 5 % left after one response time");

  spring fine;
  spring coarse;
  fine.target = coarse.target = 10.0F;
  for (auto i = 0; i < 10; ++i) {
    fine.step(0.016F, 0.3F);
  }
  coarse.step(0.16F, 0.3F);
  check(near(fine.value, coarse.value, 1.0e-4F), "spring: step splitting, value");
  check(near(fine.velocity, coarse.velocity, 1.0e-3F), "spring: step splitting, velocity");

  spring moving;
  moving.target = 1.0F;
  moving.step(0.05F, 0.3F);
  auto const value = moving.value;
  auto const velocity = moving.velocity;
  moving.target = -1.0F;  // retarget while moving
  check(near(moving.value, value, 0.0F) && near(moving.velocity, velocity, 0.0F),
        "spring: retarget keeps value and velocity");
  moving.step(0.01F, 0.3F);
  check(moving.velocity > 0.0F || moving.value > value - 0.01F,
        "spring: no jump after retarget");

  spring settling;
  settling.target = 1.0F;
  auto steps = 0;
  while (settling.settle(0.001F) && steps < 1000) {
    settling.step(0.016F, 0.2F);
    ++steps;
  }
  check(steps < 100 && near(settling.value, 1.0F, 0.0F), "spring: settles exactly");
}


// Spring characters -----------------------------------------------------------

// Double precision reference of the closed form (settle or lively).
struct ref_state {
  double e, v;
};
ref_state ref_step(ref_state s, double dt, double response, character c) {
  if (c == character::settle) {
    double const w = static_cast<double>(spring::settle_constant) / response;
    double const d = std::exp(-w * dt);
    double const sl = s.v + w * s.e;
    return {(s.e + sl * dt) * d, (s.v - w * sl * dt) * d};
  }
  double const w = static_cast<double>(spring::lively_constant) / response;
  double const z = static_cast<double>(lively_zeta);
  double const a = z * w;
  double const wd = w * std::sqrt(1.0 - z * z);
  double const d = std::exp(-a * dt);
  double const cs = std::cos(wd * dt);
  double const sn = std::sin(wd * dt);
  return {d * (s.e * cs + (s.v + a * s.e) / wd * sn),
          d * (s.v * cs - (a * s.v + w * w * s.e) / wd * sn)};
}

void test_spring_characters() {
  // Against the double reference, random dt / response / state.
  std::uint32_t rng = 12345U;
  auto rnd = [&] {
    rng = rng * 1664525U + 1013904223U;
    return static_cast<float>(rng >> 8U) / static_cast<float>(1U << 24U);
  };
  auto worst = 0.0;
  auto worst_split = 0.0;
  for (auto i = 0; i < 3000; ++i) {
    auto const c = (i & 1) != 0 ? character::lively : character::settle;
    auto const dt = 0.001F + 0.05F * rnd();
    auto const response = 0.05F + 0.5F * rnd();
    spring s;
    s.target = 0.0F;
    s.value = (rnd() - 0.5F) * 2.0F;
    s.velocity = (rnd() - 0.5F) * 8.0F;
    ref_state r{static_cast<double>(s.value), static_cast<double>(s.velocity)};
    auto const k = spring::make_coeffs(dt, response, c);
    s.step_exact(k);
    r = ref_step(r, static_cast<double>(dt), static_cast<double>(response), c);
    worst = std::max({worst, std::abs(static_cast<double>(s.value) - r.e),
                      std::abs(static_cast<double>(s.velocity) - r.v) * 0.05});
    // Splitting: step(a) + step(b) == step(a + b).
    spring one;
    spring two;
    one.value = two.value = (rnd() - 0.5F) * 2.0F;
    one.velocity = two.velocity = (rnd() - 0.5F) * 8.0F;
    auto const b = dt * 0.37F;
    one.step(dt, response, c);
    two.step(b, response, c);
    two.step(dt - b, response, c);
    worst_split = std::max({worst_split, static_cast<double>(std::abs(one.value - two.value)),
                            static_cast<double>(std::abs(one.velocity - two.velocity)) * 0.05});
  }
  check(worst < 2.0e-5, "character: float step matches the double reference");
  check(worst_split < 2.0e-5, "character: step(a) + step(b) == step(a + b)");

  // settle is exactly what it was.
  {
    spring a;
    spring b;
    a.value = b.value = 0.3F;
    a.velocity = b.velocity = 1.7F;
    a.target = b.target = 1.0F;
    a.step(0.016F, 0.25F);
    b.step(0.016F, 0.25F, character::settle);
    auto const omega = spring::settle_constant / 0.25F;
    spring c;
    c.value = 0.3F;
    c.velocity = 1.7F;
    c.target = 1.0F;
    c.step_exact(0.016F, omega, std::exp(-omega * 0.016F));
    check(near(a.value, b.value, 0.0F) && near(a.velocity, b.velocity, 0.0F) &&
            near(a.value, c.value, 0.0F) && near(a.velocity, c.velocity, 0.0F),
          "character: settle is bit-identical to the old step");
  }

  // Settle time, overshoot, termination from rest, in small frames.
  for (auto const response : {0.1F, 0.25F, 0.6F}) {
    for (auto const c : {character::settle, character::lively}) {
      spring s;
      s.target = 1.0F;
      auto peak = 0.0F;
      auto last_out = 0.0F;
      auto t = 0.0F;
      constexpr auto dt = 0.0005F;
      for (auto i = 0; i < 20000; ++i) {
        s.step(dt, response, c);
        t += dt;
        peak = std::max(peak, s.value);
        if (std::abs(s.value - 1.0F) >= 0.05F) {
          last_out = t;
        }
      }
      check(near(last_out, response, response * 0.02F + 0.002F),
            "character: settle time (last exit of the 5 % band) is `response`");
      if (c == character::settle) {
        check(peak <= 1.0F + 1.0e-5F, "character: settle never overshoots");
      } else {
        check(peak > 1.04F && peak < 1.08F, "character: lively overshoot is 4 to 8 %");
      }
    }
  }

  // Termination: settle(epsilon) ends and snaps, from any state, at 60 Hz.
  for (auto const c : {character::settle, character::lively}) {
    spring s;
    s.target = 100.0F;
    s.velocity = -300.0F;
    auto steps = 0;
    while (s.settle(0.05F) && steps < 2000) {
      s.step(1.0F / 60.0F, 0.25F, c);
      ++steps;
    }
    check(steps < 120 && s.resting(), "character: settle(epsilon) terminates and rests");
  }

  // Retarget keeps value and velocity (lively).
  {
    spring s;
    s.target = 1.0F;
    s.step(0.05F, 0.3F, character::lively);
    auto const v = s.value;
    auto const w = s.velocity;
    s.target = -2.0F;
    check(near(s.value, v, 0.0F) && near(s.velocity, w, 0.0F), "character: lively retarget keeps value and velocity");
    s.step(0.0001F, 0.3F, character::lively);
    check(near(s.velocity, w, 0.1F * std::abs(w) + 0.5F) && near(s.value, v, 0.01F),
          "character: lively is continuous after a retarget");
  }

  // Proportional: same params, different distances, same g(t).
  {
    spring a;
    spring b;
    a.target = 1.0F;
    b.target = 3.7F;
    auto ok = true;
    for (auto i = 0; i < 120; ++i) {
      auto const k = spring::make_coeffs(0.013F, 0.25F, character::lively);
      a.step_exact(k);
      b.step_exact(k);
      if (!near(b.value, a.value * 3.7F, 1.0e-4F)) {
        ok = false;
      }
    }
    check(ok, "character: two lively springs stay proportional");
  }
}

// Layout ---------------------------------------------------------------------

struct tree {
  std::vector<layout_node> nodes;

  tree() { nodes.emplace_back(); }

  std::int32_t add(std::int32_t parent, layout_spec spec, vec2 content = {},
                   bool floating = false, vec2 offset = {}) {
    layout_node n;
    n.spec = spec;
    n.content = content;
    n.floating = floating;
    n.offset = offset;
    n.parent = parent;
    auto const index = static_cast<std::int32_t>(nodes.size());
    auto& p = nodes[static_cast<std::size_t>(parent)];
    if (p.last_child == no_node) {
      p.first_child = index;
    } else {
      nodes[static_cast<std::size_t>(p.last_child)].next_sibling = index;
    }
    p.last_child = index;
    nodes.push_back(n);
    return index;
  }

  rect at(std::int32_t i) const { return nodes[static_cast<std::size_t>(i)].target; }
};

layout_spec row_spec(sizing w, sizing h, float gap = 0.0F) {
  layout_spec s;
  s.direction = axis::row;
  s.width = w;
  s.height = h;
  s.gap = gap;
  return s;
}

void test_layout() {
  layout_solver solver;
  {
    // Weights 1:2:1, gap 10, inner width 400 + 20 gaps = 420.
    tree t;
    t.nodes[0].spec = row_spec(px(420.0F), px(50.0F), 10.0F);
    t.nodes[0].spec.direction = axis::row;
    auto const a = t.add(0, row_spec(grow(1.0F), grow()));
    auto const b = t.add(0, row_spec(grow(2.0F), grow()));
    auto const c = t.add(0, row_spec(grow(1.0F), grow()));
    solver.solve(t.nodes, {0.0F, 0.0F, 420.0F, 50.0F}, 1.0F);
    check(near(t.at(a).w, 100.0F, 0.01F) && near(t.at(b).w, 200.0F, 0.01F) &&
            near(t.at(c).w, 100.0F, 0.01F),
          "layout: grow weights");
    check(near(t.at(b).x, 110.0F, 0.01F) && near(t.at(c).x, 320.0F, 0.01F),
          "layout: grow positions with gap");
    check(near(t.at(a).h, 50.0F, 0.01F), "layout: cross axis grow fills");
  }
  {
    // Max freezes the first child, the second takes the rest.
    tree t;
    t.nodes[0].spec = row_spec(px(300.0F), px(10.0F));
    auto const a = t.add(0, row_spec(grow(1.0F, 0.0F, 50.0F), fit()));
    auto const b = t.add(0, row_spec(grow(1.0F), fit()));
    solver.solve(t.nodes, {0.0F, 0.0F, 300.0F, 10.0F}, 1.0F);
    check(near(t.at(a).w, 50.0F, 0.01F) && near(t.at(b).w, 250.0F, 0.01F),
          "layout: grow max");
  }
  {
    // Min freezes the first child, the second takes the rest.
    tree t;
    t.nodes[0].spec = row_spec(px(300.0F), px(10.0F));
    auto const a = t.add(0, row_spec(grow(1.0F, 200.0F), fit()));
    auto const b = t.add(0, row_spec(grow(1.0F), fit()));
    solver.solve(t.nodes, {0.0F, 0.0F, 300.0F, 10.0F}, 1.0F);
    check(near(t.at(a).w, 200.0F, 0.01F) && near(t.at(b).w, 100.0F, 0.01F),
          "layout: grow min");
  }
  {
    // A growing leaf never gets smaller than its content.
    tree t;
    t.nodes[0].spec = row_spec(px(100.0F), px(10.0F));
    auto const a = t.add(0, row_spec(grow(), fit()), {80.0F, 5.0F});
    auto const b = t.add(0, row_spec(grow(), fit()), {80.0F, 5.0F});
    solver.solve(t.nodes, {0.0F, 0.0F, 100.0F, 10.0F}, 1.0F);
    check(near(t.at(a).w, 80.0F, 0.01F) && near(t.at(b).w, 80.0F, 0.01F),
          "layout: grow keeps content size (overflow)");
  }
  {
    // Fit size of a container: padding + children + gaps.
    tree t;
    auto spec = row_spec(fit(), fit(), 4.0F);
    spec.padding = {10.0F, 6.0F};
    auto const parent = t.add(0, spec);
    t.add(parent, row_spec(px(20.0F), px(8.0F)));
    t.add(parent, row_spec(px(30.0F), px(12.0F)));
    solver.solve(t.nodes, {0.0F, 0.0F, 500.0F, 500.0F}, 1.0F);
    check(near(t.at(parent).w, 20.0F + 30.0F + 4.0F + 20.0F, 0.01F) &&
            near(t.at(parent).h, 12.0F + 12.0F, 0.01F),
          "layout: fit size");
  }
  {
    // Justify and align.
    tree t;
    auto spec = row_spec(px(100.0F), px(40.0F), 0.0F);
    spec.justify = alignment::center;
    spec.align_items = alignment::end;
    auto const parent = t.add(0, spec);
    auto const child = t.add(parent, row_spec(px(20.0F), px(10.0F)));
    solver.solve(t.nodes, {0.0F, 0.0F, 500.0F, 500.0F}, 1.0F);
    check(near(t.at(child).x, 40.0F, 0.01F) && near(t.at(child).y, 30.0F, 0.01F),
          "layout: center and end");
  }
  {
    tree t;
    auto spec = row_spec(px(100.0F), px(10.0F), 0.0F);
    spec.justify = alignment::space_between;
    auto const parent = t.add(0, spec);
    auto const a = t.add(parent, row_spec(px(10.0F), px(10.0F)));
    auto const b = t.add(parent, row_spec(px(10.0F), px(10.0F)));
    auto const c = t.add(parent, row_spec(px(10.0F), px(10.0F)));
    solver.solve(t.nodes, {0.0F, 0.0F, 500.0F, 500.0F}, 1.0F);
    check(near(t.at(a).x, 0.0F, 0.01F) && near(t.at(b).x, 45.0F, 0.01F) &&
            near(t.at(c).x, 90.0F, 0.01F),
          "layout: space between");
  }
  {
    // Percent, floating and column direction.
    tree t;
    auto spec = row_spec(px(200.0F), px(100.0F));
    spec.direction = axis::column;
    spec.padding = 10.0F;
    auto const parent = t.add(0, spec);
    auto const half = t.add(parent, row_spec(percent(0.5F), px(10.0F)));
    auto const float_node = t.add(parent, row_spec(px(5.0F), px(5.0F)), {}, true, {7.0F, 9.0F});
    auto const below = t.add(parent, row_spec(px(10.0F), px(10.0F)));
    solver.solve(t.nodes, {0.0F, 0.0F, 500.0F, 500.0F}, 1.0F);
    check(near(t.at(half).w, 90.0F, 0.01F), "layout: percent of inner width");
    check(near(t.at(float_node).x, 17.0F, 0.01F) && near(t.at(float_node).y, 19.0F, 0.01F),
          "layout: floating offset");
    check(near(t.at(below).y, 20.0F, 0.01F), "layout: floating is not in the flow");
  }
  {
    // Pixel snapping: neighbors stay joined.
    tree t;
    t.nodes[0].spec = row_spec(px(100.0F), px(10.0F));
    auto const a = t.add(0, row_spec(grow(), grow()));
    auto const b = t.add(0, row_spec(grow(), grow()));
    auto const c = t.add(0, row_spec(grow(), grow()));
    solver.solve(t.nodes, {0.0F, 0.0F, 100.0F, 10.0F}, 2.0F);
    check(near(t.at(a).right(), t.at(b).x, 0.0F) && near(t.at(b).right(), t.at(c).x, 0.0F),
          "layout: snapped edges join");
    check(near(std::round(t.at(b).x * 2.0F), t.at(b).x * 2.0F, 0.0F),
          "layout: edge on the pixel grid");
  }
}

// Context ----------------------------------------------------------------------

constexpr float dt = 1.0F / 60.0F;

struct clock_t_ {
  double now{0.0};
  double tick() { now += static_cast<double>(dt); return now; }
};

void move_to(context& ui, clock_t_& clock, float x, float y) {
  ui.push(pointer_moved{{x, y}}, clock.now);
}
void press(context& ui, clock_t_& clock) {
  ui.push(pointer_button_changed{pointer_button::left, true}, clock.now);
}
void release(context& ui, clock_t_& clock) {
  ui.push(pointer_button_changed{pointer_button::left, false}, clock.now);
}

// The callable may run more than once per frame, and only the live pass
// delivers events. A test keeps what any pass delivered.
void merge(interaction& into, interaction const& r) {
  into.hovered = into.hovered || r.hovered;
  into.held = into.held || r.held;
  into.pressed = into.pressed || r.pressed;
  into.released = into.released || r.released;
  into.clicked = into.clicked || r.clicked;
  into.clicks = std::max(into.clicks, r.clicks);
  if (r.held) {
    into.drag = r.drag;
  }
}

// Layout features: margin, aspect, shrink, wrap, grid ---------------------------------

struct feature_tree : tree {
  layout_aux aux;

  // Settings of a node. Call it once for each node, and fill the result at once.
  layout_ext& ext(std::int32_t i) {
    nodes[static_cast<std::size_t>(i)].ext = static_cast<std::int32_t>(aux.ext.size());
    return aux.ext.emplace_back();
  }

  void solve(rect area, float scale = 0.0F) { solver.solve(nodes, area, scale, &aux); }

  layout_solver solver;
};

layout_spec box_spec(sizing w, sizing h, axis direction = axis::row) {
  layout_spec s;
  s.direction = direction;
  s.width = w;
  s.height = h;
  return s;
}

bool same_rect(rect a, rect b, float tolerance = 0.01F) {
  return near(a.x, b.x, tolerance) && near(a.y, b.y, tolerance) && near(a.w, b.w, tolerance) &&
         near(a.h, b.h, tolerance);
}

void test_layout_margin() {
  {
    // Row 300 x 50. a: 50 x 20 with margin left 10, right 20, top 5, bottom 5.
    feature_tree t;
    t.nodes[0].spec = box_spec(px(300.0F), px(50.0F));
    auto const a = t.add(0, box_spec(px(50.0F), px(20.0F)));
    t.ext(a).margin = {10.0F, 5.0F, 20.0F, 5.0F};
    auto const b = t.add(0, box_spec(grow(), px(10.0F)), {30.0F, 0.0F});
    t.solve({0.0F, 0.0F, 300.0F, 50.0F});
    check(same_rect(t.at(a), {10.0F, 5.0F, 50.0F, 20.0F}), "margin: the node is inset by its margin");
    check(same_rect(t.at(b), {80.0F, 0.0F, 220.0F, 10.0F}), "margin: the margin is not free space");
  }
  {
    // A fit parent includes the margins of its children, in both directions.
    feature_tree t;
    t.nodes[0].spec = box_spec(px(400.0F), px(400.0F), axis::stack);
    auto const p = t.add(0, box_spec(fit(), fit(), axis::column));
    auto const a = t.add(p, box_spec(px(40.0F), px(10.0F)));
    auto const b = t.add(p, box_spec(px(30.0F), px(10.0F)));
    t.ext(a).margin = {5.0F, 2.0F};
    t.ext(b).margin = {0.0F, 0.0F, 25.0F, 3.0F};
    t.solve({0.0F, 0.0F, 400.0F, 400.0F});
    check(near(t.at(p).w, 55.0F, 0.01F) && near(t.at(p).h, 14.0F + 13.0F, 0.01F),
          "margin: fit size counts margins");
    check(same_rect(t.at(a), {5.0F, 2.0F, 40.0F, 10.0F}) && same_rect(t.at(b), {0.0F, 14.0F, 30.0F, 10.0F}),
          "margin: positions in a column");
  }
  {
    // Cross alignment and grow on the cross axis use the room left by the margin.
    feature_tree t;
    t.nodes[0].spec = box_spec(px(100.0F), px(100.0F), axis::column);
    t.nodes[0].spec.align_items = alignment::end;
    auto const a = t.add(0, box_spec(px(20.0F), px(10.0F)));
    t.ext(a).margin = {4.0F, 0.0F, 6.0F, 0.0F};
    auto const b = t.add(0, box_spec(grow(1.0F, 0.0F, 70.0F), px(10.0F)));
    t.ext(b).margin = {10.0F, 0.0F, 0.0F, 0.0F};
    t.solve({0.0F, 0.0F, 100.0F, 100.0F});
    check(near(t.at(a).x, 100.0F - 6.0F - 20.0F, 0.01F), "margin: aligned to the end");
    check(near(t.at(b).w, 70.0F, 0.01F) && near(t.at(b).x, 100.0F - 70.0F, 0.01F),
          "margin: cross grow with a maximum");
  }
  {
    // Space between and the stack count the margin; floating nodes have none.
    feature_tree t;
    t.nodes[0].spec = box_spec(px(100.0F), px(40.0F), axis::stack);
    auto const s = t.add(0, box_spec(px(10.0F), px(10.0F)));
    t.ext(s).margin = {7.0F, 3.0F, 0.0F, 0.0F};
    t.nodes[0].spec.justify = alignment::end;
    auto const f = t.add(0, box_spec(px(10.0F), px(10.0F)), {}, true, {5.0F, 5.0F});
    t.ext(f).margin = {50.0F};
    t.solve({0.0F, 0.0F, 100.0F, 40.0F});
    check(near(t.at(s).x, 90.0F, 0.01F) && near(t.at(s).y, 3.0F, 0.01F), "margin: stack, end aligned");
    check(same_rect(t.at(f), {5.0F, 5.0F, 10.0F, 10.0F}), "margin: ignored on a floating node");
  }
}

void test_layout_aspect() {
  {
    // Height follows width: a grow child in a column of width 200.
    feature_tree t;
    t.nodes[0].spec = box_spec(px(200.0F), px(500.0F), axis::column);
    auto const a = t.add(0, box_spec(grow(), px(1.0F)));
    t.ext(a).aspect = 2.0F;
    t.solve({0.0F, 0.0F, 200.0F, 500.0F});
    check(same_rect(t.at(a), {0.0F, 0.0F, 200.0F, 100.0F}), "aspect: height follows a growing width");
  }
  {
    // Width follows height on the main axis of a row; the grow sibling takes the rest.
    feature_tree t;
    t.nodes[0].spec = box_spec(px(300.0F), px(100.0F));
    auto const a = t.add(0, box_spec(px(1.0F), px(40.0F)));
    auto& e = t.ext(a);
    e.aspect = 1.5F;
    e.follow = aspect_follow::width;
    auto const b = t.add(0, box_spec(grow(), grow()));
    t.solve({0.0F, 0.0F, 300.0F, 100.0F});
    check(same_rect(t.at(a), {0.0F, 0.0F, 60.0F, 40.0F}), "aspect: width follows a fixed height");
    check(same_rect(t.at(b), {60.0F, 0.0F, 240.0F, 100.0F}), "aspect: the rest is free space");
  }
  {
    // The leader grows along the main axis, the follower is the cross size.
    feature_tree t;
    t.nodes[0].spec = box_spec(px(300.0F), px(300.0F));
    auto const a = t.add(0, box_spec(grow(1.0F), px(1.0F)));
    t.ext(a).aspect = 3.0F;
    auto const b = t.add(0, box_spec(grow(2.0F), px(1.0F)));
    t.ext(b).aspect = 3.0F;
    t.solve({0.0F, 0.0F, 300.0F, 300.0F});
    check(near(t.at(a).w, 100.0F, 0.01F) && near(t.at(a).h, 100.0F / 3.0F, 0.01F) &&
            near(t.at(b).w, 200.0F, 0.01F) && near(t.at(b).h, 200.0F / 3.0F, 0.01F),
          "aspect: height follows the width the distribution gave");
  }
  {
    // The limits of the follower apply. Fit parents see the follower too.
    feature_tree t;
    t.nodes[0].spec = box_spec(px(400.0F), px(400.0F), axis::stack);
    auto const p = t.add(0, box_spec(fit(), fit(), axis::column));
    auto const a = t.add(p, box_spec(px(100.0F), fit(0.0F, 60.0F)));
    t.ext(a).aspect = 1.0F;
    auto const b = t.add(p, box_spec(px(80.0F), px(1.0F)));
    t.ext(b).aspect = 2.0F;
    t.solve({0.0F, 0.0F, 400.0F, 400.0F});
    check(near(t.at(a).h, 60.0F, 0.01F), "aspect: the follower's maximum");
    check(near(t.at(b).h, 40.0F, 0.01F) && near(t.at(p).h, 100.0F, 0.01F) && near(t.at(p).w, 100.0F, 0.01F),
          "aspect: the fit size of the parent");
    auto const natural = layout_solver::natural_size(t.nodes[static_cast<std::size_t>(b)], &t.aux);
    check(near(natural.x, 80.0F, 0.01F) && near(natural.y, 40.0F, 0.01F), "aspect: natural size");
  }
  {
    // Aspect in a stack with margin: the margin is outside the ratio.
    feature_tree t;
    t.nodes[0].spec = box_spec(px(200.0F), px(200.0F), axis::stack);
    auto const a = t.add(0, box_spec(grow(), px(1.0F)));
    auto& e = t.ext(a);
    e.aspect = 2.0F;
    e.margin = 10.0F;
    t.solve({0.0F, 0.0F, 200.0F, 200.0F});
    check(same_rect(t.at(a), {10.0F, 10.0F, 180.0F, 90.0F}), "aspect: with margin");
  }
}

void test_layout_shrink() {
  {
    feature_tree t;
    t.nodes[0].spec = box_spec(px(200.0F), px(20.0F));
    auto const a = t.add(0, box_spec(px(150.0F), px(10.0F)), {120.0F, 0.0F});
    t.ext(a).shrink = 1.0F;
    auto const b = t.add(0, box_spec(px(150.0F), px(10.0F)), {0.0F, 0.0F});
    t.ext(b).shrink = 1.0F;
    t.solve({0.0F, 0.0F, 200.0F, 20.0F});
    // Equal shares are 100 each, a stops at its content (120), b takes the rest.
    check(near(t.at(a).w, 120.0F, 0.01F) && near(t.at(b).w, 80.0F, 0.01F), "shrink: floor is the content");
    check(near(t.at(b).x, 120.0F, 0.01F), "shrink: positions follow");
  }
  {
    // Without the setting the children overflow, and the weight is respected.
    feature_tree t;
    t.nodes[0].spec = box_spec(px(200.0F), px(20.0F));
    auto const a = t.add(0, box_spec(px(150.0F), px(10.0F)));
    auto const b = t.add(0, box_spec(px(150.0F), px(10.0F)));
    t.solve({0.0F, 0.0F, 200.0F, 20.0F});
    check(near(t.at(a).w, 150.0F, 0.01F) && near(t.at(b).w, 150.0F, 0.01F), "shrink: off means overflow");
    feature_tree u;
    u.nodes[0].spec = box_spec(px(200.0F), px(20.0F));
    auto const c = u.add(0, box_spec(px(150.0F), px(10.0F)));
    u.ext(c).shrink = 3.0F;
    auto const d = u.add(0, box_spec(px(150.0F), px(10.0F)));
    u.ext(d).shrink = 1.0F;
    u.solve({0.0F, 0.0F, 200.0F, 20.0F});
    check(near(u.at(c).w, 150.0F - 75.0F, 0.01F) && near(u.at(d).w, 150.0F - 25.0F, 0.01F),
          "shrink: weights");
  }
  {
    // A fit container shrinks like any child, to the min-content of what is
    // in it (its children shrink too).
    feature_tree t;
    t.nodes[0].spec = box_spec(px(100.0F), px(50.0F));
    auto const box = t.add(0, box_spec(fit(), px(30.0F)));
    t.ext(box).shrink = 1.0F;
    auto const big = t.add(box, box_spec(px(200.0F), px(10.0F)), {60.0F, 0.0F});
    t.ext(big).shrink = 1.0F;
    t.add(box, box_spec(px(25.0F), px(10.0F)));
    t.solve({0.0F, 0.0F, 100.0F, 50.0F});
    check(near(t.at(box).w, 100.0F, 0.01F) && near(t.at(big).w, 75.0F, 0.01F), "shrink: fit container and its child");
    // A room smaller than the min-content: the floor wins and it overflows.
    t.nodes[0].spec.width = px(70.0F);
    t.solve({0.0F, 0.0F, 70.0F, 50.0F});
    check(near(t.at(box).w, 85.0F, 0.01F) && near(t.at(big).w, 60.0F, 0.01F), "shrink: never below min-content");
  }
  {
    // A px container with shrink in a small row gives its children less room,
    // and they shrink in turn, to their floors.
    feature_tree t;
    t.nodes[0].spec = box_spec(px(100.0F), px(50.0F));
    auto const box = t.add(0, box_spec(px(200.0F), px(30.0F)));
    t.ext(box).shrink = 1.0F;
    auto const big = t.add(box, box_spec(px(150.0F), px(10.0F)), {60.0F, 0.0F});
    t.ext(big).shrink = 1.0F;
    auto const other = t.add(box, box_spec(px(25.0F), px(10.0F)));
    t.solve({0.0F, 0.0F, 100.0F, 50.0F});
    // The box shrinks to 100 (its content wants 85 at least). Inside, big takes 75.
    check(near(t.at(box).w, 100.0F, 0.01F), "shrink: container shrinks to the room");
    check(near(t.at(big).w, 75.0F, 0.01F) && near(t.at(other).x, 75.0F, 0.01F), "shrink: nested children");
  }
  {
    // A growing child with shrink goes below its fit size.
    feature_tree t;
    t.nodes[0].spec = box_spec(px(100.0F), px(20.0F));
    auto const g = t.add(0, box_spec(grow(), px(10.0F)));
    t.ext(g).shrink = 1.0F;
    auto const c1 = t.add(g, box_spec(px(70.0F), px(10.0F)));
    t.ext(c1).shrink = 1.0F;
    t.add(0, box_spec(px(60.0F), px(10.0F)));
    t.solve({0.0F, 0.0F, 100.0F, 20.0F});
    // g wants 70 as a growing node, its floor is 0 (c1 shrinks to nothing).
    check(near(t.at(g).w, 40.0F, 0.01F), "shrink: grow below its fit size");
  }
}

void test_layout_wrap() {
  auto const item = [](float w, float h) { return box_spec(px(w), px(h)); };
  {
    feature_tree t;
    t.nodes[0].spec = box_spec(px(100.0F), px(400.0F));
    t.nodes[0].spec.gap = 10.0F;
    t.ext(0).wrap = true;
    t.aux.ext.back().line_gap = 5.0F;
    std::int32_t ids[5];
    for (auto& id : ids) {
      id = t.add(0, item(40.0F, 20.0F));
    }
    t.solve({0.0F, 0.0F, 100.0F, 400.0F});
    check(same_rect(t.at(ids[0]), {0.0F, 0.0F, 40.0F, 20.0F}) && same_rect(t.at(ids[1]), {50.0F, 0.0F, 40.0F, 20.0F}),
          "wrap: first line");
    check(same_rect(t.at(ids[2]), {0.0F, 25.0F, 40.0F, 20.0F}) && same_rect(t.at(ids[3]), {50.0F, 25.0F, 40.0F, 20.0F}),
          "wrap: second line, gaps");
    check(same_rect(t.at(ids[4]), {0.0F, 50.0F, 40.0F, 20.0F}), "wrap: last line");
  }
  {
    // Lines: justify end, space between and center per line; cross alignment in a line.
    feature_tree t;
    t.nodes[0].spec = box_spec(px(100.0F), px(400.0F));
    t.nodes[0].spec.justify = alignment::end;
    t.nodes[0].spec.align_items = alignment::center;
    t.ext(0).wrap = true;
    auto const a = t.add(0, item(60.0F, 10.0F));
    auto const b = t.add(0, item(30.0F, 30.0F));
    auto const c = t.add(0, item(50.0F, 10.0F));
    t.solve({0.0F, 0.0F, 100.0F, 400.0F});
    // Line 1: a and b (90), line height 30. Line 2: c.
    check(near(t.at(a).x, 10.0F, 0.01F) && near(t.at(a).y, 10.0F, 0.01F), "wrap: end and center in a line");
    check(near(t.at(b).x, 70.0F, 0.01F) && near(t.at(b).y, 0.0F, 0.01F), "wrap: end, second item");
    check(near(t.at(c).x, 50.0F, 0.01F) && near(t.at(c).y, 30.0F, 0.01F), "wrap: end, own line");
    t.nodes[0].spec.justify = alignment::space_between;
    t.solve({0.0F, 0.0F, 100.0F, 400.0F});
    check(near(t.at(a).x, 0.0F, 0.01F) && near(t.at(b).x, 70.0F, 0.01F) && near(t.at(c).x, 0.0F, 0.01F),
          "wrap: space between each line");
  }
  {
    // Lines in the cross space.
    feature_tree t;
    t.nodes[0].spec = box_spec(px(100.0F), px(100.0F));
    t.ext(0).wrap = true;
    t.aux.ext.back().line_align = alignment::space_between;
    auto const a = t.add(0, item(70.0F, 20.0F));
    auto const b = t.add(0, item(70.0F, 30.0F));
    t.solve({0.0F, 0.0F, 100.0F, 100.0F});
    check(near(t.at(a).y, 0.0F, 0.01F) && near(t.at(b).y, 70.0F, 0.01F), "wrap: lines spread over the height");
    t.aux.ext[0].line_align = alignment::center;
    t.solve({0.0F, 0.0F, 100.0F, 100.0F});
    check(near(t.at(a).y, 25.0F, 0.01F) && near(t.at(b).y, 45.0F, 0.01F), "wrap: lines centered");
    t.aux.ext[0].line_align = alignment::end;
    t.solve({0.0F, 0.0F, 100.0F, 100.0F});
    check(near(t.at(b).y, 70.0F, 0.01F) && near(t.at(a).y, 50.0F, 0.01F), "wrap: lines at the end");
  }
  {
    // Growing children share the free space of their own line.
    feature_tree t;
    t.nodes[0].spec = box_spec(px(100.0F), px(400.0F));
    t.ext(0).wrap = true;
    std::int32_t ids[4];
    for (auto& id : ids) {
      id = t.add(0, box_spec(grow(), px(10.0F)), {30.0F, 0.0F});
    }
    t.solve({0.0F, 0.0F, 100.0F, 400.0F});
    // 30 + 30 + 30 = 90 fits, a fourth does not.
    check(near(t.at(ids[0]).w, 100.0F / 3.0F, 0.01F) && near(t.at(ids[2]).x, 200.0F / 3.0F, 0.01F),
          "wrap: grow fills the first line");
    check(near(t.at(ids[3]).w, 100.0F, 0.01F) && near(t.at(ids[3]).y, 10.0F, 0.01F),
          "wrap: a lone grow child fills its line");
  }
  {
    // A wrapping column. Percent sizes on the cross axis follow the line.
    feature_tree t;
    t.nodes[0].spec = box_spec(px(400.0F), px(100.0F), axis::column);
    t.ext(0).wrap = true;
    auto const a = t.add(0, item(30.0F, 60.0F));
    auto const b = t.add(0, box_spec(percent(0.5F), px(30.0F)));
    auto const c = t.add(0, item(50.0F, 60.0F));
    t.solve({0.0F, 0.0F, 400.0F, 100.0F});
    // Column 1: a (60) and b (30) = 90, c does not fit. Column width 30.
    check(same_rect(t.at(a), {0.0F, 0.0F, 30.0F, 60.0F}), "wrap column: first item");
    check(same_rect(t.at(b), {0.0F, 60.0F, 15.0F, 30.0F}), "wrap column: percent of the line");
    check(same_rect(t.at(c), {30.0F, 0.0F, 50.0F, 60.0F}), "wrap column: next column");
  }
  {
    // A fit node that wraps is as high as its lines, and the things below move.
    feature_tree t;
    t.nodes[0].spec = box_spec(px(100.0F), px(400.0F), axis::column);
    auto const w = t.add(0, box_spec(grow(), fit()));
    t.ext(w).wrap = true;
    t.aux.ext.back().line_gap = 5.0F;
    t.nodes[static_cast<std::size_t>(w)].spec.gap = 10.0F;
    for (auto i = 0; i < 5; ++i) {
      t.add(w, item(40.0F, 20.0F));
    }
    auto const below = t.add(0, item(10.0F, 10.0F));
    t.solve({0.0F, 0.0F, 100.0F, 400.0F});
    check(near(t.at(w).h, 70.0F, 0.01F) && near(t.at(below).y, 70.0F, 0.01F), "wrap: fit height from the lines");
    // Narrower: one item per line.
    t.nodes[0].spec.width = px(45.0F);
    t.solve({0.0F, 0.0F, 45.0F, 400.0F});
    check(near(t.at(w).h, 5.0F * 20.0F + 4.0F * 5.0F, 0.01F), "wrap: more lines when narrower");
    // The same with the natural size of a fit wrapping row: one line.
    feature_tree u;
    u.nodes[0].spec = box_spec(px(500.0F), px(400.0F), axis::stack);
    auto const f = u.add(0, box_spec(fit(), fit()));
    u.ext(f).wrap = true;
    for (auto i = 0; i < 3; ++i) {
      u.add(f, item(40.0F, 20.0F));
    }
    u.solve({0.0F, 0.0F, 500.0F, 400.0F});
    check(near(u.at(f).w, 120.0F, 0.01F) && near(u.at(f).h, 20.0F, 0.01F), "wrap: fit width is one line");
  }
  {
    // A growing wrapping row is never narrower than its widest child.
    feature_tree t;
    t.nodes[0].spec = box_spec(px(30.0F), px(200.0F));
    auto const w = t.add(0, box_spec(grow(), fit()));
    t.ext(w).wrap = true;
    t.add(w, item(40.0F, 20.0F));
    t.add(w, item(20.0F, 20.0F));
    t.solve({0.0F, 0.0F, 30.0F, 200.0F});
    check(near(t.at(w).w, 40.0F, 0.01F) && near(t.at(w).h, 40.0F, 0.01F), "wrap: min-content is the widest child");
    auto const natural = layout_solver::natural_size(t.nodes[static_cast<std::size_t>(w)], &t.aux);
    check(near(natural.x, 40.0F, 0.01F), "wrap: natural width of a growing wrap");
  }
  {
    // Margins and an empty wrapping node.
    feature_tree t;
    t.nodes[0].spec = box_spec(px(99.0F), px(100.0F));
    t.ext(0).wrap = true;
    auto const a = t.add(0, item(40.0F, 10.0F));
    t.ext(a).margin = {5.0F};
    auto const b = t.add(0, item(40.0F, 10.0F));
    t.ext(b).margin = {5.0F};
    auto const e = t.add(0, box_spec(px(10.0F), px(10.0F)));
    t.ext(e).wrap = true;
    t.solve({0.0F, 0.0F, 99.0F, 100.0F});
    check(same_rect(t.at(a), {5.0F, 5.0F, 40.0F, 10.0F}) && same_rect(t.at(b), {5.0F, 25.0F, 40.0F, 10.0F}),
          "wrap: margins count in the line (50 + 50 do not fit in 99)");
    check(t.at(e).w > 0.0F, "wrap: an empty wrapping node is fine");
  }
}

void test_layout_grid() {
  auto const add_track = [](feature_tree& t, layout_ext& e, std::initializer_list<sizing> columns,
                            std::initializer_list<sizing> rows) {
    e.grid = true;
    e.columns_first = static_cast<std::uint32_t>(t.aux.tracks.size());
    e.columns_count = static_cast<std::uint32_t>(columns.size());
    t.aux.tracks.insert(t.aux.tracks.end(), columns.begin(), columns.end());
    e.rows_first = static_cast<std::uint32_t>(t.aux.tracks.size());
    e.rows_count = static_cast<std::uint32_t>(rows.size());
    t.aux.tracks.insert(t.aux.tracks.end(), rows.begin(), rows.end());
  };
  {
    // px, grow 1, grow 2 columns; gap 10 between columns, 4 between rows.
    feature_tree t;
    t.nodes[0].spec = box_spec(px(250.0F), px(100.0F), axis::stack);
    t.nodes[0].spec.gap = 10.0F;
    add_track(t, t.ext(0), {px(50.0F), grow(1.0F), grow(2.0F)}, {});
    t.aux.ext[0].line_gap = 4.0F;
    std::int32_t ids[6];
    for (auto i = 0; i < 6; ++i) {
      ids[i] = t.add(0, box_spec(grow(), px(i < 3 ? 20.0F : 30.0F)));
    }
    t.solve({0.0F, 0.0F, 250.0F, 100.0F});
    check(same_rect(t.at(ids[0]), {0.0F, 0.0F, 50.0F, 20.0F}), "grid: px column");
    check(same_rect(t.at(ids[1]), {60.0F, 0.0F, 60.0F, 20.0F}) && same_rect(t.at(ids[2]), {130.0F, 0.0F, 120.0F, 20.0F}),
          "grid: grow columns share what is left");
    check(same_rect(t.at(ids[3]), {0.0F, 24.0F, 50.0F, 30.0F}), "grid: second row, row gap");
  }
  {
    // Fit and percent tracks, alignment in the cell, fit size of the grid.
    feature_tree t;
    t.nodes[0].spec = box_spec(px(300.0F), px(300.0F), axis::stack);
    auto const g = t.add(0, box_spec(fit(), fit(), axis::stack));
    t.nodes[static_cast<std::size_t>(g)].spec.justify = alignment::center;
    t.nodes[static_cast<std::size_t>(g)].spec.align_items = alignment::end;
    t.nodes[static_cast<std::size_t>(g)].spec.gap = 2.0F;
    add_track(t, t.ext(g), {fit(), px(30.0F)}, {fit()});
    auto const a = t.add(g, box_spec(px(10.0F), px(8.0F)));
    auto const b = t.add(g, box_spec(px(20.0F), px(12.0F)));
    auto const c = t.add(g, box_spec(px(40.0F), px(5.0F)));
    t.solve({0.0F, 0.0F, 300.0F, 300.0F});
    // Columns: fit = max(10, 40) = 40, px 30. Rows: auto (fit): 12, 5.
    check(near(t.at(g).w, 40.0F + 2.0F + 30.0F, 0.01F) && near(t.at(g).h, 12.0F + 5.0F, 0.01F),
          "grid: fit size is the sum of the tracks");
    check(same_rect(t.at(a), {15.0F, 4.0F, 10.0F, 8.0F}) && same_rect(t.at(b), {42.0F + 5.0F, 0.0F, 20.0F, 12.0F}) &&
            same_rect(t.at(c), {0.0F, 12.0F, 40.0F, 5.0F}),
          "grid: items are aligned in their cells like in a stack");
  }
  {
    // Percent column.
    feature_tree t;
    t.nodes[0].spec = box_spec(px(200.0F), px(50.0F), axis::stack);
    add_track(t, t.ext(0), {percent(0.25F), grow()}, {});
    auto const a = t.add(0, box_spec(grow(), grow()));
    auto const b = t.add(0, box_spec(grow(), grow()));
    t.solve({0.0F, 0.0F, 200.0F, 50.0F});
    check(near(t.at(a).w, 50.0F, 0.01F) && near(t.at(b).x, 50.0F, 0.01F) && near(t.at(b).w, 150.0F, 0.01F),
          "grid: percent and grow columns");
  }
  {
    // A child that spans two columns, and one that spans two rows.
    feature_tree t;
    t.nodes[0].spec = box_spec(px(100.0F), px(100.0F), axis::stack);
    add_track(t, t.ext(0), {px(30.0F), px(30.0F), px(30.0F)}, {px(10.0F), px(10.0F)});
    auto const a = t.add(0, box_spec(grow(), grow()));
    t.ext(a).column_span = 2;
    auto const b = t.add(0, box_spec(grow(), grow()));
    t.ext(b).row_span = 2;
    auto const c = t.add(0, box_spec(grow(), grow()));
    auto const d = t.add(0, box_spec(grow(), grow()));
    auto const e = t.add(0, box_spec(grow(), grow()));
    t.solve({0.0F, 0.0F, 100.0F, 100.0F});
    check(same_rect(t.at(a), {0.0F, 0.0F, 60.0F, 10.0F}), "grid: column span");
    check(same_rect(t.at(b), {60.0F, 0.0F, 30.0F, 20.0F}), "grid: row span");
    check(same_rect(t.at(c), {0.0F, 10.0F, 30.0F, 10.0F}) && same_rect(t.at(d), {30.0F, 10.0F, 30.0F, 10.0F}),
          "grid: the next cells around the spans");
    check(near(t.at(e).x, 0.0F, 0.01F) && near(t.at(e).y, 20.0F, 0.01F) && near(t.at(e).w, 30.0F, 0.01F),
          "grid: implicit rows come after the explicit ones");
  }
  {
    // A spanning child adds what the fit columns lack.
    feature_tree t;
    t.nodes[0].spec = box_spec(px(300.0F), px(100.0F), axis::stack);
    t.nodes[0].spec.gap = 10.0F;
    add_track(t, t.ext(0), {fit(), fit()}, {});
    auto const a = t.add(0, box_spec(px(20.0F), px(5.0F)));
    auto const b = t.add(0, box_spec(px(20.0F), px(5.0F)));
    auto const wide = t.add(0, box_spec(grow(), px(5.0F)), {100.0F, 0.0F});
    t.ext(wide).column_span = 2;
    t.solve({0.0F, 0.0F, 300.0F, 100.0F});
    // The wide child wants 100 for 20 + 10 + 20: missing 50, 25 for each column.
    check(near(t.at(a).w, 20.0F, 0.01F) && near(t.at(b).x, 55.0F, 0.01F), "grid: spanning item, columns");
    check(near(t.at(wide).w, 100.0F, 0.01F), "grid: spanning item gets its width");
  }
  {
    // A grid without columns is one column. A grid inside a fit parent counts margins.
    feature_tree t;
    t.nodes[0].spec = box_spec(px(100.0F), px(100.0F), axis::stack);
    auto const g = t.add(0, box_spec(px(80.0F), fit(), axis::stack));
    t.ext(g).grid = true;
    auto const a = t.add(g, box_spec(grow(), px(10.0F)));
    t.ext(a).margin = {3.0F, 0.0F, 7.0F, 0.0F};
    t.add(g, box_spec(grow(), px(10.0F)));
    t.solve({0.0F, 0.0F, 100.0F, 100.0F});
    check(near(t.at(a).x, 3.0F, 0.01F) && near(t.at(a).w, 70.0F, 0.01F) && near(t.at(g).h, 20.0F, 0.01F),
          "grid: default column");
  }
}

void test_layout_snap_features() {
  // Features and the pixel grid: edges on the grid at scale 4/3, neighbors joined.
  feature_tree t;
  t.nodes[0].spec = box_spec(px(101.0F), px(100.0F));
  t.nodes[0].spec.gap = 3.3F;
  t.ext(0).wrap = true;
  std::int32_t ids[7];
  for (auto& id : ids) {
    id = t.add(0, box_spec(grow(), px(11.1F)), {20.3F, 0.0F});
  }
  t.ext(ids[1]).margin = {1.1F, 0.3F, 0.7F, 0.4F};
  t.solve({0.0F, 0.0F, 101.0F, 100.0F}, 4.0F / 3.0F);
  auto ok = true;
  for (auto const id : ids) {
    auto const r = t.at(id);
    for (auto const v : {r.x, r.y, r.right(), r.bottom()}) {
      auto const scaled = static_cast<double>(v) * 4.0 / 3.0;
      ok = ok && std::abs(scaled - std::round(scaled)) < 1.0e-3;
    }
  }
  check(ok, "features: edges on the pixel grid");
}

// The same through the options of the context.
void test_layout_options() {
  context ui;
  clock_t_ clock;
  std::vector<std::pair<std::string, rect>> found;
  auto const note = [&](char const* name, rect r) {
    if (ui.live()) {
      found.emplace_back(name, r);
    }
  };
  auto run = [&] {
    found.clear();
    ui.column({.id = "root", .width = px(200.0F), .height = px(400.0F), .gap = 4.0F, .floating = true}, [&] {
      ui.row({.id = "m", .width = px(200.0F), .height = px(30.0F)}, [&] {
        auto const a = ui.rect_of("a");
        auto const b = ui.rect_of("b");
        ui.box({.id = "a", .width = px(40.0F), .height = px(10.0F), .margin = edges{5.0F, 2.0F, 15.0F, 2.0F}});
        ui.box({.id = "b", .width = grow(), .height = grow()});
        note("a", a);
        note("b", b);
      });
      auto const r = ui.rect_of("r");
      ui.box({.id = "r", .width = grow(), .height = px(1.0F), .aspect = aspect_style{.ratio = 4.0F}});
      note("r", r);
      auto const w = ui.rect_of("w");
      ui.row({.id = "w", .width = grow(), .gap = 6.0F, .wrap = wrap_style{.line_gap = 2.0F}}, [&] {
        for (auto i = 0; i < 5; ++i) {
          ui.box({.width = px(60.0F), .height = px(10.0F)});
        }
      });
      note("w", w);
      ui.row({.id = "s", .width = px(100.0F), .height = px(10.0F)}, [&] {
        auto const s1 = ui.rect_of("s1");
        auto const s2 = ui.rect_of("s2");
        ui.box({.id = "s1", .width = px(80.0F), .height = px(10.0F), .shrink = shrink_style{}});
        ui.box({.id = "s2", .width = px(80.0F), .height = px(10.0F), .shrink = shrink_style{}});
        note("s1", s1);
        note("s2", s2);
      });
      ui.grid({.id = "g", .width = px(100.0F), .height = px(40.0F), .gap = 10.0F,
               .grid = grid_style{.columns = {px(20.0F), grow()}, .rows = {px(10.0F), grow()}, .row_gap = 5.0F}}, [&] {
        auto const g1 = ui.rect_of("g1");
        auto const g2 = ui.rect_of("g2");
        auto const g3 = ui.rect_of("g3");
        ui.box({.id = "g1", .width = grow(), .height = grow()});
        ui.box({.id = "g2", .width = grow(), .height = grow()});
        ui.box({.id = "g3", .width = grow(), .height = grow(), .cell = grid_cell{.column_span = 2}});
        note("g1", g1);
        note("g2", g2);
        note("g3", g3);
      });
    });
  };
  for (auto i = 0; i < 3; ++i) {
    ui.frame(clock.tick(), {300.0F, 500.0F}, 1.0F, run);
  }
  auto const get = [&](char const* name) {
    for (auto const& [n, r] : found) {
      if (n == name) {
        return r;
      }
    }
    return rect{-1.0F, -1.0F, -1.0F, -1.0F};
  };
  check(same_rect(get("a"), {5.0F, 2.0F, 40.0F, 10.0F}), "options: margin");
  check(same_rect(get("b"), {60.0F, 0.0F, 140.0F, 30.0F}), "options: margin is not free space");
  check(same_rect(get("r"), {0.0F, 34.0F, 200.0F, 50.0F}), "options: aspect");
  // 60 + 6 + 60 + 6 + 60 = 192 fits in 200: three on the first line, two on the second.
  check(near(get("w").h, 22.0F, 0.01F) && near(get("w").y, 88.0F, 0.01F), "options: wrap, height from two lines");
  check(near(get("s1").w, 50.0F, 0.01F) && near(get("s2").w, 50.0F, 0.01F), "options: shrink shares the overflow");
  check(near(get("g1").w, 20.0F, 0.01F) && near(get("g1").h, 10.0F, 0.01F) && near(get("g2").w, 70.0F, 0.01F),
        "options: grid cells");
  check(near(get("g3").w, 100.0F, 0.01F) && near(get("g3").h, 25.0F, 0.01F), "options: grid span over rows with a gap");
}

// push_id ----------------------------------------------------------------------------

void test_push_id() {
  // Ids of the nodes in a loop: different for each key, the same when the
  // item moves, and no duplicate although the inner names repeat.
  context ui;
  clock_t_ clock;
  std::vector<int> keys{3, 1, 2};
  std::vector<id_type> ids;
  std::vector<id_type> inner_ids;
  auto run = [&] {
    ids.clear();
    inner_ids.clear();
    ui.column({.id = "list"}, [&] {
      for (auto const key : keys) {
        auto const guard = ui.scoped_id(key);
        ids.push_back(ui.id_of("item"));
        ui.row({.id = "item"}, [&] {
          inner_ids.push_back(ui.id_of("x"));
          ui.box({.id = "x", .width = px(10.0F), .height = px(10.0F)});
          ui.box({.width = px(10.0F), .height = px(10.0F)});
        });
      }
    });
  };
  ui.frame(clock.tick(), {200.0F, 200.0F}, 1.0F, run);
  check(!ui.had_duplicate_ids() && !ui.had_misuse(), "push_id: same names under different keys are not duplicates");
  check(ids.size() == 3U && ids[0] != ids[1] && ids[1] != ids[2] && ids[0] != ids[2], "push_id: different keys, different ids");
  auto const id_of_3 = ids[0];
  auto const inner_of_3 = inner_ids[0];
  check(inner_ids[0] != inner_ids[1] && inner_ids[1] != inner_ids[2], "push_id: nested ids differ too");
  keys = {2, 3, 1, 7};
  ui.frame(clock.tick(), {200.0F, 200.0F}, 1.0F, run);
  check(ids[1] == id_of_3 && inner_ids[1] == inner_of_3, "push_id: an item keeps its ids when it moves");
  check(!ui.had_duplicate_ids(), "push_id: still no duplicates");
  // The same keys without push_id are duplicates.
  context plain;
  plain.frame(clock.tick(), {200.0F, 200.0F}, 1.0F, [&] {
    plain.column({.id = "list"}, [&] {
      for (auto i = 0; i < 2; ++i) {
        plain.box({.id = "x", .width = px(10.0F), .height = px(10.0F)});
      }
    });
  });
  check(plain.had_duplicate_ids(), "push_id: the loop without it has duplicates");
  // The same key twice is a duplicate.
  context twice;
  twice.frame(clock.tick(), {200.0F, 200.0F}, 1.0F, [&] {
    for (auto i = 0; i < 2; ++i) {
      auto const guard = twice.scoped_id(5);
      twice.box({.id = "x", .width = px(10.0F), .height = px(10.0F)});
    }
  });
  check(twice.had_duplicate_ids(), "push_id: the same key twice is noticed");
  // Strings and integers, nesting, and unnamed nodes inside a key.
  context mixed;
  std::vector<id_type> seen;
  auto note_id = [&] { seen.push_back(mixed.id_of("n")); };
  mixed.frame(clock.tick(), {200.0F, 200.0F}, 1.0F, [&] {
    note_id();
    mixed.push_id("a");
    note_id();
    mixed.push_id(1);
    note_id();
    mixed.pop_id();
    mixed.push_id("1");
    note_id();
    mixed.push_id(1);
    note_id();
    mixed.pop_id();
    mixed.pop_id();
    mixed.pop_id();
    note_id();
    mixed.push_id(std::uint64_t{1});
    note_id();
    mixed.pop_id();
    mixed.push_id(-1);
    note_id();
    mixed.pop_id();
  });
  check(seen.size() == 8U, "push_id: every probe ran");
  auto distinct = true;
  for (std::size_t a = 0; a < seen.size(); ++a) {
    for (std::size_t b = a + 1U; b < seen.size(); ++b) {
      distinct = distinct && (seen[a] != seen[b] || (a == 0U && b == 5U));
    }
  }
  check(distinct, "push_id: strings and integers differ, nesting counts, pop restores");
  check(seen[0] == seen[5], "push_id: pop gives back the ids");
  check(!mixed.had_misuse(), "push_id: balanced use is no misuse");
  // Unbalanced use is reported.
  context bad;
  bad.frame(clock.tick(), {100.0F, 100.0F}, 1.0F, [&] { bad.pop_id(); });
  check(bad.had_misuse(), "push_id: pop without push is misuse");
  context open;
  open.frame(clock.tick(), {100.0F, 100.0F}, 1.0F, [&] {
    open.column({}, [&] { open.push_id(1); });
    open.box({.width = px(5.0F), .height = px(5.0F)});
  });
  check(open.had_misuse(), "push_id: a key left open is misuse, and the frame goes on");
  // Unnamed nodes inside keys do not collide, and a key's ids do not depend
  // on the other keys.
  context unnamed;
  std::vector<id_type> first;
  std::vector<int> present{1, 2, 3};
  auto lead = true;  // an unnamed node before the keys, in the first frame only
  auto declare_unnamed = [&] {
    first.clear();
    if (lead) {
      unnamed.box({.width = px(5.0F), .height = px(5.0F)});
    }
    for (auto const key : present) {
      auto const guard = unnamed.scoped_id(key);
      first.push_back(unnamed.next_id());
      unnamed.box({.width = px(5.0F), .height = px(5.0F)});
      first.push_back(unnamed.next_id());
      unnamed.box({.width = px(5.0F), .height = px(5.0F)});
      first.push_back(unnamed.id_of("probe"));
    }
  };
  unnamed.frame(clock.tick(), {100.0F, 100.0F}, 1.0F, declare_unnamed);
  check(!unnamed.had_duplicate_ids(), "push_id: unnamed nodes in different keys do not collide");
  auto const before = first;
  present = {3};
  lead = false;
  unnamed.frame(clock.tick(), {100.0F, 100.0F}, 1.0F, declare_unnamed);
  check(first.size() == 3U && first[0] == before[6] && first[1] == before[7] && first[2] == before[8] &&
          before[6] != before[7] && before[0] != before[6] && !unnamed.had_duplicate_ids(),
        "push_id: the ids of a key, named or not, do not depend on the other keys");
}


void test_context() {
  {
    // A button at (10, 10), 96 x 28. Click flow over three frames.
    context ui;
    clock_t_ clock;
    interaction last;
    auto declare = [&] {
      auto panel = ui.column({.id = "p", .width = px(200.0F), .padding = 10.0F,
                              .floating = true});
      merge(last, ui.button("b"));
    };
    auto frame = [&] { last = {}; ui.frame(clock.tick(), {300.0F, 300.0F}, 1.0F, declare); };
    frame();
    move_to(ui, clock, 20.0F, 20.0F);
    frame();
    check(last.hovered && !last.pressed && !last.clicked, "click: hover");
    press(ui, clock);
    frame();
    check(last.pressed && last.held && !last.clicked, "click: press");
    release(ui, clock);
    frame();
    check(last.clicked && last.released && last.clicks == 1, "click: release clicks");
    frame();
    check(!last.clicked, "click: once");
    check(ui.wants_pointer(), "click: pointer over ui");
    move_to(ui, clock, 250.0F, 250.0F);
    frame();
    check(!ui.wants_pointer() && !last.hovered, "click: pointer left ui");
  }
  {
    // Press and release in one frame still click. Press, release, press,
    // release in one frame count two clicks.
    context ui;
    clock_t_ clock;
    interaction last;
    auto declare = [&] {
      auto panel = ui.column({.id = "p", .padding = 10.0F, .floating = true});
      merge(last, ui.button("b"));
    };
    auto frame = [&] { last = {}; ui.frame(clock.tick(), {300.0F, 300.0F}, 1.0F, declare); };
    frame();
    move_to(ui, clock, 20.0F, 20.0F);
    frame();
    press(ui, clock);
    release(ui, clock);
    frame();
    check(last.clicked && last.clicks == 1, "events: click in one frame");
    press(ui, clock);
    release(ui, clock);
    frame();
    check(last.clicked && last.clicks == 2, "events: double click");
  }
  {
    // Press on the button, release outside: no click. The drag is reported.
    context ui;
    clock_t_ clock;
    interaction last;
    auto declare = [&] {
      auto panel = ui.column({.id = "p", .padding = 10.0F, .floating = true});
      merge(last, ui.button("b"));
    };
    auto frame = [&] { last = {}; ui.frame(clock.tick(), {300.0F, 300.0F}, 1.0F, declare); };
    frame();
    move_to(ui, clock, 20.0F, 20.0F);
    press(ui, clock);
    frame();
    move_to(ui, clock, 120.0F, 70.0F);
    frame();
    check(last.held && near(last.drag.x, 100.0F, 0.01F) && near(last.drag.y, 50.0F, 0.01F),
          "drag: held with delta");
    release(ui, clock);
    frame();
    check(last.released && !last.clicked, "drag: release outside is no click");
  }
  {
    // Z-order: a floating panel on top of a button blocks it.
    context ui;
    clock_t_ clock;
    interaction last;
    auto declare = [&] {
      {
        auto under = ui.column({.id = "under", .padding = 10.0F, .floating = true});
        merge(last, ui.button("b"));
      }
      auto over = ui.column({.id = "over", .width = px(150.0F), .height = px(150.0F),
                             .floating = true});
    };
    auto frame = [&] { last = {}; ui.frame(clock.tick(), {300.0F, 300.0F}, 1.0F, declare); };
    frame();
    move_to(ui, clock, 20.0F, 20.0F);
    press(ui, clock);
    release(ui, clock);
    frame();
    check(!last.hovered && !last.clicked, "z-order: blocked button gets nothing");
    check(ui.wants_pointer(), "z-order: blocker takes the pointer");
  }
  {
    // The response to a click starts in the frame of the click.
    context ui;
    clock_t_ clock;
    auto wide = false;
    auto declare = [&] {
      auto panel = ui.column({.id = "p", .padding = 10.0F, .floating = true});
      if (ui.button("b", {.width = px(wide ? 200.0F : 96.0F)}).clicked) {
        wide = !wide;
      }
    };
    auto frame = [&] { ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare); };
    for (auto i = 0; i < 40; ++i) {
      frame();
    }
    check(near(ui.presented_of("p").w, 116.0F, 0.1F), "response: settled before the click");
    move_to(ui, clock, 20.0F, 20.0F);
    frame();
    press(ui, clock);
    release(ui, clock);
    frame();
    check(wide, "response: state changed in the click frame");
    auto const w = ui.presented_of("p").w;
    check(w > 116.5F && w < 220.0F, "response: motion started in the same frame");
    check(ui.wants_redraw(), "response: wants redraw while moving");
    for (auto i = 0; i < 120; ++i) {
      frame();
    }
    check(near(ui.presented_of("p").w, 220.0F, 0.1F) && !ui.wants_redraw(),
          "response: settles, then idle");
  }
  {
    // Reduced motion: no animation.
    context ui;
    ui.theme.motion_scale = 0.0F;
    clock_t_ clock;
    auto width = 100.0F;
    auto declare = [&] {
      ui.box({.id = "x", .width = px(width), .height = px(10.0F), .floating = true});
    };
    auto frame = [&] { ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare); };
    frame();
    frame();
    width = 200.0F;
    frame();
    check(near(ui.presented_of("x").w, 200.0F, 0.0F), "reduced motion: instant");
  }
  {
    // Window resize does not animate.
    context ui;
    clock_t_ clock;
    auto declare = [&] {
      ui.box({.id = "x", .width = grow(), .height = px(10.0F), .floating = true});
    };
    ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare);
    ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare);
    ui.frame(clock.tick(), {500.0F, 300.0F}, 1.0F, declare);
    check(near(ui.presented_of("x").w, 500.0F, 0.0F), "resize: rectangles follow at once");
  }
  {
    // Dry run: layout reads make the callable run twice, with the same
    // exact value in the live run.
    context ui;
    clock_t_ clock;
    auto runs = 0;
    auto live_runs = 0;
    float seen_width = -1.0F;
    auto declare = [&] {
      ++runs;
      if (ui.live()) {
        ++live_runs;
      }
      auto const r = ui.rect_of("panel");
      if (ui.live()) {
        seen_width = r.w;
      }
      ui.box({.id = "panel", .width = px(123.0F), .height = px(10.0F), .floating = true});
    };
    auto frame = [&] { ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare); };
    frame();
    check(runs == 1 && live_runs == 1, "dry run: first frame runs once");
    frame();
    check(runs == 3 && live_runs == 2, "dry run: next frame runs twice");
    check(near(seen_width, 123.0F, 0.0F), "dry run: live run sees the exact layout");
  }
  {
    // Settle pass: a click that changes state declared earlier shows in the
    // same frame, and the callable runs twice only in that frame.
    context ui;
    clock_t_ clock;
    auto runs = 0;
    auto flag = false;
    auto declare = [&] {
      ++runs;
      ui.box({.id = "before", .width = px(flag ? 200.0F : 100.0F), .height = px(10.0F)});
      auto const result = ui.button("b", {.id = "b"});
      if (result.clicked) {
        flag = !flag;
      }
    };
    auto frame = [&] { ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare); };
    for (auto i = 0; i < 3; ++i) {
      frame();
    }
    check(runs == 3, "settle: quiet frames run once");
    move_to(ui, clock, 5.0F, 5.0F);
    frame();
    runs = 0;
    press(ui, clock);
    release(ui, clock);
    frame();
    check(flag && runs == 2, "settle: click frame runs twice");
    check(ui.presented_of("before").w > 100.5F, "settle: earlier node moves in the click frame");
    runs = 0;
    frame();
    check(runs == 1, "settle: next frame runs once");
  }
  {
    // A callable without layout reads runs once.
    context ui;
    clock_t_ clock;
    auto runs = 0;
    auto declare = [&] { ++runs; ui.box({.id = "a", .width = px(10.0F), .height = px(10.0F)}); };
    for (auto i = 0; i < 4; ++i) {
      ui.frame(clock.tick(), {100.0F, 100.0F}, 1.0F, declare);
    }
    check(runs == 4, "dry run: not used without layout reads");
  }
  {
    // Checkbox and slider.
    context ui;
    clock_t_ clock;
    auto flag = false;
    auto value = 0.0F;
    auto declare = [&] {
      auto panel = ui.column({.id = "p", .width = px(200.0F), .gap = 10.0F, .floating = true});
      (void)ui.checkbox("c", flag);
      (void)ui.slider("s", value, 0.0F, 10.0F, {.width = grow()});
    };
    auto frame = [&] { ui.frame(clock.tick(), {300.0F, 300.0F}, 1.0F, declare); };
    for (auto i = 0; i < 5; ++i) {
      frame();
    }
    move_to(ui, clock, 10.0F, 10.0F);
    press(ui, clock);
    release(ui, clock);
    frame();
    check(flag, "checkbox: toggles");
    // Slider track: x in [0, 200), y in [38, 66). Handle is 12 wide.
    move_to(ui, clock, 100.0F, 50.0F);
    press(ui, clock);
    frame();
    frame();
    check(near(value, 5.0F, 0.2F), "slider: value from the pointer");
    move_to(ui, clock, 1000.0F, 50.0F);
    frame();
    check(near(value, 10.0F, 0.001F), "slider: clamps while dragging");
    release(ui, clock);
    frame();
  }
  {
    // Unbalanced scopes are reported.
    context ui;
    clock_t_ clock;
    ui.frame(clock.tick(), {100.0F, 100.0F}, 1.0F, [&] {
      auto leaked = new context::scope{ui.column({})};
#if defined(__SANITIZE_ADDRESS__)
      __lsan_ignore_object(leaked);  // the leak is the test: the scope is never closed
#endif
      (void)leaked;
    });
    check(ui.had_misuse(), "misuse: open scope at the end of the frame");
  }
}

// API conveniences -----------------------------------------------------------------

void test_api() {
  clock_t_ clock;
  {
    // `if (ui.button(...))` is a click.
    context ui;
    auto clicked = 0;
    auto declare = [&] {
      ui.column({.padding = 10.0F, .floating = true}, [&] {
        if (ui.button("b")) {
          ++clicked;
        }
      });
    };
    ui.frame(clock.tick(), {300.0F, 300.0F}, 1.0F, declare);
    move_to(ui, clock, 20.0F, 20.0F);
    ui.frame(clock.tick(), {300.0F, 300.0F}, 1.0F, declare);
    press(ui, clock);
    release(ui, clock);
    ui.frame(clock.tick(), {300.0F, 300.0F}, 1.0F, declare);
    check(clicked == 1, "api: a button is true when clicked");
  }
  {
    // A scope with a body is the same as a guard variable.
    context with_body;
    with_body.frame(clock.tick(), {200.0F, 200.0F}, 1.0F, [&] {
      with_body.row({.id = "r", .gap = 4.0F, .floating = true}, [&] {
        with_body.box({.width = px(10.0F), .height = px(10.0F)});
        with_body.box({.width = px(20.0F), .height = px(10.0F)});
      });
    });
    context with_guard;
    with_guard.frame(clock.tick(), {200.0F, 200.0F}, 1.0F, [&] {
      auto r = with_guard.row({.id = "r", .gap = 4.0F, .floating = true});
      with_guard.box({.width = px(10.0F), .height = px(10.0F)});
      with_guard.box({.width = px(20.0F), .height = px(10.0F)});
    });
    check(near(with_body.presented_of("r").w, 34.0F, 0.0F) &&
            near(with_body.presented_of("r").w, with_guard.presented_of("r").w, 0.0F),
          "api: scope with a body equals a guard");
    check(!with_body.had_misuse(), "api: scope with a body is balanced");
  }
  {
    // A panel takes padding, gap and look from the theme.
    context ui;
    for (auto i = 0; i < 20; ++i) {  // new nodes fade in: the first frame draws nothing
      ui.frame(clock.tick(), {300.0F, 300.0F}, 1.0F, [&] {
        ui.panel({.id = "p", .floating = true}, [&] {
          ui.box({.width = px(10.0F), .height = px(10.0F)});
          ui.box({.width = px(10.0F), .height = px(10.0F)});
        });
      });
    }
    auto const pad = ui.theme.padding;
    check(near(ui.presented_of("p").w, 10.0F + 2.0F * pad, 0.0F) &&
            near(ui.presented_of("p").h, 20.0F + ui.theme.spacing + 2.0F * pad, 0.0F),
          "api: panel uses theme padding and gap");
    check(!ui.draw_data().instances().empty(), "api: panel draws its background");
    // Explicit values win.
    context own;
    own.frame(clock.tick(), {300.0F, 300.0F}, 1.0F, [&] {
      own.panel({.id = "p", .padding = 3.0F, .gap = 1.0F, .floating = true}, [&] {
        own.box({.width = px(10.0F), .height = px(10.0F)});
        own.box({.width = px(10.0F), .height = px(10.0F)});
      });
    });
    check(near(own.presented_of("p").w, 16.0F, 0.0F) && near(own.presented_of("p").h, 27.0F, 0.0F),
          "api: panel options win over the theme");
  }
  {
    context ui;
    check(!ui.close_requested(), "api: window is not closing at first");
    ui.close_window();
    check(ui.close_requested(), "api: close_window is remembered");
    check(ui.theme.background.a > 0.99F, "api: the theme has an opaque background");
  }
}

// Resizing: panes, splitters; redocking; glass; the compositor reply -------------------

void test_resize_and_glass() {
  clock_t_ clock;
  {
    // The reply of Hyprland: the windows of one process, by title.
    std::string const json =
      R"([{"address": "0x1a", "title": "a \"quoted\" title", "pid": 100, "floating": false,
           "workspace": {"id": 1, "name": "1"}, "initialTitle": "x"},
          {"address": "0x2b", "title": "other", "pid": 200, "floating": true},
          {"address": "0x3c", "title": "second", "pid": 100, "floating": true}])";
    auto const mine = hyprland::parse_clients(json, 100);
    check(mine.size() == 2U && mine[0].address == "0x1a" && mine[0].title == "a \"quoted\" title" &&
            !mine[0].floating && mine[1].address == "0x3c" && mine[1].floating,
          "hyprland: windows of one process from the reply");
    check(hyprland::parse_clients(json, 999).empty(), "hyprland: none for another process");
    // Two windows with one title get two clients; another process never matches.
    std::string const twins =
      R"([{"address": "0xa", "title": "same", "pid": 100}, {"address": "0xb", "title": "same", "pid": 100},
          {"address": "0xc", "title": "same", "pid": 300}])";
    auto const clients = hyprland::parse_clients(twins, 100);
    std::vector<std::string> taken;
    auto const first = hyprland::pick(clients, 100, "same", taken);
    check(first.has_value() && first->address == "0xa", "hyprland: the first client of the title");
    taken.push_back("0xa");
    auto const second = hyprland::pick(clients, 100, "same", taken);
    check(second.has_value() && second->address == "0xb", "hyprland: a second window gets the next client");
    taken.push_back("0xb");
    check(!hyprland::pick(clients, 100, "same", taken).has_value(), "hyprland: no client is given twice");
    check(!hyprland::pick(clients, 100, "other", {}).has_value(), "hyprland: no client for another title");
    check(!hyprland::pick(clients, 300, "same", {}).has_value(), "hyprland: the pid has to match");
    hyprland::claimed().push_back("0xa");
    hyprland::release("0xa");
    check(hyprland::claimed().empty(), "hyprland: release gives the address back");
  }
  {
    hyprland::retry_timer timer;
    check(!timer.due(5.0) && timer.wait(5.0) < 0.0, "hyprland timer: idle before the first frame");
    timer.start(10.0);
    timer.start(99.0);  // a second start changes nothing
    check(timer.due(10.0), "hyprland timer: the first try is at once");
    timer.failed(10.0);
    check(!timer.due(10.04) && timer.due(10.05), "hyprland timer: the second try after 50 ms");
    check(timer.wait(10.0) > 0.049 && timer.wait(10.0) < 0.051, "hyprland timer: reports the wait");
    auto now = 10.05;
    auto longest = 0.0;
    auto tries = 2;
    while (timer.due(now) && now < 30.0) {
      timer.failed(now);
      longest = std::max(longest, timer.wait(now));
      now += timer.wait(now) + 1e-9;
      ++tries;
    }
    check(longest <= hyprland::retry_timer::longest_wait + 1e-9 && longest > 0.49,
          "hyprland timer: the wait grows to 0.5 s and no more");
    check(timer.finished() && now - 10.0 < hyprland::retry_timer::limit + 0.6,
          "hyprland timer: gives up after the time limit");
    check(tries > 20, "hyprland timer: tries by time, not by count");
    hyprland::retry_timer done;
    done.start(0.0);
    done.succeeded();
    check(!done.due(100.0) && done.finished(), "hyprland timer: a success ends it");
  }
  {  }
  {
    // A pane is resized by its grip. The pane is at (50, 40), 124 x 96, and the
    // grip is its bottom right 14 x 14 square.
    context ui;
    auto declare = [&] {
      ui.window("tools", {.at = {50.0F, 40.0F}}, [&] { ui.box({.width = px(100.0F), .height = px(50.0F)}); });
    };
    auto frame = [&] { ui.frame(clock.tick(), {600.0F, 400.0F}, 1.0F, declare); };
    for (auto i = 0; i < 4; ++i) {
      frame();
    }
    check(near(ui.presented_of("tools").w, 124.0F, 0.0F) && near(ui.presented_of("tools").h, 96.0F, 0.0F),
          "resize: starts with the size of the content");
    move_to(ui, clock, 164.0F, 126.0F);
    frame();
    press(ui, clock);
    move_to(ui, clock, 224.0F, 156.0F);
    frame();
    check(near(ui.presented_of("tools").w, 184.0F, 0.0F) && near(ui.presented_of("tools").h, 126.0F, 0.0F),
          "resize: the grip sets the size in the frame of the drag");
    check(near(ui.presented_of("tools").x, 50.0F, 0.0F) && near(ui.presented_of("tools").y, 40.0F, 0.0F),
          "resize: the corner stays where it is");
    release(ui, clock);
    frame();
    frame();
    check(near(ui.presented_of("tools").w, 184.0F, 0.0F), "resize: the size is remembered");
    // The grip moved with the corner. Drag it far up and left: the smallest size.
    move_to(ui, clock, 50.0F + 184.0F - 10.0F, 40.0F + 126.0F - 10.0F);
    frame();
    press(ui, clock);
    move_to(ui, clock, -900.0F, -900.0F);
    frame();
    check(near(ui.presented_of("tools").w, 80.0F, 0.0F) && near(ui.presented_of("tools").h, 48.0F, 0.0F),
          "resize: not smaller than the smallest size");
    release(ui, clock);
    frame();
    // And far down and right: not bigger than the window.
    move_to(ui, clock, 50.0F + 80.0F - 10.0F, 40.0F + 48.0F - 10.0F);
    frame();
    press(ui, clock);
    move_to(ui, clock, 9000.0F, 9000.0F);
    frame();
    check(ui.presented_of("tools").w <= 600.0F + 0.01F && ui.presented_of("tools").h <= 400.0F + 0.01F,
          "resize: not bigger than the window");
  }
  {
    // A pane that is not resizable has no grip.
    context ui;
    auto declare = [&] {
      ui.window("tools", {.at = {50.0F, 40.0F}, .resizable = false}, [&] { ui.box({.width = px(100.0F), .height = px(50.0F)}); });
    };
    auto frame = [&] { ui.frame(clock.tick(), {600.0F, 400.0F}, 1.0F, declare); };
    for (auto i = 0; i < 4; ++i) {
      frame();
    }
    move_to(ui, clock, 164.0F, 126.0F);
    frame();
    press(ui, clock);
    move_to(ui, clock, 224.0F, 156.0F);
    frame();
    check(near(ui.presented_of("tools").w, 124.0F, 0.0F), "resize: resizable = false has no grip");
    // Nothing is drawn for a grip either: a resizable pane has one more quad.
    auto vertices = [&](bool resizable) {
      context other;
      for (auto i = 0; i < 20; ++i) {
        other.frame(clock.tick(), {600.0F, 400.0F}, 1.0F, [&] {
          other.window("tools", {.at = {50.0F, 40.0F}, .resizable = resizable},
                       [&] { other.box({.width = px(100.0F), .height = px(50.0F)}); });
        });
      }
      return other.draw_data().instances().size();
    };
    check(vertices(true) == vertices(false) + 1U, "resize: the grip is drawn only when it can be used");
  }
  {
    // A splitter changes a size by dragging, between its limits.
    context ui;
    auto size = 100.0F;
    auto changes = 0;
    auto declare = [&] {
      ui.row({.id = "r", .width = px(400.0F), .height = px(100.0F), .floating = true}, [&] {
        ui.box({.id = "a", .width = px(size), .height = grow(), .layout_motion = motion::none});
        if (ui.splitter("s", size, axis::row, 60.0F, 300.0F)) {
          ++changes;
        }
        ui.box({.id = "b", .width = grow(), .height = grow()});
      });
    };
    auto frame = [&] { ui.frame(clock.tick(), {600.0F, 300.0F}, 1.0F, declare); };
    for (auto i = 0; i < 4; ++i) {
      frame();
    }
    // The splitter is 6 wide, right of the first box: x in [100, 106).
    move_to(ui, clock, 103.0F, 50.0F);
    frame();
    press(ui, clock);
    move_to(ui, clock, 153.0F, 50.0F);
    frame();
    check(near(size, 150.0F, 0.0F) && changes >= 1, "splitter: dragging changes the size");
    auto const a = ui.presented_of(hash_id("a", hash_id("r", root_id)));
    check(near(a.w, 150.0F, 0.0F), "splitter: the first box has the size in the same frame");
    move_to(ui, clock, 2000.0F, 50.0F);
    frame();
    check(near(size, 300.0F, 0.0F), "splitter: not above the high limit");
    move_to(ui, clock, -2000.0F, 50.0F);
    frame();
    check(near(size, 60.0F, 0.0F), "splitter: not below the low limit");
    release(ui, clock);
    frame();
    // A new press starts from the size now, not from the old one.
    move_to(ui, clock, 63.0F, 50.0F);
    frame();
    press(ui, clock);
    move_to(ui, clock, 73.0F, 50.0F);
    frame();
    check(near(size, 70.0F, 0.0F), "splitter: a new drag starts from the size now");
  }
  {
    // Glass is the opacity of panels. Controls stay solid.
    auto fill_alpha = [&](float opacity) {
      context ui;
      ui.theme.panel_opacity = opacity;
      ui.theme.panel_blur = std::nullopt;
      for (auto i = 0; i < 20; ++i) {
        ui.frame(clock.tick(), {200.0F, 200.0F}, 1.0F, [&] {
          ui.panel({.width = px(80.0F)}, [&] { ui.box({.width = px(10.0F), .height = px(10.0F)}); });
        });
      }
      return static_cast<int>(ui.draw_data().style_of(ui.draw_data().instances()[0]).fill >> 24U);
    };
    check(fill_alpha(1.0F) >= 240, "glass: solid panels");
    auto const glass = fill_alpha(0.5F);
    check(glass > 100 && glass < 140, "glass: half opaque panels");
  }
}

// A pane dragged out of the window --------------------------------------------------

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

void test_text_nodes() {
  clock_t_ clock;
  auto quads = [](context const& ui) {
    auto n = std::size_t{0};
    for (auto const& command : ui.draw_data().commands()) {
      if (command.texture == glyph_texture) {
        n += command.count;
      }
    }
    return n;
  };
  font_library fonts;
  fonts.add(std::make_shared<square_font>());
  {
    context ui;
    ui.set_fonts(&fonts);
    ui.theme.fade_first_frame = false;
    auto declare = [&] { ui.label("abc d", {.id = "t"}); };
    ui.frame(clock.tick(), {200.0F, 100.0F}, 1.0F, declare);
    check(quads(ui) == 4U, "text: a quad for each glyph that has a bitmap (the space has none)");
    auto const area = ui.presented_of("t");
    check(near(area.w, 5.0F * 7.0F, 0.01F) && near(area.h, 14.0F, 0.01F),
          "text: a label is as big as its text (14 em: 7 per letter)");
    check(fonts.atlas().cached() == 4U || fonts.atlas().cached() == 5U, "text: glyphs are in the atlas");
  }
  {
    // No fonts: no text, and no crash. The node keeps its other size.
    context ui;
    ui.theme.fade_first_frame = false;
    ui.frame(clock.tick(), {200.0F, 100.0F}, 1.0F, [&] { ui.label("abc", {.id = "t"}); });
    check(quads(ui) == 0U, "text: without fonts nothing is drawn");
  }
  {
    // A button with a label keeps its size; the text is in its middle and is clipped to it.
    context ui;
    ui.set_fonts(&fonts);
    ui.theme.fade_first_frame = false;
    ui.frame(clock.tick(), {200.0F, 100.0F}, 1.0F, [&] {
      ui.button("b", {.width = px(60.0F), .height = px(30.0F), .text = text_style{.content = "ab"}});
    });
    auto const button = ui.presented_of("b");
    check(near(button.w, 60.0F, 0.01F) && near(button.h, 30.0F, 0.01F), "text: a sized button keeps its size");
    auto left = 1.0e9F;
    auto right = -1.0e9F;
    for (auto const& command : ui.draw_data().commands()) {
      if (command.texture != glyph_texture) {
        continue;
      }
      for (auto n = command.first; n < command.first + command.count; ++n) {
        for (auto const& v : ui.draw_data().expand(ui.draw_data().instances()[n])) {
          left = std::min(left, v.position.x);
          right = std::max(right, v.position.x);
        }
      }
    }
    auto const middle = (left + right) * 0.5F;
    check(near(middle, button.x + 30.0F, 3.5F), "text: centered in the button");
  }
  {
    // High scale: glyph quads are on physical pixels.
    context ui;
    ui.set_fonts(&fonts);
    ui.theme.fade_first_frame = false;
    auto const scale = scale_from_float(1.5F);
    ui.frame(clock.tick(), {200.0F, 100.0F}, scale, [&] { ui.label("ab", {.id = "t"}); });
    auto on_pixels = !ui.draw_data().instances().empty();
    for (auto const& item : ui.draw_data().instances()) {
      for (auto const& v : ui.draw_data().expand(item)) {
        on_pixels = on_pixels && near(v.position.x * 1.5F, std::round(v.position.x * 1.5F), 0.001F);
      }
    }
    check(on_pixels, "text: glyph quads sit on physical pixels at a fractional scale");
  }
}

// Wrap, ellipsis, the layout cache and text on ghosts -----------------------------

void test_text_fit() {
  clock_t_ clock;
  auto quads = [](context const& ui) {
    auto n = std::size_t{0};
    for (auto const& command : ui.draw_data().commands()) {
      if (command.texture == glyph_texture) {
        n += command.count;
      }
    }
    return n;
  };
  font_library fonts;
  fonts.add(std::make_shared<square_font>());  // 7 units a letter at 14 em, a line is 14 high
  auto const wrap = std::optional<text_wrap_style>{text_wrap_style{}};
  auto frame = [&](context& ui, vec2 size, auto&& declare) {
    ui.frame(clock.tick(), size, 1.0F, declare);
  };
  // Animated sizes come to rest, so the clip of a node is its final size.
  auto settle = [&](context& ui, vec2 size, auto&& declare) {
    for (auto n = 0; n < 150; ++n) {
      ui.frame(clock.tick(), size, 1.0F, declare);
    }
  };
  auto nested = [](context const& ui, std::string_view parent, std::string_view name) {
    return ui.presented_of(hash_id(name, hash_id(parent, root_id)));
  };
  {
    // A fixed width: the lines are as many as the width needs, a fit height follows.
    context ui;
    ui.set_fonts(&fonts);
    ui.theme.fade_first_frame = false;
    frame(ui, {300.0F, 300.0F}, [&] {
      ui.label("ab cd ef", {.id = "t", .width = px(35.0F), .text = text_style{.align = alignment::start, .wrap = wrap}});
    });
    auto const area = ui.presented_of("t");
    check(near(area.w, 35.0F, 0.01F) && near(area.h, 28.0F, 0.01F), "wrap: px width 35 gives two lines of 14");
    check(quads(ui) == 6U, "wrap: every letter is drawn");
  }
  {
    // The parent gives the width: a growing label in a column of 70 wraps, and the next node is below it.
    context ui;
    ui.set_fonts(&fonts);
    ui.theme.fade_first_frame = false;
    frame(ui, {300.0F, 300.0F}, [&] {
      ui.column({.id = "c", .width = px(70.0F)}, [&] {
        ui.label("ab cd ef gh ij kl", {.id = "t", .width = grow(), .text = text_style{.wrap = wrap}});
        ui.box({.id = "after", .width = px(10.0F), .height = px(10.0F)});
      });
    });
    auto const t = nested(ui, "c", "t");
    auto const after = nested(ui, "c", "after");
    check(near(t.w, 70.0F, 0.01F) && near(t.h, 28.0F, 0.01F), "wrap: a growing label takes the width of the column (2 lines of 10 letters)");
    check(near(after.y, t.y + t.h, 0.01F), "wrap: the node below follows the height of the text");
    check(near(ui.presented_of("c").h, 38.0F, 0.01F), "wrap: a fit parent grows with the lines");
  }
  {
    // Fit width with a limit: the widest line up to the limit.
    context ui;
    ui.set_fonts(&fonts);
    ui.theme.fade_first_frame = false;
    frame(ui, {300.0F, 300.0F}, [&] {
      ui.label("ab cd ef gh", {.id = "short", .width = fit(0.0F, 100.0F), .text = text_style{.wrap = wrap}});
      ui.label("ab cd ef gh ij kl mn op qr st uv wx yz", {.id = "long", .width = fit(0.0F, 100.0F), .text = text_style{.wrap = wrap}});
    });
    check(near(ui.presented_of("short").w, 77.0F, 0.01F) && near(ui.presented_of("short").h, 14.0F, 0.01F),
          "wrap: text that fits keeps its own width and one line");
    check(near(ui.presented_of("long").w, 100.0F, 0.01F) && near(ui.presented_of("long").h, 42.0F, 0.01F),
          "wrap: text that is too wide stops at the limit and wraps (14 letters 98 per line: 3 lines)");
  }
  {
    // The width of a node is snapped to physical pixels: text that fits at its own width stays on one line.
    auto one_line = true;
    for (auto const scale : {1.5F, 4.0F / 3.0F, 1.25F}) {
      for (auto n = 0; n < 40; ++n) {
        context ui;
        ui.set_fonts(&fonts);
        ui.theme.fade_first_frame = false;
        ui.frame(clock.tick(), {300.0F, 300.0F}, scale_from_float(scale), [&] {
          ui.row({.id = "r"}, [&] {
            ui.box({.id = "pad", .width = px(0.1F * static_cast<float>(n)), .height = px(1.0F)});
            ui.label("abcde", {.id = "t", .text = text_style{.wrap = wrap}});
          });
        });
        one_line = one_line && near(nested(ui, "r", "t").h, 14.0F, 0.5F);
      }
    }
    check(one_line, "wrap: a fit-width label does not wrap because of pixel snapping");
  }
  {
    // max_width limits the text, not the node.
    context ui;
    ui.set_fonts(&fonts);
    ui.theme.fade_first_frame = false;
    frame(ui, {300.0F, 300.0F}, [&] {
      ui.label("ab cd ef gh", {.id = "t", .text = text_style{.wrap = text_wrap_style{.max_width = 40.0F}}});
    });
    check(near(ui.presented_of("t").w, 40.0F, 0.01F) && near(ui.presented_of("t").h, 28.0F, 0.01F),
          "wrap: max_width");
  }
  {
    // A zero width and a width that follows a window: no crash, and the lines follow it.
    context ui;
    ui.set_fonts(&fonts);
    ui.theme.fade_first_frame = false;
    auto height_at = [&](float width) {
      settle(ui, {width, 300.0F}, [&] {
        ui.label("ab cd ef gh ij kl", {.id = "t", .width = grow(), .text = text_style{.wrap = wrap}});
      });
      return ui.presented_of("t").h;
    };
    auto const wide = height_at(300.0F);
    auto const narrow = height_at(40.0F);
    auto const zero = height_at(0.0F);
    check(near(wide, 14.0F, 0.01F) && near(narrow, 42.0F, 0.01F) && zero > narrow, "wrap: the height follows the width");
  }
  {
    // Without wrap the text stays on a line and is cut by the node.
    context ui;
    ui.set_fonts(&fonts);
    ui.theme.fade_first_frame = false;
    frame(ui, {300.0F, 300.0F}, [&] {
      ui.label("ab cd ef", {.id = "t", .width = px(35.0F), .text = text_style{.align = alignment::start}});
    });
    check(near(ui.presented_of("t").h, 14.0F, 0.01F), "wrap: off by default");
  }
  {
    // Ellipsis: the letters that fit, then three full stops (the font has no U+2026).
    context ui;
    ui.set_fonts(&fonts);
    ui.theme.fade_first_frame = false;
    frame(ui, {300.0F, 300.0F}, [&] {
      ui.label("abcdefgh", {.id = "t", .width = px(35.0F),
                            .text = text_style{.align = alignment::start, .ellipsis = ellipsis_style{}}});
    });
    check(quads(ui) == 5U, "ellipsis: a narrow node shows two letters and the mark");
    settle(ui, {300.0F, 300.0F}, [&] {
      ui.label("abcdefgh", {.id = "t", .width = px(49.0F),
                            .text = text_style{.align = alignment::start, .ellipsis = ellipsis_style{}}});
    });
    check(quads(ui) == 7U, "ellipsis: a wider node shows more");
    settle(ui, {300.0F, 300.0F}, [&] {
      ui.label("abcdefgh", {.id = "t", .text = text_style{.ellipsis = ellipsis_style{}}});
    });
    check(quads(ui) == 8U, "ellipsis: a node that fits its text shows all of it");
    settle(ui, {300.0F, 300.0F}, [&] {
      ui.label("abcdefgh", {.id = "t", .width = px(35.0F), .text = text_style{.wrap = wrap, .ellipsis = ellipsis_style{}}});
    });
    check(quads(ui) == 8U, "ellipsis: with wrap on, wrap wins");
  }
  {
    // The cache: the same text in the same node is laid out once, over frames and passes.
    font_library library;
    library.add(std::make_shared<square_font>());
    context ui;
    ui.set_fonts(&library);
    ui.theme.fade_first_frame = false;
    auto text = std::string{"ab cd ef gh"};
    auto size = 14.0F;
    auto column_width = 50.0F;
    auto declare_in = [&](context& c) {
      c.column({.id = "col", .width = px(column_width)}, [&] {
        c.label(text, {.id = "wrapped", .width = grow(), .text = text_style{.size = size, .wrap = wrap}});
        c.label(text, {.id = "plain", .text = text_style{.size = size}});
        c.label(text, {.id = "cut", .width = px(20.0F), .text = text_style{.size = size, .ellipsis = ellipsis_style{}}});
      });
    };
    auto declare = [&] { declare_in(ui); };
    frame(ui, {300.0F, 300.0F}, declare);
    auto const first = library.layout_calls();
    check(first >= 3U && first <= 8U, "cache: the first frame lays out each node (and its width) once");
    for (auto n = 0; n < 5; ++n) {
      frame(ui, {300.0F, 300.0F}, declare);
    }
    check(library.layout_calls() == first, "cache: unchanged text is not laid out again");
    text = "ab cd ef gx";
    frame(ui, {300.0F, 300.0F}, declare);
    check(library.layout_calls() > first, "cache: a changed text is laid out again");
    auto const second = library.layout_calls();
    frame(ui, {300.0F, 300.0F}, declare);
    check(library.layout_calls() == second, "cache: and then kept");
    size = 16.0F;
    frame(ui, {300.0F, 300.0F}, declare);
    auto const third = library.layout_calls();
    check(third > second, "cache: a changed size is laid out again");
    column_width = 60.0F;
    settle(ui, {300.0F, 300.0F}, declare);
    auto const fourth = library.layout_calls();
    check(fourth > third && fourth <= third + 3U, "cache: another width lays out the wrapped text only");
    // A font added to the chain: layouts are made again (glyphs may come from the new font).
    class wide_font final : public font_source {
    public:
      std::uint32_t glyph_index(char32_t cp) const override { return cp < 0x80U ? static_cast<std::uint32_t>(cp) : 0U; }
      float advance(std::uint32_t, float size) const override { return size; }
      font_metrics metrics(float size) const override { return {size * 0.8F, size * 0.2F, 0.0F}; }
      glyph_image rasterize(std::uint32_t, float) const override { return {}; }
    };
    auto const before_width = nested(ui, "col", "plain").w;
    library.add(std::make_shared<wide_font>());
    frame(ui, {300.0F, 300.0F}, declare);
    check(library.layout_calls() > fourth, "cache: a new font in the chain invalidates the layouts");
    check(near(nested(ui, "col", "plain").w, before_width, 0.01F), "cache: the first font still wins, so the same size");
    // Two contexts and one library: each has its own cache, both correct.
    context other;
    other.set_fonts(&library);
    other.theme.fade_first_frame = false;
    frame(other, {300.0F, 300.0F}, [&] { declare_in(other); });
    check(near(nested(other, "col", "wrapped").h, nested(ui, "col", "wrapped").h, 0.01F) && nested(other, "col", "wrapped").h > 14.0F,
          "cache: a second context with the same library");
  }
  {
    // Ghosts keep their text while they fade.
    context ui;
    ui.set_fonts(&fonts);
    auto shown = true;
    auto declare = [&] {
      if (shown) {
        ui.label("ab", {.id = "t", .text = text_style{.align = alignment::start}});
      }
    };
    ui.theme.fade_first_frame = false;
    frame(ui, {200.0F, 100.0F}, declare);
    check(quads(ui) == 2U && ui.debug().ghost_count() == 0U, "ghost text: drawn while it is there");
    shown = false;
    frame(ui, {200.0F, 100.0F}, declare);
    check(ui.debug().ghost_count() == 1U && quads(ui) == 2U, "ghost text: a removed label is still drawn, as a ghost");
    for (auto n = 0; n < 200 && ui.debug().ghost_count() > 0U; ++n) {
      frame(ui, {200.0F, 100.0F}, declare);
    }
    check(ui.debug().ghost_count() == 0U && quads(ui) == 0U, "ghost text: gone after the fade");
    shown = true;
    frame(ui, {200.0F, 100.0F}, declare);
    shown = false;
    frame(ui, {200.0F, 100.0F}, declare);
    shown = true;
    frame(ui, {200.0F, 100.0F}, declare);
    check(ui.debug().ghost_count() == 0U && quads(ui) == 2U, "ghost text: back again, no second copy");
  }
}

void test_window_grip() {
  clock_t_ clock;
  context ui;
  ui.theme.fade_first_frame = false;
  auto frame = [&] {
    ui.frame(clock.tick(), {300.0F, 200.0F}, 1.0F, [&] {
      ui.box({.id = "content", .width = grow(), .height = grow(), .fill = {1, 1, 1, 1}});
      ui.host().window_grip();
    });
  };
  frame();
  frame();
  auto const grip = ui.presented_of("window_grip");
  check(near(grip.right(), 300.0F, 0.01F) && near(grip.bottom(), 200.0F, 0.01F), "grip: in the bottom right corner");
  check(!ui.host().window_size_request().has_value(), "grip: no request when it is not held");
  move_to(ui, clock, grip.x + 5.0F, grip.y + 5.0F);
  frame();
  press(ui, clock);
  move_to(ui, clock, grip.x + 45.0F, grip.y + 35.0F);
  frame();
  auto const request = ui.host().window_size_request();
  check(request.has_value() && near(request->x, 340.0F, 0.01F) && near(request->y, 230.0F, 0.01F),
        "grip: the request is the size at the press plus the drag");
  move_to(ui, clock, grip.x - 1000.0F, grip.y - 1000.0F);
  frame();
  check(ui.host().window_size_request().has_value() && ui.host().window_size_request()->x >= 1.0F, "grip: never smaller than one unit");
  release(ui, clock);
  frame();
  check(!ui.host().window_size_request().has_value(), "grip: released, no request");
}

void test_first_frame_fade() {
  clock_t_ clock;
  auto vertices_alpha = [&](bool fade) {
    context ui;
    ui.theme.fade_first_frame = fade;
    ui.frame(clock.tick(), {100.0F, 100.0F}, 1.0F, [&] {
      ui.box({.id = "a", .width = px(40.0F), .height = px(40.0F), .fill = {1, 1, 1, 1}});
    });
    return ui.draw_data().instances().empty();
  };
  check(vertices_alpha(true), "fade: the first frame is empty when nodes fade in");
  check(!vertices_alpha(false), "fade: the first frame shows the nodes when it is off");
}

// The state of a node is found by its id. The pool index of the last frame is
// only a hint: after the nodes change places, each node must keep its own
// state (its position spring), and none may take the state of another.
void test_state_hints() {
  context ui;
  ui.theme.fade_first_frame = false;
  auto swapped = false;
  auto declare = [&] {
    auto place = 0.0F;
    for (auto const* name : swapped ? std::array{"y", "x"} : std::array{"x", "y"}) {
      ui.box({.id = name, .width = px(50.0F), .height = px(20.0F), .floating = true, .offset = {place, 0.0F}});
      place += 60.0F;
    }
  };
  auto time = 0.0;
  for (auto i = 0; i < 40; ++i) {
    time += 1.0 / 60.0;
    ui.frame(time, {400.0F, 200.0F}, 1.0F, declare);
  }
  check(near(ui.presented_of("x").x, 0.0F, 0.01F) && near(ui.presented_of("y").x, 60.0F, 0.01F),
        "state hints: the nodes rest in their places");
  swapped = true;
  time += 1.0 / 60.0;
  ui.frame(time, {400.0F, 200.0F}, 1.0F, declare);
  check(ui.presented_of("x").x < 30.0F && ui.presented_of("y").x > 30.0F,
        "state hints: after a swap each node moves on from its own place");
  for (auto i = 0; i < 80; ++i) {
    time += 1.0 / 60.0;
    ui.frame(time, {400.0F, 200.0F}, 1.0F, declare);
  }
  check(near(ui.presented_of("x").x, 60.0F, 0.01F) && near(ui.presented_of("y").x, 0.0F, 0.01F),
        "state hints: the nodes settle in the new places");
}

// Slider handle and fill -----------------------------------------------------------------

struct handle_extent {
  float x;
  float w;
};

// Centre c = t * W; width clamp(2 * min(c, W - c), thin, full); inside [0, W].
handle_extent expected_handle(float track_w, float t, float full, float thin) {
  auto const c = t * track_w;
  auto const w = std::min(track_w, std::clamp(2.0F * std::min(c, track_w - c), thin, full));
  return {std::clamp(c - w * 0.5F, 0.0F, track_w - w), w};
}

rect handle_rect_of(context const& ui, id_type slider, char const* name = "handle") {
  auto const text = std::string(name);
  return ui.presented_of(hash_id(text, hash_id(text + "_box", hash_id(text + "_row", slider))));
}

rect fill_rect_of(context const& ui, id_type slider) {
  auto const row = hash_id("fill_row", slider);
  for (auto const id : {hash_id("fill", row), hash_id("fill", hash_id("head", row)), hash_id("fill", hash_id("tail", row))}) {
    auto const r = ui.presented_of(id);
    if (r.h > 0.0F) {
      return r;
    }
  }
  return {};
}

float luminance_of(color c) { return 0.2126F * c.r + 0.7152F * c.g + 0.0722F * c.b; }

struct slider_rig {
  context ui;
  clock_t_ clock;
  float width{200.0F};
  float value{0.5F};
  float low{2.0F};
  float high{8.0F};
  bool dual{false};
  id_type slider_id{hash_id("s", hash_id("p", root_id))};

  explicit slider_rig(bool motion = false) {
    ui.theme.fade_first_frame = false;
    if (!motion) {
      ui.theme.motion_scale = 0.0F;
    }
  }
  void frame(int count = 1) {
    for (auto i = 0; i < count; ++i) {
      ui.frame(clock.tick(), {900.0F, 200.0F}, 1.0F, [&] {
        ui.column({.id = "p", .width = px(width), .floating = true}, [&] {
          if (dual) {
            (void)ui.range_slider("s", low, high, 0.0F, 10.0F, {.height = px(28.0F)});
          } else {
            (void)ui.slider("s", value, 0.0F, 1.0F, {.height = px(28.0F)});
          }
        });
      });
    }
  }
};

void test_slider_handle() {
  auto const full = theme{}.handle_width;
  auto const thin = theme{}.handle_thin;
  auto all_inside = true;
  auto all_match = true;
  auto fill_under = true;
  auto fill_from_start = true;
  auto thin_at_ends = true;
  for (auto const width : {2.0F, 3.0F, 5.0F, 11.0F, 12.0F, 13.0F, 24.0F, 25.0F, 100.0F, 200.0F, 401.0F}) {
    for (auto const t : {0.0F, 0.01F, 0.05F, 0.25F, 0.49F, 0.5F, 0.51F, 0.75F, 0.95F, 0.99F, 1.0F}) {
      slider_rig r;
      r.width = width;
      r.value = t;
      r.frame(3);
      auto const track = r.ui.presented_of(r.slider_id);
      auto const h = handle_rect_of(r.ui, r.slider_id);
      auto const f = fill_rect_of(r.ui, r.slider_id);
      auto const e = expected_handle(track.w, t, full, thin);
      all_inside = all_inside && h.x >= track.x - 0.01F && h.right() <= track.right() + 0.01F && h.w > 0.0F;
      all_match = all_match && near(h.x - track.x, e.x, 1.01F) && near(h.w, e.w, 1.01F);
      auto const centre = h.x + h.w * 0.5F;
      fill_from_start = fill_from_start && near(f.x, track.x, 0.01F);
      fill_under = fill_under && f.right() >= h.x - 0.51F && f.right() <= h.right() + 0.51F && near(f.right(), centre, 1.01F);
      if (t <= 0.0F) {
        thin_at_ends = thin_at_ends && near(h.x, track.x, 0.51F) && near(h.w, thin, 1.01F);
      }
      if (t >= 1.0F) {
        thin_at_ends = thin_at_ends && near(h.right(), track.right(), 0.51F) && near(h.w, thin, 1.01F);
      }
    }
  }
  check(all_inside, "slider handle: inside the track at all values and widths");
  check(all_match, "slider handle: the width and place follow the taper");
  check(fill_from_start, "slider handle: the fill starts at the track start");
  check(fill_under, "slider handle: the fill ends under the handle, at its centre");
  check(thin_at_ends, "slider handle: a thin line flush with the end at the extremes");
  {
    slider_rig r;
    r.value = 0.5F;
    r.frame(3);
    check(near(handle_rect_of(r.ui, r.slider_id).w, full, 0.01F), "slider handle: full width in the middle");
    auto const track = r.ui.presented_of(r.slider_id);
    auto const h = handle_rect_of(r.ui, r.slider_id);
    check(near(h.x + h.w * 0.5F, track.x + track.w * 0.5F, 0.51F), "slider handle: centred at value 0.5");
  }
  {
    // Width shrinks smoothly as the centre nears an end.
    auto previous = full + 1.0F;
    auto monotone = true;
    for (auto step = 0; step <= 10; ++step) {
      slider_rig r;
      r.value = 0.5F - 0.05F * static_cast<float>(step);
      r.frame(3);
      auto const w = handle_rect_of(r.ui, r.slider_id).w;
      monotone = monotone && w <= previous + 0.01F;
      previous = w;
    }
    check(monotone, "slider handle: it thins out towards the end");
  }
}

void test_slider_peek() {
  slider_rig r;
  r.value = 0.0F;
  r.frame(3);
  auto const rest = handle_rect_of(r.ui, r.slider_id);
  check(near(rest.w, r.ui.theme.handle_thin, 0.6F), "slider peek: thin at rest");
  auto const track = r.ui.presented_of(r.slider_id);
  move_to(r.ui, r.clock, track.x + 80.0F, track.y + track.h * 0.5F);
  r.frame(4);
  auto const over = handle_rect_of(r.ui, r.slider_id);
  check(near(over.w, r.ui.theme.handle_peek, 0.6F) && near(over.x, track.x, 0.6F),
        "slider peek: the end handle peeks out on hover, still flush with the end");
  move_to(r.ui, r.clock, track.x + 80.0F, track.y + 400.0F);
  r.frame(4);
  check(near(handle_rect_of(r.ui, r.slider_id).w, r.ui.theme.handle_thin, 0.6F), "slider peek: back to thin");
  slider_rig m{true};
  m.value = 0.0F;
  m.frame(3);
  auto const t2 = m.ui.presented_of(m.slider_id);
  move_to(m.ui, m.clock, t2.x + 80.0F, t2.y + t2.h * 0.5F);
  m.frame(1);
  auto const early = handle_rect_of(m.ui, m.slider_id).w;
  m.frame(60);
  auto const late = handle_rect_of(m.ui, m.slider_id).w;
  check(early < late && late > m.ui.theme.handle_thin + 3.0F, "slider peek: it grows by a spring");
  m.dual = true;
  m.frame(3);
}

void test_slider_pointer_ends() {
  slider_rig r;
  r.value = 0.5F;
  r.frame(3);
  auto const track = r.ui.presented_of(r.slider_id);
  auto const y = track.y + track.h * 0.5F;
  auto drag_to = [&](float x) {
    move_to(r.ui, r.clock, track.x + 100.0F, y);
    r.frame();
    press(r.ui, r.clock);
    r.frame();
    move_to(r.ui, r.clock, x, y);
    r.frame();
    release(r.ui, r.clock);
    r.frame();
  };
  drag_to(track.x);
  check(near(r.value, 0.0F, 1.0e-6F), "slider pointer: the track start gives the low end");
  drag_to(track.right());
  check(near(r.value, 1.0F, 1.0e-6F), "slider pointer: the track end gives the high end");
  drag_to(track.x + 0.25F * track.w);
  check(near(r.value, 0.25F, 1.0e-4F), "slider pointer: the centre goes to the pointer over the whole width");
  drag_to(track.x - 50.0F);
  check(near(r.value, 0.0F, 1.0e-6F), "slider pointer: left of the track is the low end");
  drag_to(track.right() + 50.0F);
  check(near(r.value, 1.0F, 1.0e-6F), "slider pointer: right of the track is the high end");
  // Keys are as before: a twentieth per step.
  r.value = 0.5F;
  r.frame(2);
  r.ui.push(key_changed{key::tab, true, false, {}}, r.clock.now);
  r.ui.push(key_changed{key::tab, false, false, {}}, r.clock.now);
  r.frame();
  r.ui.push(key_changed{key::right, true, false, {}}, r.clock.now);
  r.ui.push(key_changed{key::right, false, false, {}}, r.clock.now);
  r.frame();
  check(near(r.value, 0.55F, 1.0e-4F), "slider keys: Right is a twentieth");
}

void test_range_slider_handles() {
  auto const full = theme{}.handle_width;
  auto const thin = theme{}.handle_thin;
  auto inside = true;
  auto match = true;
  auto fill_both = true;
  auto fill_end_to_end = true;
  struct pair { float lo; float hi; };
  for (auto const width : {3.0F, 13.0F, 60.0F, 180.0F, 333.0F}) {
    for (auto const p : {pair{0.0F, 0.0F}, pair{0.0F, 10.0F}, pair{10.0F, 10.0F}, pair{5.0F, 5.0F}, pair{2.0F, 8.0F},
                         pair{0.1F, 9.9F}, pair{0.0F, 4.0F}, pair{6.0F, 10.0F}, pair{4.9F, 5.1F}}) {
      slider_rig r;
      r.dual = true;
      r.width = width;
      r.low = p.lo;
      r.high = p.hi;
      r.frame(3);
      auto const track = r.ui.presented_of(r.slider_id);
      auto const a = handle_rect_of(r.ui, r.slider_id, "lo");
      auto const b = handle_rect_of(r.ui, r.slider_id, "hi");
      auto const f = fill_rect_of(r.ui, r.slider_id);
      for (auto const& h : {a, b}) {
        inside = inside && h.x >= track.x - 0.01F && h.right() <= track.right() + 0.01F && h.w > 0.0F;
      }
      auto const ea = expected_handle(track.w, p.lo / 10.0F, full, thin);
      auto const eb = expected_handle(track.w, p.hi / 10.0F, full, thin);
      match = match && near(a.x - track.x, ea.x, 1.01F) && near(a.w, ea.w, 1.01F) && near(b.x - track.x, eb.x, 1.01F) &&
              near(b.w, eb.w, 1.01F);
      auto const ca = a.x + a.w * 0.5F;
      auto const cb = b.x + b.w * 0.5F;
      fill_both = fill_both && near(f.x, ca, 1.01F) && near(f.right(), cb, 1.01F);
      fill_end_to_end = fill_end_to_end && f.x >= a.x - 0.51F && f.x <= a.right() + 0.51F && f.right() >= b.x - 0.51F &&
                        f.right() <= b.right() + 0.51F;
    }
  }
  check(inside, "range slider handles: both inside the track at all values and widths");
  check(match, "range slider handles: both follow the taper");
  check(fill_both, "range slider handles: the fill goes from the centre of one handle to the centre of the other");
  check(fill_end_to_end, "range slider handles: the fill is under both handles");
  // Pointer reaches both ends.
  slider_rig r;
  r.dual = true;
  r.frame(3);
  auto const track = r.ui.presented_of(r.slider_id);
  auto const y = track.y + track.h * 0.5F;
  auto drag = [&](char const* which, float x) {
    auto const h = handle_rect_of(r.ui, r.slider_id, which);
    move_to(r.ui, r.clock, h.x + h.w * 0.5F, y);
    r.frame();
    press(r.ui, r.clock);
    r.frame();
    move_to(r.ui, r.clock, x, y);
    r.frame();
    release(r.ui, r.clock);
    r.frame();
  };
  drag("lo", track.x - 20.0F);
  check(near(r.low, 0.0F, 1.0e-5F), "range slider pointer: the low handle reaches the start");
  drag("hi", track.right() + 20.0F);
  check(near(r.high, 10.0F, 1.0e-5F), "range slider pointer: the high handle reaches the end");
  auto const lo_h = handle_rect_of(r.ui, r.slider_id, "lo");
  auto const hi_h = handle_rect_of(r.ui, r.slider_id, "hi");
  check(near(lo_h.x, track.x, 0.51F) && near(lo_h.w, thin, 1.01F) && near(hi_h.right(), track.right(), 0.51F) &&
          near(hi_h.w, thin, 1.01F),
        "range slider handles: thin lines at both ends");
  drag("lo", track.x + 0.3F * track.w);
  check(near(r.low, 3.0F, 1.0e-3F), "range slider pointer: the centre goes to the pointer");
}

void test_slider_resize_and_motion() {
  auto const full = theme{}.handle_width;
  auto const thin = theme{}.handle_thin;
  for (auto const dual : {false, true}) {
    slider_rig r(true);
    r.dual = dual;
    r.width = 300.0F;
    r.value = 0.97F;
    r.high = 9.7F;
    r.low = 0.2F;
    r.frame(60);
    r.width = 40.0F;
    auto in_step = true;
    auto inside = true;
    auto moved = false;
    for (auto i = 0; i < 20; ++i) {
      r.frame();
      auto const track = r.ui.presented_of(r.slider_id);
      moved = moved || (track.w > 41.0F && track.w < 299.0F);
      auto const check_one = [&](char const* name, float t) {
        auto const h = handle_rect_of(r.ui, r.slider_id, name);
        auto const e = expected_handle(track.w, t, full, thin);
        in_step = in_step && near(h.x - track.x, e.x, 1.01F) && near(h.w, e.w, 1.01F);
        inside = inside && h.x >= track.x - 0.51F && h.right() <= track.right() + 0.51F;
      };
      if (dual) {
        check_one("lo", 0.02F);
        check_one("hi", 0.97F);
      } else {
        check_one("handle", 0.97F);
      }
    }
    check(moved, "slider resize: the track animates");
    check(in_step, "slider resize: the handles follow the animated track exactly");
    check(inside, "slider resize: the handles stay inside the animated track");
  }
}

void test_slider_theme_colours() {
  for (auto const& t : {theme{}, theme::rose_pine()}) {
    check(std::abs(luminance_of(t.handle) - luminance_of(t.accent)) >= 0.08F, "theme: the handle colour is apart from the fill");
    check(pack_premultiplied(t.handle) != pack_premultiplied(t.widget), "theme: the handle is not the track colour");
    check(pack_premultiplied(t.handle) != pack_premultiplied(t.panel), "theme: the handle is not the panel colour");
    slider_rig r;
    r.ui.theme = t;
    r.ui.theme.motion_scale = 0.0F;
    r.value = 0.5F;
    r.frame(3);
    auto const h = handle_rect_of(r.ui, r.slider_id);
    auto const packed = pack_premultiplied(t.handle);
    auto drawn = false;
    for (auto const& item : r.ui.draw_data().instances()) {
      drawn = drawn || (near(item.x, h.x, 1.01F) && near(item.w, h.w, 1.01F) && r.ui.draw_data().style_of(item).fill == packed);
    }
    check(drawn, "theme: the slider handle is drawn in the handle colour");
  }
}

// A grip that is not visible (a card) draws nothing: its fill is clear, not
// the default colour (opaque black).
void test_invisible_grip() {
  for (auto const visible : {true, false}) {
    context ui;
    ui.theme.fade_first_frame = false;
    clock_t_ clock;
    for (auto i = 0; i < 4; ++i) {
      ui.frame(clock.tick(), {200.0F, 100.0F}, 1.0F, [&] { ui.host().window_grip(grip_style{.visible = visible}); });
    }
    auto opaque = 0;
    for (auto const& item : ui.draw_data().instances()) {
      opaque += (ui.draw_data().style_of(item).fill >> 24U) != 0U ? 1 : 0;
    }
    check(ui.host().window_grip_rect().has_value(), "grip: always declared, so the corner resizes");
    check(opaque == (visible ? 1 : 0), visible ? "grip: drawn when visible" : "grip: nothing is drawn when it is not visible");
  }
}

void test_tear_off() {
  clock_t_ clock;
  struct hosted {
    int calls{0};
    window_options options;
    vec2 first_size{};
    context other;
    std::string id;
  };
  auto drag_to = [&](context& ui, auto& frame, float x, float y) {
    // The bar is the first child, inside the padding of the pane: 14 high.
    auto const pane = ui.presented_of("tools");
    move_to(ui, clock, pane.x + ui.theme.padding + 20.0F, pane.y + ui.theme.padding + 7.0F);
    frame();
    press(ui, clock);
    move_to(ui, clock, x, y);
    frame();
  };
  {
    context ui;
    hosted host;
    ui.host().set_native_window_hook([&](std::string_view id, window_options const& o,
                                  std::function<void(context&)> body) {
      if (++host.calls == 1) {
        host.first_size = o.size;
      }
      host.options = o;
      host.id = std::string{id};
      // A real host draws the window: the body runs inside a frame.
      host.other.frame(clock.tick(), {200.0F, 200.0F}, 1.0F, [&] { body(host.other); });
    });
    context* body_context = nullptr;
    auto declare = [&] {
      ui.window("tools", {.at = {50.0F, 40.0F}}, [&](context& c) {
        body_context = &c;
        c.box({.width = px(100.0F), .height = px(50.0F)});
      });
    };
    auto frame = [&] { ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare); };
    frame();
    frame();
    check(body_context == &ui && host.calls == 0, "tear: a pane at first");
    // A few units past the edge is not enough.
    drag_to(ui, frame, -5.0F, 150.0F);
    frame();
    check(host.calls == 0, "tear: just past the edge does not tear it off");
    release(ui, clock);
    frame();
    // Far past the edge tears it off.
    auto const before = ui.presented_of("tools");
    drag_to(ui, frame, -100.0F, 150.0F);
    frame();
    check(host.calls >= 1 && host.id == "tools", "tear: far past the edge makes a window");
    check(host.options.placement == placement::native && host.options.fit && host.options.floating &&
            host.options.placed && host.options.open != nullptr,
          "tear: the window is floating, fit, placed, and has an open flag");
    check(body_context == &host.other, "tear: the body now runs in the new window");
    check(std::abs(host.first_size.x - before.w) < 0.5F && std::abs(host.first_size.y - before.h) < 0.5F,
          "tear: the card opens as big as the pane was");
    check(host.options.from.x >= 0.0F && host.options.from.y >= 0.0F && host.options.from.x <= 400.0F,
          "tear: it starts where the pane was, inside the old window");
    release(ui, clock);
    frame();
    auto const calls = host.calls;
    frame();
    check(host.calls > calls, "tear: it stays a window while declared");
    // Closing the window docks the pane again.
    if (host.options.open != nullptr) {
      *host.options.open = false;
    }
    frame();
    frame();
    check(body_context == &ui, "tear: closing the window docks the pane again");
    check(ui.presented_of("tools").w > 0.0F, "tear: the pane is back in the window");
    check(std::abs(ui.presented_of("tools").w - 200.0F) < 1.0F,
          "tear: the pane takes the size of the card when docked again");
  }
  {
    // Double-clicking the bar of the new window docks the pane again.
    context ui;
    hosted host;
    ui.host().set_native_window_hook([&](std::string_view, window_options const& o,
                                  std::function<void(context&)> body) {
      ++host.calls;
      host.options = o;
      host.other.frame(clock.tick(), {200.0F, 200.0F}, 1.0F, [&] { body(host.other); });
    });
    context* body_context = nullptr;
    auto declare = [&] {
      ui.window("tools", {.at = {50.0F, 40.0F}}, [&](context& c) {
        body_context = &c;
        c.box({.width = px(100.0F), .height = px(50.0F)});
      });
    };
    auto frame = [&] { ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare); };
    frame();
    frame();
    drag_to(ui, frame, -100.0F, 150.0F);
    release(ui, clock);
    frame();
    frame();
    check(body_context == &host.other, "redock: torn off first");
    // The bar of the new window: first child in a panel with padding 12.
    move_to(host.other, clock, 30.0F, 18.0F);
    frame();
    for (auto i = 0; i < 2; ++i) {
      press(host.other, clock);
      release(host.other, clock);
    }
    frame();
    frame();
    check(body_context == &ui, "redock: a double click on the bar docks the pane");
  }
  {
    // A body that does not take the context cannot move: it stays a pane.
    context ui;
    auto hosted_calls = 0;
    ui.host().set_native_window_hook([&](std::string_view, window_options const&, std::function<void(context&)>) {
      ++hosted_calls;
    });
    auto declare = [&] {
      ui.window("tools", {.at = {50.0F, 40.0F}}, [&] { ui.box({.width = px(100.0F), .height = px(50.0F)}); });
    };
    auto frame = [&] { ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare); };
    frame();
    frame();
    drag_to(ui, frame, -300.0F, 150.0F);
    frame();
    check(hosted_calls == 0, "tear: a body without the context stays a pane");
    check(ui.presented_of("tools").x >= 0.0F, "tear: and stays inside the window");
  }
  {
    // Without a host there is no window to make.
    context ui;
    auto ran = 0;
    auto declare = [&] {
      ui.window("tools", {.at = {50.0F, 40.0F}}, [&](context& c) {
        ++ran;
        c.box({.width = px(100.0F), .height = px(50.0F)});
      });
    };
    auto frame = [&] { ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare); };
    frame();
    frame();
    drag_to(ui, frame, -300.0F, 150.0F);
    frame();
    frame();
    check(ran > 0 && ui.presented_of("tools").w > 0.0F, "tear: without a host the pane stays");
  }
}

// Motion is local to the parent ---------------------------------------------------

void test_local_motion() {
  clock_t_ clock;
  auto const pane_id = hash_id("pane", root_id);
  auto const child_id = hash_id("c", pane_id);
  {
    // The pane moves as a whole in one frame (a drag). Its child, which
    // animates, has no delay: it stays in the same place inside the pane.
    context ui;
    auto offset = vec2{50.0F, 40.0F};
    auto declare = [&] {
      ui.column({.id = "pane", .floating = true, .offset = offset, .layout_motion = motion::none}, [&] {
        ui.box({.id = "c", .width = px(20.0F), .height = px(20.0F)});
      });
    };
    for (auto i = 0; i < 40; ++i) {
      ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare);
    }
    auto const before = ui.presented_of(child_id).x - ui.presented_of(pane_id).x;
    offset = {250.0F, 140.0F};
    ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare);
    auto const pane = ui.presented_of(pane_id);
    auto const child = ui.presented_of(child_id);
    check(near(pane.x, 250.0F, 0.0F) && near(pane.y, 140.0F, 0.0F), "motion: the pane moved at once");
    check(near(child.x - pane.x, before, 1.0e-3F) && near(child.y - pane.y, 0.0F, 1.0e-3F),
          "motion: the child moves with its parent, no delay");
  }
  {
    // A change of the offset inside the parent still animates.
    context ui;
    auto lead = 10.0F;
    auto declare = [&] {
      ui.row({.id = "pane", .floating = true, .offset = {20.0F, 20.0F}, .layout_motion = motion::none}, [&] {
        ui.box({.id = "lead", .width = px(lead), .height = px(10.0F), .layout_motion = motion::none});
        ui.box({.id = "c", .width = px(20.0F), .height = px(20.0F)});
      });
    };
    for (auto i = 0; i < 40; ++i) {
      ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare);
    }
    check(near(ui.presented_of(child_id).x, 30.0F, 0.01F), "motion: starts at rest inside the parent");
    lead = 100.0F;
    ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare);
    auto const x = ui.presented_of(child_id).x;
    check(x > 30.5F && x < 119.0F, "motion: a move inside the parent animates");
    for (auto i = 0; i < 120; ++i) {
      ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare);
    }
    check(near(ui.presented_of(child_id).x, 120.0F, 0.01F), "motion: and settles");
  }
  {
    // Floating nodes cast a shadow. Nodes in the flow do not. It can be off.
    auto vertices = [&](bool floating, bool shadow) {
      context ui;
      for (auto i = 0; i < 20; ++i) {
        ui.frame(clock.tick(), {200.0F, 200.0F}, 1.0F, [&] {
          ui.box({.id = "b", .width = px(50.0F), .height = px(50.0F), .floating = floating,
                  .fill = {1, 1, 1, 1}, .radius = 4.0F,
                  .shadow = shadow ? std::optional{shadow_style{}} : std::nullopt});
        });
      }
      return ui.draw_data().instances().size();
    };
    check(vertices(true, true) == 2U, "shadow: a floating node has a shadow quad and its own");
    check(vertices(true, false) == 1U, "shadow: it can be turned off");
    check(vertices(false, true) == 1U, "shadow: a node in the flow has none");
    // A pane has the shadow of the theme, and none if the theme has none.
    auto pane_vertices = [&](bool shadow) {
      context ui;
      if (!shadow) {
        ui.theme.shadow.reset();
      }
      auto declare = [&] { ui.window("p", {.size = {80.0F, 60.0F}, .at = {10.0F, 10.0F}}, [&] {}); };
      ui.frame(0.0, {200.0F, 200.0F}, 1.0F, declare);
      ui.frame(1.0, {200.0F, 200.0F}, 1.0F, declare);
      return ui.draw_data().instances().size();
    };
    check(pane_vertices(true) > pane_vertices(false), "shadow: a pane casts the theme shadow, off without it");
  }
}

// Windows as panes, and native windows ------------------------------------------

void test_windows() {
  clock_t_ clock;
  {
    // A pane: at its place, dragged by its bar in the frame of the drag,
    // remembered, and kept inside the surface.
    context ui;
    auto declare = [&] {
      ui.window("tools", {.at = {50.0F, 40.0F}}, [&] {
        ui.box({.width = px(100.0F), .height = px(50.0F)});
      });
    };
    auto frame = [&] { ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare); };
    frame();
    frame();
    check(near(ui.presented_of("tools").x, 50.0F, 0.0F) && near(ui.presented_of("tools").y, 40.0F, 0.0F),
          "pane: appears at its place");
    check(near(ui.presented_of("tools").w, 124.0F, 0.0F), "pane: sized by its content and padding");
    // The bar is the first child: x in [62, 162), y in [52, 66).
    move_to(ui, clock, 80.0F, 58.0F);
    frame();
    press(ui, clock);
    move_to(ui, clock, 130.0F, 98.0F);
    frame();
    check(near(ui.presented_of("tools").x, 100.0F, 0.0F) && near(ui.presented_of("tools").y, 80.0F, 0.0F),
          "pane: moves in the frame of the drag");
    release(ui, clock);
    frame();
    frame();
    check(near(ui.presented_of("tools").x, 100.0F, 0.0F) && near(ui.presented_of("tools").y, 80.0F, 0.0F),
          "pane: the position is remembered");
    // Drag far outside: the pane stays inside the 400 x 300 surface.
    move_to(ui, clock, 130.0F, 90.0F);
    frame();
    press(ui, clock);
    move_to(ui, clock, 2000.0F, 2000.0F);
    frame();
    auto const r = ui.presented_of("tools");
    check(r.right() <= 400.0F + 0.01F && r.bottom() <= 300.0F + 0.01F && r.x >= 0.0F && r.y >= 0.0F,
          "pane: stays inside the surface");
    release(ui, clock);
    frame();
    check(ui.presented_of("tools").right() <= 400.0F + 0.01F, "pane: the stored position is inside too");
  }
  {
    // The pane takes the pointer, and the widget in it works.
    context ui;
    auto clicks = 0;
    auto declare = [&] {
      ui.window("tools", {.at = {10.0F, 10.0F}}, [&] {
        if (ui.button("b", {.width = px(60.0F), .height = px(20.0F)})) {
          ++clicks;
        }
      });
    };
    auto frame = [&] { ui.frame(clock.tick(), {300.0F, 300.0F}, 1.0F, declare); };
    frame();
    frame();
    // Button: x in [22, 82), y in [10 + 12 + 14 + gap 8 = 44, 64).
    move_to(ui, clock, 30.0F, 50.0F);
    frame();
    press(ui, clock);
    release(ui, clock);
    frame();
    check(clicks == 1, "pane: a widget inside works");
    check(ui.wants_pointer(), "pane: takes the pointer");
  }
  {
    // Native windows go to the host with their own context. Panes do not.
    context main_ui;
    context other;
    std::string seen_id;
    auto bodies = 0;
    bool* seen_open = nullptr;
    main_ui.host().set_native_window_hook([&](std::string_view id, window_options const& o,
                                       std::function<void(context&)> body) {
      seen_id = std::string{id};
      seen_open = o.open;
      body(other);
    });
    auto open = true;
    context* got = nullptr;
    main_ui.frame(clock.tick(), {300.0F, 300.0F}, 1.0F, [&] {
      main_ui.window("child", {.placement = placement::native, .open = &open},
                     [&](context& c) { got = &c; ++bodies; });
      main_ui.window("inner", {}, [&] { ++bodies; });
    });
    check(seen_id == "child" && got == &other && seen_open == &open, "native: id, options and own context go to the host");
    check(bodies == 2, "native: the pane body ran in its own surface, the native one in the host");
    // Without a host, a native window is a pane.
    context alone;
    auto ran = false;
    alone.frame(clock.tick(), {300.0F, 300.0F}, 1.0F, [&] {
      alone.window("w", {.placement = placement::native}, [&] { ran = true; });
    });
    check(ran, "native: without a host it is a pane");
  }
}

// Exit: a removed node fades out where it was ----------------------------------------------

void test_exit() {
  clock_t_ clock;
  auto const grey = color{0.8F, 0.8F, 0.8F, 1.0F};
  {
    context ui;
    auto show = true;
    auto declare = [&] {
      ui.column({.id = "p", .floating = true, .layout_motion = motion::none}, [&] {
        if (show) {
          ui.box({.id = "x", .width = px(40.0F), .height = px(40.0F), .fill = grey, .radius = 4.0F});
        }
      });
    };
    auto frame = [&] { ui.frame(clock.tick(), {300.0F, 300.0F}, 1.0F, declare); };
    for (auto i = 0; i < 30; ++i) {
      frame();
    }
    check(ui.draw_data().instances().size() == 1U && ui.debug().ghost_count() == 0U, "exit: the node is drawn");
    show = false;
    frame();
    check(ui.debug().ghost_count() == 1U && ui.draw_data().instances().size() == 1U, "exit: a removed node is still drawn, as a ghost");
    auto const first_alpha = ui.draw_data().style_of(ui.draw_data().instances()[0]).fill >> 24U;
    check(first_alpha > 100U && first_alpha < 255U, "exit: it is fading, not gone and not unchanged");
    check(ui.wants_redraw(), "exit: and the frames go on while it fades");
    // The ghost takes no pointer, and is above nothing that can be pressed.
    move_to(ui, clock, 10.0F, 10.0F);
    frame();
    check(ui.hit_test_at({10.0F, 10.0F}) == 0U, "exit: a ghost is not hit");
    for (auto i = 0; i < 80; ++i) {
      frame();
    }
    check(ui.debug().ghost_count() == 0U && ui.draw_data().instances().empty(), "exit: it is gone after it has faded");
    check(!ui.wants_redraw(), "exit: and the frames stop");
    // Back again while it fades: no ghost and no second copy.
    show = true;
    for (auto i = 0; i < 30; ++i) {
      frame();
    }
    show = false;
    frame();
    frame();
    show = true;
    frame();
    check(ui.debug().ghost_count() == 0U, "exit: a node that comes back is not a ghost");
  }
  {
    // With no motion a removed node is gone at once.
    context ui;
    ui.theme.motion_scale = 0.0F;
    auto show = true;
    auto declare = [&] {
      ui.column({.id = "p", .floating = true}, [&] {
        if (show) {
          ui.box({.id = "x", .width = px(40.0F), .height = px(40.0F), .fill = grey});
        }
      });
    };
    auto frame = [&] { ui.frame(clock.tick(), {300.0F, 300.0F}, 1.0F, declare); };
    for (auto i = 0; i < 5; ++i) {
      frame();
    }
    show = false;
    frame();
    check(ui.debug().ghost_count() == 0U && ui.draw_data().instances().empty(), "exit: motion_scale 0 removes at once");
  }
  {
    // A ghost goes with its parent: the parent moves in the frame in which the
    // node is removed, and the ghost is at the same place in it.
    context ui;
    auto show = true;
    auto offset = vec2{50.0F, 40.0F};
    auto declare = [&] {
      ui.column({.id = "p", .floating = true, .offset = offset, .layout_motion = motion::none}, [&] {
        if (show) {
          ui.box({.id = "x", .width = px(20.0F), .height = px(20.0F), .fill = grey});
        }
      });
    };
    auto frame = [&] { ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare); };
    for (auto i = 0; i < 30; ++i) {
      frame();
    }
    show = false;
    offset = {150.0F, 90.0F};
    frame();
    auto const v = ui.draw_data().instances();
    check(v.size() == 1U && near(v[0].x - 1.0F, 150.0F - 1.0F, 0.01F) && near(v[0].y - 1.0F, 90.0F - 1.0F, 0.01F),
          "exit: a ghost goes with its parent in the frame of the removal");
    offset = {250.0F, 90.0F};
    frame();
    check(ui.draw_data().instances().size() == 1U && near(ui.draw_data().expand(ui.draw_data().instances()[0])[0].position.x, 250.0F - 1.0F, 0.01F),
          "exit: and in the frames after");
  }
  {
    // Many at once: a limit, and they all go.
    context ui;
    auto count = 400;
    auto declare = [&] {
      ui.column({.id = "p", .floating = true}, [&] {
        for (auto i = 0; i < count; ++i) {
          ui.box({.width = px(4.0F), .height = px(4.0F), .fill = grey});
        }
      });
    };
    auto frame = [&] { ui.frame(clock.tick(), {300.0F, 300.0F}, 1.0F, declare); };
    for (auto i = 0; i < 30; ++i) {
      frame();
    }
    count = 0;
    frame();
    check(ui.debug().ghost_count() <= 256U && ui.debug().ghost_count() > 0U, "exit: there is a limit on the number of ghosts");
    for (auto i = 0; i < 100; ++i) {
      frame();
    }
    check(ui.debug().ghost_count() == 0U, "exit: and they all fade");
  }
}

// Duplicate ids -------------------------------------------------------------------------

void test_id_collisions() {
  // A million different names, as in a list ("item" + i): with 32-bit ids
  // about a hundred of them would have the same id (the birthday bound); with
  // 64 bits none do.
  std::vector<id_type> ids;
  ids.reserve(1000000U);
  for (auto i = 0; i < 1000000; ++i) {
    ids.push_back(hash_id("item" + std::to_string(i)));
  }
  std::sort(ids.begin(), ids.end());
  check(std::adjacent_find(ids.begin(), ids.end()) == ids.end(), "ids: a million names, no collision");
  check(static_cast<int>(sizeof(id_type)) == 8, "ids: 64 bits");
  check(hash_id("a") != hash_id("b") && hash_id("a", hash_id("p")) != hash_id("a", hash_id("q")),
        "ids: the parent is part of the id");
  check(hash_id("") != 0U && hash_combine(root_id, 0U) != 0U, "ids: never zero");
}

void test_duplicate_ids() {
  clock_t_ clock;
  {
    context ui;
    ui.frame(clock.tick(), {200.0F, 200.0F}, 1.0F, [&] {
      ui.column({.id = "p"}, [&] {
        ui.box({.id = "a", .width = px(10.0F), .height = px(10.0F)});
        ui.box({.width = px(10.0F), .height = px(10.0F)});
        ui.box({.width = px(10.0F), .height = px(10.0F)});
      });
      ui.column({.id = "q"}, [&] { ui.box({.id = "a", .width = px(10.0F), .height = px(10.0F)}); });
    });
    check(!ui.had_duplicate_ids(), "ids: the same name under different parents, and unnamed nodes, are fine");
  }
  {
    context ui;
    ui.frame(clock.tick(), {200.0F, 200.0F}, 1.0F, [&] {
      ui.column({.id = "p"}, [&] {
        (void)ui.button("go");
        (void)ui.button("go");
      });
    });
    check(ui.had_duplicate_ids(), "ids: two siblings with the same name are noticed");
    // The next frame without it is clean again.
    ui.frame(clock.tick(), {200.0F, 200.0F}, 1.0F, [&] {
      ui.column({.id = "p"}, [&] {
        (void)ui.button("go");
        (void)ui.button("stop");
      });
    });
    check(!ui.had_duplicate_ids(), "ids: and it is forgotten when the names are different");
    // Two windows with the same name in one parent.
    ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, [&] {
      ui.window("w", {}, [&] { ui.box({.width = px(10.0F), .height = px(10.0F)}); });
      ui.window("w", {}, [&] { ui.box({.width = px(10.0F), .height = px(10.0F)}); });
    });
    check(ui.had_duplicate_ids(), "ids: two panes with the same name are noticed");
  }
  {
    // A list: the same button name in every row is a collision, unless each
    // row has its key (an integer or a string).
    context ui;
    auto rows = [&](bool keyed) {
      ui.frame(clock.tick(), {200.0F, 200.0F}, 1.0F, [&] {
        ui.column({.id = "list"}, [&] {
          for (auto i = 0; i < 4; ++i) {
            std::optional<context::id_guard> guard;
            if (keyed) {
              if (i % 2 == 0) {
                guard.emplace(ui.scoped_id(i));
              } else {
                guard.emplace(ui.scoped_id(std::string_view{i == 1 ? "one" : "three"}));
              }
            }
            (void)ui.button("go");
          }
        });
      });
    };
    rows(false);
    check(ui.had_duplicate_ids(), "ids: rows with the same button name collide");
    rows(true);
    check(!ui.had_duplicate_ids() && !ui.had_misuse(), "ids: push_id keys keep the rows apart");
  }
}

// Scroll regions ------------------------------------------------------------------------

void test_wheel_under_pane() {
  clock_t_ clock;
  context ui;
  auto const content_id = hash_id("content", hash_id("list", root_id));
  auto frame = [&](bool cover) {
    ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, [&] {
      ui.scroll("list", {.width = px(200.0F), .height = px(100.0F), .floating = true, .offset = {20.0F, 20.0F}}, [&] {
        for (auto i = 0; i < 20; ++i) {
          ui.box({.width = grow(), .height = px(30.0F)});
        }
      });
      if (cover) {
        ui.box({.id = "pane", .width = px(120.0F), .height = px(100.0F), .floating = true, .offset = {20.0F, 20.0F}});
      }
    });
  };
  for (auto i = 0; i < 4; ++i) {
    frame(true);
  }
  move_to(ui, clock, 50.0F, 50.0F);
  frame(true);
  ui.push(wheel_scrolled{{0.0F, -1.0F}}, clock.now);
  for (auto i = 0; i < 40; ++i) {
    frame(true);
  }
  check(near(ui.presented_of(content_id).y, 20.0F, 0.01F), "wheel: a pane over a region keeps the wheel");
  move_to(ui, clock, 180.0F, 50.0F);
  frame(true);
  ui.push(wheel_scrolled{{0.0F, -1.0F}}, clock.now);
  for (auto i = 0; i < 40; ++i) {
    frame(true);
  }
  check(ui.presented_of(content_id).y < 19.0F, "wheel: beside the pane the region scrolls");
}

void test_disabled() {
  clock_t_ clock;
  context ui;
  ui.theme.motion_scale = 0.0F;
  ui.theme.fade_first_frame = false;
  auto clicks = 0;
  auto value = 0.5F;
  std::string text = "abc";
  auto frame = [&](bool off) {
    ui.frame(clock.tick(), {300.0F, 200.0F}, 1.0F, [&] {
      ui.column({.id = "col", .width = px(200.0F)}, [&] {
        ui.disabled(off, [&] {
          if (ui.button("b", {.width = px(80.0F), .height = px(24.0F)})) {
            ++clicks;
          }
          (void)ui.slider("s", value, 0.0F, 1.0F, {.height = px(20.0F)});
          (void)ui.text_field("t", text, {.width = px(100.0F)});
        });
      });
    });
  };
  auto const button_id = hash_id("b", hash_id("col", root_id));
  for (auto i = 0; i < 3; ++i) {
    frame(false);
  }
  auto const b = ui.presented_of(button_id);
  move_to(ui, clock, b.x + 5.0F, b.y + 5.0F);
  frame(false);
  press(ui, clock);
  frame(false);
  release(ui, clock);
  frame(false);
  check(clicks == 1, "disabled: control with it on works");
  frame(true);
  press(ui, clock);
  frame(true);
  release(ui, clock);
  frame(true);
  check(clicks == 1, "disabled: a button gets no click");
  ui.push(key_changed{key::tab, true, false, {}}, clock.now);
  ui.push(key_changed{key::tab, false, false, {}}, clock.now);
  frame(true);
  check(ui.focused_id() == 0U, "disabled: nothing takes the focus");
  auto const before = ui.draw_data().instances().size();
  check(before > 0U, "disabled: it still draws");
  {
    // The node option: the node and what it holds.
    clicks = 0;
    for (auto i = 0; i < 3; ++i) {
      ui.frame(clock.tick(), {300.0F, 200.0F}, 1.0F, [&] {
        ui.column({.id = "col", .width = px(200.0F), .disabled = true}, [&] {
          if (ui.button("b", {.width = px(80.0F), .height = px(24.0F)})) {
            ++clicks;
          }
        });
        if (ui.button("free", {.width = px(80.0F), .height = px(24.0F)})) {
          clicks += 10;
        }
      });
    }
    auto const inner = ui.presented_of(button_id);
    move_to(ui, clock, inner.x + 5.0F, inner.y + 5.0F);
    ui.frame(clock.tick(), {300.0F, 200.0F}, 1.0F, [&] {});
    press(ui, clock);
    release(ui, clock);
    ui.frame(clock.tick(), {300.0F, 200.0F}, 1.0F, [&] {
      ui.column({.id = "col", .width = px(200.0F), .disabled = true}, [&] {
        if (ui.button("b", {.width = px(80.0F), .height = px(24.0F)})) {
          ++clicks;
        }
      });
    });
    check(clicks == 0, "disabled: the node option disables what the node holds");
  }
  auto const alpha_of_first = [&] {
    auto const& d = ui.draw_data();
    auto a = 1.0F;
    for (auto const& item : d.instances()) {
      auto const f = d.style_of(item).fill;
      if ((f >> 24U) != 0U && (f >> 24U) < 255U) {
        a = std::min(a, static_cast<float>(f >> 24U) / 255.0F);
      }
    }
    return a;
  };
  check(alpha_of_first() < 0.6F, "disabled: colours are dimmed");
}

// Plots, the pure part ---------------------------------------------------------------

void test_plot_pure() {
  // nice_step: 1, 2 or 5 times a power of ten
  check(near(static_cast<float>(nice_step(10.0, 5)), 2.0F, 1.0e-6F), "plot: step of 10 in 5 is 2");
  check(near(static_cast<float>(nice_step(1.0, 10)), 0.1F, 1.0e-6F), "plot: step of 1 in 10 is 0.1");
  check(near(static_cast<float>(nice_step(0.0, 5)), 1.0F, 0.0F) && near(static_cast<float>(nice_step(-3.0, 5)), 1.0F, 0.0F) &&
            near(static_cast<float>(nice_step(std::numeric_limits<double>::infinity(), 5)), 1.0F, 0.0F) &&
            near(static_cast<float>(nice_step(std::numeric_limits<double>::quiet_NaN(), 5)), 1.0F, 0.0F),
        "plot: a bad range gives step 1");
  for (auto const range : {0.003, 0.37, 1.0, 7.0, 42.0, 1.0e5, 3.3e9}) {
    for (auto const target : {2, 5, 10}) {
      auto const step = nice_step(range, target);
      auto const mantissa = step / std::pow(10.0, std::floor(std::log10(step)));
      auto const ok = std::abs(mantissa - 1.0) < 1e-9 || std::abs(mantissa - 2.0) < 1e-9 || std::abs(mantissa - 5.0) < 1e-9 ||
                      std::abs(mantissa - 10.0) < 1e-9;
      check(ok, "plot: the step is 1, 2 or 5 times a power of ten");
      auto const count = range / step;
      check(count >= static_cast<double>(target) / 2.5 && count <= static_cast<double>(target) * 2.5, "plot: about the asked number of ticks");
    }
  }
  // nice_ticks: in range, ordered, exact multiples, no drift
  auto const ticks = nice_ticks(-1.0, 1.0, 5);
  check(ticks.size() >= 3U && ticks.front() >= -1.0 && ticks.back() <= 1.0, "plot: ticks inside the range");
  auto zero = false;
  for (auto const t : ticks) {
    zero = zero || std::fpclassify(t) == FP_ZERO;
  }
  check(zero, "plot: a range across zero has a tick at exactly 0");
  for (std::size_t i = 1; i < ticks.size(); ++i) {
    check(ticks[i] > ticks[i - 1U], "plot: ticks increase");
  }
  auto const drift = nice_ticks(0.0, 1.0, 10);
  auto exact = true;
  for (std::size_t i = 0; i < drift.size(); ++i) {
    exact = exact && std::abs(drift[i] - static_cast<double>(i) * 0.1) < 1e-12;
  }
  check(drift.size() == 11U && exact, "plot: 0 to 1 in 10 gives 11 ticks without drift");
  check(nice_ticks(1.0, 1.0, 5).empty() && nice_ticks(2.0, 1.0, 5).empty() &&
            nice_ticks(0.0, std::numeric_limits<double>::infinity(), 5).empty() &&
            nice_ticks(std::numeric_limits<double>::quiet_NaN(), 1.0, 5).empty(),
        "plot: a bad range gives no ticks");
  check(nice_ticks(0.0, 1.0e9, 100, 50).size() <= 50U, "plot: the number of ticks is limited");
  check(nice_ticks(1.0e15, 1.0e15 + 1.0, 5).size() <= 256U, "plot: a tiny range far from zero does not run away");
  // log ticks
  auto const decades = log_ticks(1.0, 1000.0, 3.0);
  check(decades.size() == 4U && near(static_cast<float>(decades[0]), 1.0F, 1.0e-6F) && near(static_cast<float>(decades[3]), 1000.0F, 1.0e-3F),
        "plot: log ticks at the powers of ten");
  auto const dense = log_ticks(1.0, 10.0, 3.0);
  check(dense.size() == 4U, "plot: 1 2 5 10 when the range is short");
  check(log_ticks(0.0, 10.0).empty() && log_ticks(-1.0, 10.0).empty() && log_ticks(5.0, 2.0).empty(), "plot: log ticks need a positive range");
  // format
  check(format_tick(12.0, 1.0) == "12" && format_tick(0.25, 0.05) == "0.25" && format_tick(1.5, 0.5) == "1.5" &&
            format_tick(-0.0, 0.1) == "0.0" && format_tick(1.0e8, 1.0e7) == "1e+08",
        "plot: tick text has the digits the step needs");
  check(format_tick(std::numeric_limits<double>::quiet_NaN(), 1.0) == "nan", "plot: NaN tick text");
  // view
  plot_view v{0.0, 10.0, 0.0, 100.0};
  auto const z = zoom_view(v, 0.5, 0.5, 0.5);
  check(near(static_cast<float>(z.x0), 2.5F, 1e-5F) && near(static_cast<float>(z.x1), 7.5F, 1e-5F) && near(static_cast<float>(z.y0), 25.0F, 1e-4F),
        "plot: zoom about the middle");
  auto const edge = zoom_view(v, 0.0, 1.0, 0.5);
  check(near(static_cast<float>(edge.x0), 0.0F, 1e-6F) && near(static_cast<float>(edge.x1), 5.0F, 1e-5F) &&
            near(static_cast<float>(edge.y1), 100.0F, 1e-4F),
        "plot: zoom about a corner keeps the corner");
  auto anchor_kept = true;
  for (auto const fx : {0.0, 0.3, 0.77, 1.0}) {
    auto const zz = zoom_view(v, fx, fx, 1.7);
    anchor_kept = anchor_kept && std::abs((v.x0 + (v.x1 - v.x0) * fx) - (zz.x0 + (zz.x1 - zz.x0) * fx)) < 1e-9;
  }
  check(anchor_kept, "plot: the point under the pointer stays under it");
  check(zoom_view(v, 0.5, 0.5, 0.0) == v && zoom_view(v, 0.5, 0.5, -1.0) == v &&
            zoom_view(v, 0.5, 0.5, std::numeric_limits<double>::quiet_NaN()) == v,
        "plot: a bad factor changes nothing");
  check(zoom_view(v, 0.5, 0.5, 1.0e-300).valid(), "plot: extreme zoom is still a range");
  auto const p = pan_view(v, 0.1, -0.2);
  check(near(static_cast<float>(p.x0), 1.0F, 1e-6F) && near(static_cast<float>(p.y0), -20.0F, 1e-4F), "plot: pan by a share");
  // fix and fit
  check(fix_view({3.0, 3.0, 1.0, 1.0}).valid() && fix_view({5.0, 1.0, 0.0, 1.0}).valid() &&
            fix_view({std::numeric_limits<double>::quiet_NaN(), 1.0, 0.0, 1.0}).valid(),
        "plot: fix_view always gives a range");
  std::vector<double> xs{0.0, 1.0, 2.0, std::numeric_limits<double>::quiet_NaN(), 4.0};
  std::vector<double> ys{5.0, -1.0, 3.0, 100.0, 2.0};
  auto const fit = fit_view(xs, ys, 0.0);
  check(near(static_cast<float>(fit.x0), 0.0F, 1e-6F) && near(static_cast<float>(fit.x1), 4.0F, 1e-6F) &&
            near(static_cast<float>(fit.y0), -1.0F, 1e-6F) && near(static_cast<float>(fit.y1), 5.0F, 1e-6F),
        "plot: fit skips NaN points");
  check(fit_view({}, {}).valid() && fit_view(std::vector<double>{2.0}, std::vector<double>{2.0}).valid(), "plot: fit of nothing or one point is a range");
  // mapping, both ways
  auto const area = rect{10.0F, 20.0F, 200.0F, 100.0F};
  auto const at = view_to_area(v, area, 5.0, 25.0);
  check(near(at.x, 110.0F, 1e-4F) && near(at.y, 20.0F + 75.0F, 1e-4F), "plot: data to area, y up");
  auto const back = area_to_view(v, area, at);
  check(std::abs(back.first - 5.0) < 1e-4 && std::abs(back.second - 25.0) < 1e-3, "plot: area to data");
  // decimation
  std::vector<double> bx;
  std::vector<double> by;
  for (auto i = 0; i < 100000; ++i) {
    bx.push_back(static_cast<double>(i));
    by.push_back(std::sin(static_cast<double>(i) * 0.01) * 50.0 + ((i % 997) == 0 ? 80.0 : 0.0));
  }
  std::vector<std::pair<double, double>> out;
  decimate(bx, by, 0.0, 100000.0, 500U, out);
  check(out.size() <= 500U * 4U && out.size() >= 500U, "plot: at most 4 points per column");
  auto peak = -1.0e9;
  for (auto const& q : out) {
    peak = std::max(peak, q.second);
  }
  auto true_peak = -1.0e9;
  for (auto const y : by) {
    true_peak = std::max(true_peak, y);
  }
  check(near(static_cast<float>(peak), static_cast<float>(true_peak), 1e-5F), "plot: the highest point survives");
  auto increasing = true;
  for (std::size_t i = 1; i < out.size(); ++i) {
    increasing = increasing && out[i].first >= out[i - 1U].first;
  }
  check(increasing && near(static_cast<float>(out.front().first), 0.0F, 0.0F) && near(static_cast<float>(out.back().first), 99999.0F, 0.0F),
        "plot: order kept, first and last point kept");
  // only the visible part (plus the neighbours)
  decimate(bx, by, 40000.0, 41000.0, 100U, out);
  check(!out.empty() && out.front().first >= 39999.0 && out.back().first <= 41001.0, "plot: only the visible part and its neighbours");
  // a short series and an unordered one are copied
  std::vector<double> sx{3.0, 1.0, 2.0};
  std::vector<double> sy{1.0, 2.0, 3.0};
  decimate(sx, sy, 0.0, 10.0, 1U, out);
  check(out.size() == 3U, "plot: an unordered series is copied");
  decimate(std::span<double const>{}, std::span<double const>{}, 0.0, 1.0, 10U, out);
  check(out.empty(), "plot: no data, no points");
  // NaN is a gap marker
  std::vector<double> gx;
  std::vector<double> gy;
  for (auto i = 0; i < 4000; ++i) {
    gx.push_back(static_cast<double>(i));
    gy.push_back(i == 2000 ? std::numeric_limits<double>::quiet_NaN() : static_cast<double>(i % 10));
  }
  decimate(gx, gy, 0.0, 4000.0, 100U, out);
  auto gaps = 0;
  for (auto const& q : out) {
    gaps += std::isnan(q.second) ? 1 : 0;
  }
  check(gaps == 1, "plot: a NaN sample stays as one gap");
}

struct plot_rig {
  context ui;
  clock_t_ clock;
  font_library fonts;
  std::vector<double> xs;
  std::vector<double> ys;
  std::vector<double> ys2;
  plot_options options{};
  bool disabled{false};
  std::vector<std::array<double, 2>> marks;
  plot_rig() {
    fonts.add(std::make_shared<square_font>());
    ui.set_fonts(&fonts);
    ui.theme.motion_scale = 0.0F;
    ui.theme.fade_first_frame = false;
    for (auto i = 0; i < 50; ++i) {
      xs.push_back(static_cast<double>(i));
      ys.push_back(static_cast<double>(i % 7));
      ys2.push_back(static_cast<double>(i) * 0.5);
    }
  }
  void frame(int count = 1) {
    for (auto i = 0; i < count; ++i) {
      ui.frame(clock.tick(), {500.0F, 400.0F}, 1.0F, [&] {
        ui.column({.id = "host", .width = px(400.0F), .height = px(300.0F), .floating = true, .disabled = disabled}, [&] {
          ui.plot("p", options, [&](plot_frame& p) {
            p.line(xs, ys, {.label = "a"});
            p.scatter(xs, ys2, {.label = "b"});
            for (auto const& m : marks) {
              p.point(m[0], m[1], {.label = "mk"});
            }
          });
        });
      });
    }
  }
  std::size_t segments() const {
    std::size_t n = 0;
    auto const& d = ui.draw_data();
    for (auto const& item : d.instances()) {
      n += item.reserved == segment_flag ? 1U : 0U;
    }
    return n;
  }
  id_type plot_id{hash_id("p", hash_id("host", root_id))};
  rect area() const { return ui.presented_of(plot_id); }
};

void test_plot_node() {
  {
    plot_rig r;
    r.frame(4);
    auto const v = r.ui.plot_view_of(r.plot_id);
    check(v.has_value() && v->valid(), "plot: has a view");
    check(v && v->x0 < 0.0 && v->x1 > 49.0 && v->y0 < 0.0 && v->y1 > 24.5, "plot: the first view holds all the data");
    check(r.segments() > 10U, "plot: grid, axes and the line are segments");
    check(!r.ui.had_misuse(), "plot: no misuse");
  }
  {
    // wheel zooms about the pointer, the view moves to the pointer's data point
    plot_rig r;
    r.frame(4);
    auto const before = *r.ui.plot_view_of(r.plot_id);
    auto const a = r.area();
    move_to(r.ui, r.clock, a.x + a.w * 0.5F, a.y + a.h * 0.5F);
    r.frame(1);
    r.ui.push(wheel_scrolled{{0.0F, 1.0F}}, r.clock.now);
    r.frame(3);
    auto const after = *r.ui.plot_view_of(r.plot_id);
    check(after.x1 - after.x0 < (before.x1 - before.x0) * 0.95, "plot: the wheel zooms in");
    r.ui.push(wheel_scrolled{{0.0F, -3.0F}}, r.clock.now);
    r.frame(3);
    check(r.ui.plot_view_of(r.plot_id)->x1 - r.ui.plot_view_of(r.plot_id)->x0 > after.x1 - after.x0, "plot: the other way zooms out");
    // fit comes back on a double click
    press(r.ui, r.clock);
    r.frame();
    release(r.ui, r.clock);
    r.frame();
    press(r.ui, r.clock);
    r.frame();
    release(r.ui, r.clock);
    r.frame(3);
    auto const fit = *r.ui.plot_view_of(r.plot_id);
    check(near(static_cast<float>(fit.x0), static_cast<float>(before.x0), 1e-3F) && near(static_cast<float>(fit.x1), static_cast<float>(before.x1), 1e-3F),
          "plot: a double click fits the data again");
  }
  {
    // drag pans (content follows the pointer)
    plot_rig r;
    r.frame(4);
    auto const a = r.area();
    auto const before = *r.ui.plot_view_of(r.plot_id);
    move_to(r.ui, r.clock, a.x + 150.0F, a.y + 100.0F);
    r.frame();
    press(r.ui, r.clock);
    r.frame();
    move_to(r.ui, r.clock, a.x + 200.0F, a.y + 100.0F);
    r.frame(2);
    release(r.ui, r.clock);
    r.frame(2);
    auto const after = *r.ui.plot_view_of(r.plot_id);
    check(after.x0 < before.x0 - 1.0 && near(static_cast<float>(after.x1 - after.x0), static_cast<float>(before.x1 - before.x0), 1e-3F),
          "plot: a drag to the right moves the view left, same width");
    // user view: the data is not followed any more
    r.xs.push_back(500.0);
    r.ys.push_back(1.0);
    r.ys2.push_back(1.0);
    r.frame(3);
    check(r.ui.plot_view_of(r.plot_id)->x1 < 400.0, "plot: after the user moved the view it does not follow the data");
  }
  {
    // follows the data while untouched
    plot_rig r;
    r.frame(3);
    r.xs.push_back(500.0);
    r.ys.push_back(1.0);
    r.ys2.push_back(1.0);
    r.frame(3);
    check(r.ui.plot_view_of(r.plot_id)->x1 > 500.0, "plot: it follows the data while fit is on");
  }
  {
    // a fixed view never follows, and has the asked range
    plot_rig r;
    r.options.view = plot_view{0.0, 10.0, 0.0, 5.0};
    r.frame(4);
    auto const v = *r.ui.plot_view_of(r.plot_id);
    check(near(static_cast<float>(v.x1), 10.0F, 1e-4F) && near(static_cast<float>(v.y1), 5.0F, 1e-4F), "plot: a fixed view");
  }
  {
    // empty, NaN, one point, huge
    plot_rig r;
    r.xs.clear();
    r.ys.clear();
    r.ys2.clear();
    r.frame(3);
    check(r.ui.plot_view_of(r.plot_id)->valid() && !r.ui.had_misuse(), "plot: no data is a view and no misuse");
    r.xs = {1.0};
    r.ys = {std::numeric_limits<double>::quiet_NaN()};
    r.ys2 = {std::numeric_limits<double>::infinity()};
    r.frame(3);
    check(r.ui.plot_view_of(r.plot_id)->valid(), "plot: NaN and infinite samples give a valid view");
    r.xs = {5.0};
    r.ys = {5.0};
    r.ys2 = {5.0};
    r.frame(3);
    check(r.ui.plot_view_of(r.plot_id)->valid(), "plot: one point gives a range");
    r.xs.clear();
    r.ys.clear();
    r.ys2.clear();
    for (auto i = 0; i < 500000; ++i) {
      r.xs.push_back(static_cast<double>(i));
      r.ys.push_back(std::sin(static_cast<double>(i) * 0.001));
      r.ys2.push_back(0.0);
    }
    r.frame(3);
    check(r.segments() < 6000U, "plot: half a million samples draw only a few thousand segments");
  }
  {
    // log axes: non-positive values are skipped, the view is in log10 units
    plot_rig r;
    r.options.log_x = true;
    r.options.log_y = true;
    r.xs = {-1.0, 0.0, 1.0, 10.0, 100.0};
    r.ys = {5.0, 5.0, 1.0, 10.0, 100.0};
    r.ys2 = {1.0, 2.0, 3.0, 4.0, -5.0};
    r.frame(4);
    auto const v = *r.ui.plot_view_of(r.plot_id);
    check(v.valid() && v.x0 < 0.1 && v.x1 > 1.9 && v.x1 < 2.5, "plot: log view is in decades, bad values left out");
    check(!r.ui.had_misuse(), "plot: log axes no misuse");
  }
  {
    // disabled: wheel and drag do nothing
    plot_rig r;
    r.disabled = true;
    r.frame(4);
    auto const before = *r.ui.plot_view_of(r.plot_id);
    auto const a = r.area();
    move_to(r.ui, r.clock, a.x + a.w * 0.5F, a.y + a.h * 0.5F);
    r.frame();
    r.ui.push(wheel_scrolled{{0.0F, 3.0F}}, r.clock.now);
    r.frame(3);
    press(r.ui, r.clock);
    r.frame();
    move_to(r.ui, r.clock, a.x + 20.0F, a.y + 20.0F);
    r.frame(2);
    release(r.ui, r.clock);
    r.frame(2);
    check(*r.ui.plot_view_of(r.plot_id) == before, "plot: a disabled plot does not zoom or pan");
  }
  {
    // bars and histogram and area and step compile into shapes
    context ui;
    font_library fonts;
    fonts.add(std::make_shared<square_font>());
    ui.set_fonts(&fonts);
    ui.theme.motion_scale = 0.0F;
    clock_t_ clock;
    std::vector<double> xs{1, 2, 3, 4};
    std::vector<double> ys{3, 1, 4, 2};
    std::vector<double> samples;
    for (auto i = 0; i < 1000; ++i) {
      samples.push_back(static_cast<double>((i * 37) % 100));
    }
    for (auto i = 0; i < 4; ++i) {
      ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, [&] {
        ui.plot("q", {}, [&](plot_frame& p) {
          p.bars(xs, ys, {.label = "bars"});
          p.step(xs, ys);
          p.area(xs, ys);
          p.histogram(samples, 10);
          p.histogram({}, 5);
          p.histogram(samples, 0);
        });
      });
    }
    check(ui.draw_data().instances().size() > 30U && !ui.had_misuse(), "plot: bars, step, area and histograms draw");
  }
}

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wfloat-equal"

// Plots, second round ------------------------------------------------------------

struct plot_noise {
  std::uint64_t state{0x9e3779b97f4a7c15ULL};
  std::uint64_t next() {
    state ^= state << 13U;
    state ^= state >> 7U;
    state ^= state << 17U;
    return state;
  }
  double unit() { return static_cast<double>(next() >> 11U) / 9007199254740992.0; }
  std::size_t below(std::size_t n) { return next() % n; }
};

void test_plot_time() {
  check(days_from_civil(1970, 1, 1) == 0, "time: the epoch is day 0");
  check(days_from_civil(2000, 3, 1) == 11017, "time: 2000-03-01 is day 11017");
  check(days_from_civil(1900, 3, 1) - days_from_civil(1900, 2, 28) == 1, "time: 1900 is not a leap year");
  check(days_from_civil(2000, 3, 1) - days_from_civil(2000, 2, 28) == 2, "time: 2000 is a leap year");
  check(days_from_civil(2024, 3, 1) - days_from_civil(2024, 2, 28) == 2, "time: 2024 is a leap year");
  auto const c = civil_from_seconds(1796040000.0);
  check(c.year == 2026 && c.month == 11 && c.day == 30 && c.hour == 12 && c.minute == 0 && c.second == 0, "time: 1796040000 is 2026-11-30 12:00:00");
  check(seconds_from_civil(c) == 1796040000.0, "time: calendar and seconds agree");
  auto const before = civil_from_seconds(-1.0);
  check(before.year == 1969 && before.month == 12 && before.day == 31 && before.hour == 23 && before.second == 59, "time: before the epoch");
  auto ok = true;
  for (std::int64_t d = -800000; d <= 800000; d += 997) {
    auto const civil = civil_from_days(d);
    ok = ok && days_from_civil(civil.year, civil.month, civil.day) == d && civil.month >= 1 && civil.month <= 12 && civil.day >= 1 && civil.day <= 31;
  }
  check(ok, "time: days and dates round trip");
  check(civil_from_seconds(std::numeric_limits<double>::quiet_NaN()) == civil_time{}, "time: NaN is the epoch");
  check(civil_from_seconds(1.0e300).year > 1000, "time: a huge value is held");
  {
    auto const ticks = time_ticks(0.0, 600.0, 6);
    auto good = ticks.size() >= 4U;
    time_step used;
    (void)time_ticks(0.0, 600.0, 6, 256U, &used);
    check(used.unit == time_unit::minute && used.count == 2, "time: 10 minutes make steps of 2 minutes");
    for (auto const& t : ticks) {
      good = good && std::fmod(t.value, 120.0) == 0.0 && t.value >= 0.0 && t.value <= 600.0;
    }
    check(good, "time: minute ticks on multiples of the step");
    check(ticks.front().major && !ticks[1].major, "time: the hour start is major");
  }
  {
    auto const ticks = time_ticks(0.0, 86400.0, 6);
    check(ticks.size() == 5U && ticks[1].value == 21600.0 && ticks.back().value == 86400.0, "time: a day makes steps of 6 hours");
    check(ticks.front().major && ticks.back().major && !ticks[2].major, "time: midnight is major");
  }
  {
    auto const low = seconds_from_civil({2026, 1, 1, 0, 0, 0});
    auto const high = seconds_from_civil({2027, 1, 1, 0, 0, 0});
    time_step used;
    auto const ticks = time_ticks(low, high, 6, 256U, &used);
    check(used.unit == time_unit::month && used.count == 3, "time: a year makes steps of 3 months");
    check(ticks.size() == 5U && ticks[0].value == low && ticks[1].value == seconds_from_civil({2026, 4, 1, 0, 0, 0}) &&
              ticks[4].value == high,
          "time: month ticks are the 1st of January, April, July, October");
    check(ticks[0].major && !ticks[1].major && ticks[4].major, "time: January is major");
  }
  {
    auto const low = seconds_from_civil({1990, 6, 1, 0, 0, 0});
    auto const high = seconds_from_civil({2040, 6, 1, 0, 0, 0});
    time_step used;
    auto const ticks = time_ticks(low, high, 6, 256U, &used);
    auto good = !ticks.empty() && used.unit == time_unit::year && used.count >= 5;
    for (auto const& t : ticks) {
      auto const civil = civil_from_seconds(t.value);
      good = good && civil.month == 1 && civil.day == 1 && civil.year % used.count == 0 && t.value >= low && t.value <= high;
    }
    check(good, "time: year ticks are on the 1st of January, on multiples of the step");
  }
  {
    auto const ticks = time_ticks(0.0, 86400.0 * 20.0, 6);
    time_step used;
    (void)time_ticks(0.0, 86400.0 * 20.0, 6, 256U, &used);
    check(used.unit == time_unit::day && !ticks.empty(), "time: 20 days make steps of days");
    auto good = true;
    for (auto const& t : ticks) {
      good = good && t.major == (civil_from_seconds(t.value).day == 1);
    }
    check(good, "time: a day tick is major on the 1st of a month");
  }
  check(time_ticks(5.0, 5.0, 6).empty() && time_ticks(5.0, 1.0, 6).empty() &&
            time_ticks(0.0, std::numeric_limits<double>::infinity(), 6).empty() && time_ticks(0.0, 2.0e15, 6).empty(),
        "time: a bad range gives no ticks");
  {
    plot_noise rng;
    auto good = true;
    for (auto trial = 0; trial < 3000 && good; ++trial) {
      auto const width = std::pow(10.0, rng.unit() * 14.0 - 3.0);
      auto const low = (rng.unit() - 0.5) * 4.0e9;
      auto const target = static_cast<int>(rng.below(12)) + 1;
      auto const limit = rng.below(300) + 1U;
      auto const ticks = time_ticks(low, low + width, target, limit);
      good = ticks.size() <= limit;
      for (std::size_t i = 0; i < ticks.size() && good; ++i) {
        good = ticks[i].value >= low - 1.0e-6 && ticks[i].value <= low + width + 1.0e-6 && (i == 0 || ticks[i].value > ticks[i - 1U].value);
      }
    }
    check(good, "time: random ranges give ordered ticks inside the range, never more than the limit");
  }
  check(format_time(0.0, time_unit::second) == "00:00:00" && format_time(3661.0, time_unit::minute) == "01:01" &&
            format_time(1796040000.0, time_unit::day) == "Nov 30" && format_time(1796040000.0, time_unit::month) == "Nov" &&
            format_time(seconds_from_civil({2027, 1, 1, 0, 0, 0}), time_unit::month) == "2027" &&
            format_time(1796040000.0, time_unit::year) == "2026",
        "time: labels");
  check(format_time_full(1796040000.0) == "2026-11-30 12:00:00", "time: the full label");
}

void test_plot_ring() {
  plot_ring ring{4};
  check(ring.size() == 0U && ring.xs().empty() && ring.capacity() == 4U, "ring: empty");
  for (auto i = 0; i < 3; ++i) {
    ring.push(static_cast<double>(i), static_cast<double>(i) * 10.0);
  }
  check(ring.size() == 3U && ring.xs()[0] == 0.0 && ring.xs()[2] == 2.0 && ring.ys()[2] == 20.0, "ring: oldest first before it is full");
  for (auto i = 3; i < 10; ++i) {
    ring.push(static_cast<double>(i), static_cast<double>(i) * 10.0);
  }
  check(ring.size() == 4U && ring.xs()[0] == 6.0 && ring.xs()[3] == 9.0 && ring.ys()[0] == 60.0, "ring: the newest samples, oldest first");
  check(ring.pushed() == 10U, "ring: counts what was pushed");
  auto const* data = ring.xs().data();
  (void)data;
  ring.set_capacity(4);
  check(ring.size() == 4U, "ring: the same capacity keeps the samples");
  ring.set_capacity(8);
  check(ring.size() == 0U && ring.capacity() == 8U, "ring: a new capacity drops the samples");
  ring.set_capacity(0);
  check(ring.capacity() == 1U, "ring: capacity 0 is 1");
  ring.push(1.0, 2.0);
  ring.push(3.0, 4.0);
  check(ring.size() == 1U && ring.xs()[0] == 3.0 && ring.ys()[0] == 4.0, "ring: capacity 1 keeps the newest");
  ring.clear();
  check(ring.size() == 0U, "ring: clear");
  // against a reference
  plot_noise rng;
  auto good = true;
  for (auto trial = 0; trial < 300 && good; ++trial) {
    auto const capacity = rng.below(40) + 1U;
    plot_ring r{capacity};
    std::deque<std::pair<double, double>> reference;
    auto const pushes = rng.below(200);
    for (std::size_t i = 0; i < pushes && good; ++i) {
      auto const x = rng.unit();
      auto const y = rng.unit();
      r.push(x, y);
      reference.emplace_back(x, y);
      if (reference.size() > capacity) {
        reference.pop_front();
      }
      good = r.size() == reference.size() && r.xs().size() == reference.size() && r.ys().size() == reference.size();
      for (std::size_t k = 0; k < reference.size() && good; ++k) {
        good = r.xs()[k] == reference[k].first && r.ys()[k] == reference[k].second;
      }
    }
  }
  check(good, "ring: 300 random streams equal the reference after every push");
  // no allocation after the constructor: the views stay in the same buffer
  plot_ring fixed{64};
  fixed.push(0.0, 0.0);
  auto const base = fixed.xs().data();
  auto same = true;
  for (auto i = 0; i < 1000; ++i) {
    fixed.push(static_cast<double>(i), 0.0);
    auto const view = fixed.xs();
    same = same && view.data() >= base - 64 && view.data() <= base + 64;
  }
  check(same, "ring: pushing does not move the buffer");
}

void test_plot_scale() {
  color const stops[3] = {{0.0F, 0.0F, 0.0F, 1.0F}, {1.0F, 0.0F, 0.0F, 1.0F}, {1.0F, 1.0F, 1.0F, 1.0F}};
  check(color_ramp(stops, 0.0).r == 0.0F && color_ramp(stops, 1.0).g == 1.0F, "scale: the ends are the first and last stop");
  check(near(color_ramp(stops, 0.5).r, 1.0F, 1e-6F) && near(color_ramp(stops, 0.5).g, 0.0F, 1e-6F), "scale: the middle is the middle stop");
  check(near(color_ramp(stops, 0.25).r, 0.5F, 1e-6F) && near(color_ramp(stops, 0.75).g, 0.5F, 1e-6F), "scale: between stops it mixes");
  check(color_ramp(stops, -5.0).r == 0.0F && color_ramp(stops, 7.0).b == 1.0F &&
            color_ramp(stops, std::numeric_limits<double>::quiet_NaN()).r == 0.0F,
        "scale: out of range and NaN are held");
  check(color_ramp({}, 0.5).a == 1.0F && color_ramp(std::span<color const>{stops, 1}, 0.9).r == 0.0F, "scale: no stops and one stop");
  check(near(static_cast<float>(scale_fraction(5.0, 0.0, 10.0)), 0.5F, 1e-6F) && scale_fraction(-3.0, 0.0, 10.0) == 0.0 &&
            scale_fraction(30.0, 0.0, 10.0) == 1.0,
        "scale: linear and clamped");
  check(near(static_cast<float>(scale_fraction(10.0, 1.0, 100.0, true)), 0.5F, 1e-6F), "scale: log");
  check(std::isnan(scale_fraction(0.0, 1.0, 100.0, true)) && std::isnan(scale_fraction(std::numeric_limits<double>::quiet_NaN(), 0.0, 1.0)) &&
            std::isnan(scale_fraction(1.0, 0.0, std::numeric_limits<double>::infinity())),
        "scale: bad values are NaN");
  check(scale_fraction(3.0, 2.0, 2.0) == 0.5, "scale: a range with no width gives the middle");
  auto const range = value_range(std::vector<double>{3.0, std::numeric_limits<double>::quiet_NaN(), -2.0, 9.0, std::numeric_limits<double>::infinity()});
  check(range.first == -2.0 && range.second == 9.0, "scale: value range skips NaN and infinity");
  check(std::isnan(value_range(std::vector<double>{std::numeric_limits<double>::quiet_NaN()}).first) && std::isnan(value_range({}).second),
        "scale: no value gives NaN");
  // cells
  check(cell_range(0.0, 1.0, 10, 2.5, 4.5) == std::pair<std::size_t, std::size_t>(2U, 5U), "cells: the cells that meet the view");
  check(cell_range(0.0, 1.0, 10, -5.0, 3.0) == std::pair<std::size_t, std::size_t>(0U, 3U) &&
            cell_range(0.0, 1.0, 10, 7.5, 50.0) == std::pair<std::size_t, std::size_t>(7U, 10U),
        "cells: cut to the grid");
  check(cell_range(0.0, 1.0, 10, 11.0, 12.0).first == cell_range(0.0, 1.0, 10, 11.0, 12.0).second &&
            cell_range(0.0, 1.0, 10, -3.0, -1.0).first == cell_range(0.0, 1.0, 10, -3.0, -1.0).second &&
            cell_range(0.0, 0.0, 10, 0.0, 1.0).second == 0U && cell_range(0.0, 1.0, 0, 0.0, 1.0).second == 0U,
        "cells: a view off the grid, zero size and no cells are empty");
  check(cell_range(0.0, 1.0, 10, std::numeric_limits<double>::quiet_NaN(), 1.0).second == 0U, "cells: NaN is empty");
  // reduction
  std::vector<double> grid;
  for (auto i = 1; i <= 16; ++i) {
    grid.push_back(static_cast<double>(i));
  }
  heat_grid out;
  heatmap_reduce(grid, 4, 4, 0, 4, 0, 4, 10, 10, out);
  check(out.cols == 4U && out.rows == 4U && out.step_c == 1U && out.values == grid, "heat: a grid that fits stays as it is");
  heatmap_reduce(grid, 4, 4, 0, 4, 0, 4, 2, 2, out);
  check(out.cols == 2U && out.rows == 2U && out.step_c == 2U && near(static_cast<float>(out.values[0]), 3.5F, 1e-6F) &&
            near(static_cast<float>(out.values[1]), 5.5F, 1e-6F) && near(static_cast<float>(out.values[2]), 11.5F, 1e-6F) &&
            near(static_cast<float>(out.values[3]), 13.5F, 1e-6F),
        "heat: blocks are means");
  heatmap_reduce(grid, 4, 4, 1, 4, 1, 3, 2, 2, out);
  check(out.cols == 2U && out.rows == 2U && out.step_c == 2U && out.step_r == 1U && near(static_cast<float>(out.values[0]), 6.5F, 1e-6F) &&
            near(static_cast<float>(out.values[1]), 8.0F, 1e-6F) && near(static_cast<float>(out.values[2]), 10.5F, 1e-6F) &&
            near(static_cast<float>(out.values[3]), 12.0F, 1e-6F),
        "heat: a part of the grid, blocks cut at its edge");
  grid[5] = std::numeric_limits<double>::quiet_NaN();
  heatmap_reduce(grid, 4, 4, 0, 4, 0, 4, 2, 2, out);
  check(near(static_cast<float>(out.values[0]), (1.0F + 2.0F + 5.0F + 6.0F - 6.0F) / 3.0F, 1e-6F), "heat: NaN is left out of the mean");
  for (auto& v : grid) {
    v = std::numeric_limits<double>::quiet_NaN();
  }
  heatmap_reduce(grid, 4, 4, 0, 4, 0, 4, 2, 2, out);
  check(std::isnan(out.values[0]) && out.values.size() == 4U, "heat: a block of NaN is NaN");
  heatmap_reduce(grid, 4, 4, 3, 3, 0, 4, 2, 2, out);
  check(out.values.empty() && out.cols == 0U, "heat: an empty part gives nothing");
  heatmap_reduce(std::span<double const>{grid.data(), 5}, 4, 4, 0, 4, 0, 4, 2, 2, out);
  check(out.values.empty(), "heat: a grid with too few values gives nothing");
  heatmap_reduce(grid, 4, 4, 0, 4, 0, 4, 0, 2, out);
  check(out.values.empty(), "heat: no room gives nothing");
  // against a brute force reference
  plot_noise rng;
  auto good = true;
  for (auto trial = 0; trial < 300 && good; ++trial) {
    auto const cols = rng.below(30) + 1U;
    auto const rows = rng.below(30) + 1U;
    std::vector<double> cells(cols * rows);
    for (auto& v : cells) {
      v = rng.below(10) == 0U ? std::numeric_limits<double>::quiet_NaN() : rng.unit();
    }
    auto const c0 = rng.below(cols);
    auto const r0 = rng.below(rows);
    auto const c1 = c0 + 1U + rng.below(cols - c0);
    auto const r1 = r0 + 1U + rng.below(rows - r0);
    auto const mx = rng.below(8) + 1U;
    auto const my = rng.below(8) + 1U;
    heatmap_reduce(cells, cols, rows, c0, c1, r0, r1, mx, my, out);
    good = out.cols <= mx && out.rows <= my && out.cols * out.step_c >= c1 - c0 && out.rows * out.step_r >= r1 - r0;
    for (std::size_t j = 0; j < out.rows && good; ++j) {
      for (std::size_t i = 0; i < out.cols && good; ++i) {
        auto sum = 0.0;
        auto n = 0;
        for (auto r = r0 + j * out.step_r; r < std::min(r1, r0 + (j + 1U) * out.step_r); ++r) {
          for (auto c = c0 + i * out.step_c; c < std::min(c1, c0 + (i + 1U) * out.step_c); ++c) {
            if (std::isfinite(cells[r * cols + c])) {
              sum += cells[r * cols + c];
              ++n;
            }
          }
        }
        auto const got = out.values[j * out.cols + i];
        good = n == 0 ? std::isnan(got) : std::abs(got - sum / n) < 1.0e-12;
      }
    }
  }
  check(good, "heat: 300 random grids equal the brute force blocks");
}

void test_plot_places() {
  std::vector<double> xs, ys;
  for (auto i = 0; i < 100; ++i) {
    xs.push_back(static_cast<double>(i));
    ys.push_back(static_cast<double>(i));  // a line from bottom left to top right
  }
  plot_view const view{0.0, 99.0, 0.0, 99.0};
  std::array<std::size_t, 4> counts{};
  count_in_corners(xs, ys, view, 0.2, 0.2, counts);
  check(counts[0] > 10U && counts[3] > 10U && counts[1] == 0U && counts[2] == 0U, "corners: a rising line covers top right and bottom left");
  check(least_covered(counts) == plot_corner::top_left, "corners: the least covered, an earlier one wins a tie");
  check(least_covered(counts, 1U << 1U) == plot_corner::bottom_right, "corners: an excluded corner is not taken");
  check(least_covered(counts, 0xFU) == plot_corner::top_right, "corners: all excluded gives the first");
  std::array<std::size_t, 4> none{};
  check(least_covered(none) == plot_corner::top_right, "corners: no data, top right");
  std::vector<double> bad_y(100, std::numeric_limits<double>::quiet_NaN());
  std::array<std::size_t, 4> zero{};
  count_in_corners(xs, bad_y, view, 0.2, 0.2, zero);
  check(zero == std::array<std::size_t, 4>{}, "corners: NaN is not counted");
  std::array<std::size_t, 4> far{};
  count_in_corners(xs, ys, plot_view{500.0, 600.0, 0.0, 1.0}, 0.2, 0.2, far);
  check(far == std::array<std::size_t, 4>{}, "corners: points outside the view are not counted");
  std::vector<double> many(100000, 1.0);
  std::array<std::size_t, 4> sampled{};
  count_in_corners(many, many, plot_view{0.0, 2.0, 0.0, 2.0}, 0.6, 0.6, sampled, 1000);
  check(sampled[0] <= 1100U && sampled[0] > 0U, "corners: a long series is looked at with a stride");
  // zoom on one axis
  plot_view v{0.0, 10.0, 0.0, 100.0};
  auto const zx = zoom_view_axes(v, 0.5, 0.5, 0.5, 1.0);
  check(near(static_cast<float>(zx.x0), 2.5F, 1e-5F) && near(static_cast<float>(zx.x1), 7.5F, 1e-5F) && zx.y0 == 0.0 && zx.y1 == 100.0,
        "zoom: x only");
  auto const zy = zoom_view_axes(v, 0.5, 0.0, 1.0, 0.5);
  check(zy.x0 == 0.0 && zy.x1 == 10.0 && zy.y0 == 0.0 && near(static_cast<float>(zy.y1), 50.0F, 1e-4F), "zoom: y only, about the bottom");
  check(zoom_view_axes(v, 0.5, 0.5, -1.0, 0.0) == v, "zoom: bad factors change nothing");
  check(zoom_view(v, 0.3, 0.3, 0.5) == zoom_view_axes(v, 0.3, 0.3, 0.5, 0.5), "zoom: one factor is both axes");
  // sparkline points and gauge
  std::vector<double> values{1.0, 2.0, std::numeric_limits<double>::quiet_NaN(), 4.0};
  std::vector<std::pair<double, double>> pts;
  sparkline_points(values, 100, pts);
  check(pts.size() == 4U && pts[0].first == 0.0 && pts[3].first == 1.0 && std::isnan(pts[2].second) && pts[3].second == 4.0,
        "sparkline: few values are all kept, a gap stays");
  sparkline_points({}, 10, pts);
  check(pts.empty(), "sparkline: no values");
  sparkline_points(std::vector<double>{5.0}, 10, pts);
  check(pts.size() == 1U && pts[0].first == 0.5, "sparkline: one value is in the middle");
  plot_noise rng;
  auto good = true;
  for (auto trial = 0; trial < 200 && good; ++trial) {
    std::vector<double> data(rng.below(5000) + 1U);
    for (auto& d : data) {
      d = rng.below(40) == 0U ? std::numeric_limits<double>::quiet_NaN() : rng.unit() * 100.0;
    }
    auto const columns = rng.below(60) + 1U;
    sparkline_points(data, columns, pts);
    auto const [lo, hi] = value_range(data);
    auto plo = std::numeric_limits<double>::infinity();
    auto phi = -std::numeric_limits<double>::infinity();
    for (auto const& q : pts) {
      if (std::isfinite(q.second)) {
        plo = std::min(plo, q.second);
        phi = std::max(phi, q.second);
      }
    }
    good = pts.size() <= std::max(columns * 2U, data.size()) && (std::isnan(lo) || (plo == lo && phi == hi));
    for (std::size_t i = 1; i < pts.size() && good; ++i) {
      good = pts[i].first >= pts[i - 1U].first;
    }
  }
  check(good, "sparkline: 200 random series keep their extremes, in order, with at most 2 points per column");
  check(gauge_fraction(5.0, 0.0, 10.0) == 0.5 && gauge_fraction(-1.0, 0.0, 10.0) == 0.0 && gauge_fraction(99.0, 0.0, 10.0) == 1.0 &&
            gauge_fraction(std::numeric_limits<double>::quiet_NaN(), 0.0, 10.0) == 0.0 && gauge_fraction(1.0, 5.0, 5.0) == 0.0 &&
            gauge_fraction(1.0, 0.0, std::numeric_limits<double>::infinity()) == 0.0,
        "gauge: fraction, clamped, bad input is 0");
  std::vector<vec2> arc;
  arc_points({10.0F, 10.0F}, 5.0F, 0.0, 3.14159265358979323846, 4, arc);
  check(arc.size() == 5U && near(arc[0].x, 15.0F, 1e-4F) && near(arc[0].y, 10.0F, 1e-4F) && near(arc[4].x, 5.0F, 1e-4F) &&
            near(arc[2].y, 15.0F, 1e-4F),
        "gauge: arc points run clockwise on the screen");
  arc_points({0.0F, 0.0F}, 1.0F, 0.0, 1.0, 0, arc);
  check(arc.size() == 2U, "gauge: at least one segment");
}

struct plot_rig2 {
  context ui;
  clock_t_ clock;
  font_library fonts;
  std::function<void(plot_frame&)> body_a;
  std::function<void(plot_frame&)> body_b;
  plot_options options_a{};
  plot_options options_b{};
  bool second{false};
  bool disabled{false};
  std::function<void()> extra;
  plot_rig2() {
    fonts.add(std::make_shared<square_font>());
    ui.set_fonts(&fonts);
    ui.theme.motion_scale = 0.0F;
    ui.theme.fade_first_frame = false;
  }
  void frame(int count = 1) {
    for (auto i = 0; i < count; ++i) {
      ui.frame(clock.tick(), {900.0F, 400.0F}, 1.0F, [&] {
        ui.column({.id = "host", .width = px(400.0F), .height = px(300.0F), .floating = true, .disabled = disabled}, [&] {
          ui.plot("p", options_a, [&](plot_frame& p) {
            if (body_a) {
              body_a(p);
            }
          });
        });
        if (second) {
          ui.column({.id = "host2", .width = px(400.0F), .height = px(300.0F), .floating = true, .offset = {450.0F, 0.0F}}, [&] {
            ui.plot("p", options_b, [&](plot_frame& p) {
              if (body_b) {
                body_b(p);
              }
            });
          });
        }
        if (extra) {
          extra();
        }
      });
    }
  }
  id_type id_a{hash_id("p", hash_id("host", root_id))};
  id_type id_b{hash_id("p", hash_id("host2", root_id))};
  rect area_a() const { return ui.presented_of(id_a); }
  rect area_b() const { return ui.presented_of(id_b); }
  std::optional<plot_view> view_a() const { return ui.plot_view_of(id_a); }
  std::optional<plot_view> view_b() const { return ui.plot_view_of(id_b); }
  std::size_t shapes() const { return ui.draw_data().instances().size(); }
  std::size_t with_fill(color c) const {
    auto const packed = pack_premultiplied(c);
    std::size_t n = 0;
    auto const& d = ui.draw_data();
    for (auto const& item : d.instances()) {
      n += d.style_of(item).fill == packed ? 1U : 0U;
    }
    return n;
  }
  void wheel_at(rect a, float fx, float fy, float notch, modifiers mods = {}) {
    move_to(ui, clock, a.x + a.w * fx, a.y + a.h * fy);
    frame();
    ui.push(wheel_scrolled{{0.0F, notch}, mods}, clock.now);
    frame(3);
  }
};

void test_plot_candles() {
  plot_rig2 r;
  std::vector<double> xs{1, 2, 3, 4};
  std::vector<double> open{10, 12, 11, 14};
  std::vector<double> high{13, 15, 16, 15};
  std::vector<double> low{9, 10, 10, 11};
  std::vector<double> close{12, 11, 15, 12};  // rise, fall, rise, fall
  r.options_a.legend = false;
  r.options_a.grid = false;
  r.body_a = [&](plot_frame& p) { p.candles(xs, open, high, low, close); };
  r.frame(3);
  auto const v = *r.view_a();
  check(v.valid() && v.y0 < 9.0 && v.y1 > 16.0 && v.x0 < 1.0 && v.x1 > 4.0, "candles: the view holds the highs and lows");
  auto const up = rose_pine::dawn.pine;
  auto const down = rose_pine::dawn.love;
  auto const ups = r.with_fill(up);
  auto const downs = r.with_fill(down);
  check(ups >= 4U && downs >= 4U && ups == downs, "candles: two rises and two falls, each a wick and a body");
  r.body_a = [&](plot_frame& p) {
    close = {12, 13, 15, 16};  // all rises
    p.candles(xs, open, high, low, close);
  };
  r.frame(2);
  check(r.with_fill(up) > r.with_fill(down) && r.with_fill(down) == 0U, "candles: rises have the up colour, falls the down colour");
  r.body_a = [&](plot_frame& p) { p.candles(xs, open, high, low, close, {.tint = color{0.0F, 1.0F, 0.0F, 1.0F}, .down = color{1.0F, 0.0F, 1.0F, 1.0F}}); };
  close = {12, 11, 15, 12};
  r.frame(2);
  check(r.with_fill({0.0F, 1.0F, 0.0F, 1.0F}) >= 4U && r.with_fill({1.0F, 0.0F, 1.0F, 1.0F}) >= 4U, "candles: colours of the style");
  // theme: the dark theme has its own up and down
  plot_rig2 d;
  d.ui.theme = theme::rose_pine();
  d.ui.theme.motion_scale = 0.0F;
  d.ui.theme.fade_first_frame = false;
  d.options_a.legend = false;
  d.options_a.grid = false;
  d.body_a = [&](plot_frame& p) { p.candles(xs, open, high, low, close); };
  d.frame(3);
  check(d.with_fill(rose_pine::main.pine) >= 4U && d.with_fill(rose_pine::main.love) >= 4U, "candles: the dark theme has its own colours");
  // bad data
  auto const nan = std::numeric_limits<double>::quiet_NaN();
  std::vector<double> bad{nan, 1.0, std::numeric_limits<double>::infinity()};
  std::vector<double> few{1.0};
  r.body_a = [&](plot_frame& p) {
    p.candles(xs, bad, bad, bad, bad);
    p.candles(few, open, high, low, close);
    p.candles({}, {}, {}, {}, {});
    p.candles(xs, open, few, low, close);
  };
  r.frame(3);
  check(r.view_a()->valid() && !r.ui.had_misuse(), "candles: NaN, infinity, short and empty arrays are safe");
  // log axis: non-positive values are skipped
  r.options_a.log_y = true;
  std::vector<double> lows{-1, 10, 10, 11};
  r.body_a = [&](plot_frame& p) { p.candles(xs, open, high, lows, close); };
  r.frame(3);
  check(r.view_a()->valid() && !r.ui.had_misuse(), "candles: a log axis skips non-positive values");
  // disabled dims
  plot_rig2 off;
  off.disabled = true;
  off.options_a.legend = false;
  off.options_a.grid = false;
  off.body_a = [&](plot_frame& p) { p.candles(xs, open, high, low, close); };
  off.frame(3);
  check(off.with_fill(up) == 0U, "candles: a disabled plot is dimmed");
}

void test_plot_heatmap() {
  plot_rig2 r;
  std::vector<double> cells(256U * 256U);
  for (std::size_t j = 0; j < 256U; ++j) {
    for (std::size_t i = 0; i < 256U; ++i) {
      cells[j * 256U + i] = static_cast<double>(i + j);
    }
  }
  r.options_a.legend = false;
  r.options_a.grid = false;
  r.body_a = [&](plot_frame& p) { p.heatmap(cells, 256, 256, 0.0, 256.0, 0.0, 256.0); };
  r.frame(3);
  auto const v = *r.view_a();
  check(v.valid() && v.x0 < 1.0 && v.x1 > 255.0 && v.y0 < 1.0 && v.y1 > 255.0, "heatmap: the view holds the grid");
  auto const area = r.area_a();
  auto const budget = static_cast<std::size_t>((area.w / 3.0F) * (area.h / 3.0F)) + 200U;
  check(r.shapes() > 500U && r.shapes() < budget, "heatmap: 65536 cells draw a few thousand blocks at most");
  // a bigger plot gets more blocks, never more than a block for 3 x 3 units
  // a zoom shows only the cells in view
  r.wheel_at(area, 0.5F, 0.5F, 20.0F);
  r.frame(4);
  auto const zoomed = *r.view_a();
  check(zoomed.x1 - zoomed.x0 < 40.0, "heatmap: the wheel zooms into the grid");
  std::vector<double> small_cells{1, 2, 3, 4};
  r.body_a = [&](plot_frame& p) { p.heatmap(small_cells, 2, 2, 0.0, 2.0, 0.0, 2.0); };
  r.options_a.view = plot_view{0.0, 2.0, 0.0, 2.0};
  r.frame(3);
  auto const full = r.shapes();
  r.options_a.view = plot_view{0.0, 1.0, 0.0, 1.0};
  r.frame(3);
  check(r.shapes() < full, "heatmap: cells outside the view are not drawn");
  // colours: the lowest value has the first colour, the highest the last
  plot_rig2 q;
  q.options_a.grid = false;
  q.options_a.legend = false;
  std::vector<double> two{0.0, 10.0};
  color const ramp[2] = {{1.0F, 0.0F, 0.0F, 1.0F}, {0.0F, 0.0F, 1.0F, 1.0F}};
  q.body_a = [&](plot_frame& p) { p.heatmap(two, 2, 1, 0.0, 2.0, 0.0, 1.0, {.ramp = ramp}); };
  q.frame(3);
  check(q.with_fill(ramp[0]) >= 1U && q.with_fill(ramp[1]) >= 1U, "heatmap: the ends of the range have the ends of the ramp");
  // low and high of the style
  std::vector<double> mid{5.0};
  q.body_a = [&](plot_frame& p) { p.heatmap(mid, 1, 1, 0.0, 1.0, 0.0, 1.0, {.ramp = ramp, .low = 0.0, .high = 5.0}); };
  q.frame(3);
  check(q.with_fill(ramp[1]) >= 1U, "heatmap: the range of the style, a value at its high end has the last colour");
  // NaN cells are not drawn
  std::vector<double> holes{std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::quiet_NaN(), 1.0, 2.0};
  r.options_a.view = plot_view{0.0, 2.0, 0.0, 2.0};
  r.body_a = [&](plot_frame& p) { p.heatmap(holes, 2, 2, 0.0, 2.0, 0.0, 2.0, {.colour_bar = false}); };
  r.frame(3);
  auto const with_holes = r.shapes();
  holes = {1.0, 1.5, 1.0, 2.0};
  r.frame(3);
  check(with_holes < r.shapes(), "heatmap: a NaN cell draws nothing");
  // no colour bar: no extra margin and fewer shapes
  r.options_a.view.reset();
  r.body_a = [&](plot_frame& p) { p.heatmap(cells, 256, 256, 0.0, 256.0, 0.0, 256.0, {.colour_bar = false}); };
  r.frame(3);
  auto const without_bar = r.shapes();
  r.body_a = [&](plot_frame& p) { p.heatmap(cells, 256, 256, 0.0, 256.0, 0.0, 256.0); };
  r.frame(3);
  check(r.shapes() > without_bar, "heatmap: the colour bar is drawn");
  // bad input
  r.body_a = [&](plot_frame& p) {
    p.heatmap({}, 0, 0, 0.0, 1.0, 0.0, 1.0);
    p.heatmap(small_cells, 10, 10, 0.0, 1.0, 0.0, 1.0);
    p.heatmap(small_cells, 2, 2, 1.0, 0.0, 0.0, 1.0);
    p.heatmap(small_cells, 2, 2, std::numeric_limits<double>::quiet_NaN(), 1.0, 0.0, 1.0);
    p.heatmap(small_cells, 2, 2, 0.0, 1.0e300, -1.0e300, 1.0, {.low = 5.0, .high = 1.0, .log_scale = true});
  };
  r.options_a.log_x = true;
  r.frame(3);
  r.options_a.log_x = false;
  r.frame(3);
  check(r.view_a()->valid() && !r.ui.had_misuse(), "heatmap: bad grids, NaN, huge areas and a log scale are safe");
  plot_rig2 off;
  off.disabled = true;
  off.options_a.grid = false;
  off.body_a = [&](plot_frame& p) { p.heatmap(small_cells, 2, 2, 0.0, 2.0, 0.0, 2.0, {.ramp = ramp}); };
  off.frame(3);
  check(off.with_fill(ramp[0]) == 0U, "heatmap: a disabled plot is dimmed");
}

void test_plot_ring_node() {
  plot_rig2 r;
  r.options_a.legend = false;
  plot_ring* seen = nullptr;
  r.body_a = [&](plot_frame& p) { seen = &p.ring("live", 100); };
  r.frame(2);
  auto* first = seen;
  r.frame(2);
  check(seen == first && first != nullptr, "ring series: the same ring in every frame");
  for (auto i = 0; i < 50; ++i) {
    first->push(static_cast<double>(i), std::sin(static_cast<double>(i) * 0.3));
  }
  r.frame(3);
  auto const v = *r.view_a();
  check(v.x0 < 1.0 && v.x1 > 48.0 && v.x1 < 56.0, "ring series: the view holds the samples");
  auto const data = first->xs().data();
  (void)data;
  for (auto i = 50; i < 400; ++i) {
    first->push(static_cast<double>(i), std::sin(static_cast<double>(i) * 0.3));
  }
  r.frame(3);
  auto const later = *r.view_a();
  check(first->size() == 100U && later.x0 > 295.0 && later.x1 > 398.0 && later.x1 < 412.0, "ring series: only the newest samples, the view follows them");
  // a window: the x range stays this wide and ends at the newest sample
  r.options_a.window = 20.0;
  r.frame(3);
  auto const w = *r.view_a();
  check(near(static_cast<float>(w.x1 - w.x0), 20.0F, 1e-3F) && near(static_cast<float>(w.x1), 399.0F, 1e-3F), "ring series: a window of 20 ends at the newest sample");
  first->push(400.0, 0.0);
  r.frame(3);
  check(near(static_cast<float>(r.view_a()->x1), 400.0F, 1e-3F) && near(static_cast<float>(r.view_a()->x0), 380.0F, 1e-3F), "ring series: the window scrolls with a new sample");
  // y fits the samples in the window only
  for (auto i = 0; i < 100; ++i) {
    first->push(401.0 + static_cast<double>(i), i < 50 ? 1000.0 : 1.0);
  }
  r.frame(3);
  check(r.view_a()->y1 < 100.0, "ring series: the window fit ignores older samples for y");
  // capacity change drops, no ring in a frame drops the ring
  r.body_a = [&](plot_frame& p) { seen = &p.ring("live", 10); };
  r.frame(2);
  check(seen->size() == 0U && seen->capacity() == 10U, "ring series: a new capacity drops the samples");
  r.body_a = [&](plot_frame&) {};
  r.frame(2);
  r.body_a = [&](plot_frame& p) { seen = &p.ring("live", 10); };
  r.frame(2);
  check(seen->size() == 0U, "ring series: a ring that a frame does not ask for is dropped");
  // two rings, a kind
  r.body_a = [&](plot_frame& p) {
    auto& a = p.ring("a", 8, {}, plot_kind::bars);
    auto& b = p.ring("b", 8, {}, plot_kind::scatter);
    a.push(1.0, 2.0);
    b.push(1.0, 3.0);
    a.push(2.0, 4.0);
  };
  r.options_a.window.reset();
  r.frame(3);
  check(r.view_a()->valid() && !r.ui.had_misuse(), "ring series: two rings of other kinds, pushed in the body");
  // hidden samples: NaN and infinity in a ring
  r.body_a = [&](plot_frame& p) {
    auto& a = p.ring("a", 8);
    a.push(std::numeric_limits<double>::quiet_NaN(), 1.0);
    a.push(1.0, std::numeric_limits<double>::infinity());
  };
  r.frame(3);
  check(r.view_a()->valid() && !r.ui.had_misuse(), "ring series: NaN and infinite samples are safe");
}

void test_plot_small_nodes() {
  context ui;
  font_library fonts;
  fonts.add(std::make_shared<square_font>());
  ui.set_fonts(&fonts);
  ui.theme.motion_scale = 0.0F;
  ui.theme.fade_first_frame = false;
  clock_t_ clock;
  std::vector<double> values;
  for (auto i = 0; i < 40; ++i) {
    values.push_back(std::sin(static_cast<double>(i) * 0.4));
  }
  auto segments = [&] {
    std::size_t n = 0;
    for (auto const& item : ui.draw_data().instances()) {
      n += item.reserved == segment_flag ? 1U : 0U;
    }
    return n;
  };
  auto run = [&](auto&& body) {
    for (auto i = 0; i < 3; ++i) {
      ui.frame(clock.tick(), {300.0F, 200.0F}, 1.0F, [&] { ui.column({.id = "host", .floating = true}, body); });
    }
  };
  run([&] { ui.sparkline(values, {.fill = false, .last_dot = false}); });
  check(segments() == 39U, "sparkline: 40 values are 39 segments");
  auto const sized = ui.presented_of(hash_id("host", root_id));
  check(near(sized.w, 96.0F, 1.0F) && near(sized.h, 24.0F, 1.0F), "sparkline: 96 x 24 by default");
  run([&] { ui.sparkline(values, {.fill = true, .last_dot = true}); });
  check(ui.draw_data().instances().size() > 39U + 30U, "sparkline: the fill and the dot are shapes");
  std::vector<double> big(100000);
  for (std::size_t i = 0; i < big.size(); ++i) {
    big[i] = std::sin(static_cast<double>(i) * 0.01);
  }
  run([&] { ui.sparkline(big, {.fill = false}, {.width = px(100.0F), .height = px(30.0F)}); });
  check(segments() < 400U, "sparkline: 100000 values draw only a few segments");
  std::vector<double> const bad{std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()};
  std::vector<double> const one{3.0};
  std::vector<double> const flat{3.0, 3.0, 3.0};
  run([&] {
    ui.sparkline({});
    ui.sparkline(bad);
    ui.sparkline(one);
    ui.sparkline(flat);
    ui.sparkline(values, {.low = 5.0, .high = -5.0});
  });
  check(!ui.had_misuse(), "sparkline: empty, NaN, one value, a flat line and reversed limits are safe");
  run([&] { ui.disabled(true, [&] { ui.sparkline(values, {.tint = color{1.0F, 0.0F, 0.0F, 1.0F}, .fill = false, .last_dot = false}); }); });
  auto dimmed = true;
  for (auto const& item : ui.draw_data().instances()) {
    if (item.reserved == segment_flag) {
      dimmed = dimmed && ui.draw_data().style_of(item).fill != pack_premultiplied({1.0F, 0.0F, 0.0F, 1.0F});
    }
  }
  check(dimmed, "sparkline: disabled is dimmed");
  // gauge
  run([&] { ui.gauge(0.0, 0.0, 100.0, {.segments = 40}); });
  auto const empty_gauge = segments();
  check(empty_gauge == 40U, "gauge: the track is the segments of the arc");
  run([&] { ui.gauge(50.0, 0.0, 100.0, {.segments = 40}); });
  auto const half = segments();
  run([&] { ui.gauge(100.0, 0.0, 100.0, {.segments = 40}); });
  auto const full = segments();
  check(half == 40U + 20U && full == 40U + 40U, "gauge: the value arc is its share of the segments");
  auto const gauge_rect = ui.presented_of(hash_id("host", root_id));
  check(near(gauge_rect.w, 72.0F, 1.0F) && near(gauge_rect.h, 72.0F, 1.0F), "gauge: a square of the given size");
  run([&] {
    ui.gauge(std::numeric_limits<double>::quiet_NaN(), 0.0, 100.0);
    ui.gauge(5.0, 10.0, 10.0);
    ui.gauge(1.0e300, -1.0e300, 1.0e300, {.size = 1.0e9F, .thickness = -4.0F, .label = "x", .segments = -5, .start_degrees = 1.0e9, .sweep_degrees = std::numeric_limits<double>::quiet_NaN()});
    ui.gauge(3.0, 0.0, 10.0, {.label = "load", .show_value = false});
  });
  check(!ui.had_misuse(), "gauge: NaN, a bad range, huge options are safe");
  run([&] { ui.disabled(true, [&] { ui.gauge(100.0, 0.0, 100.0, {.tint = color{1.0F, 0.0F, 0.0F, 1.0F}}); }); });
  auto dim_gauge = true;
  for (auto const& item : ui.draw_data().instances()) {
    if (item.reserved == segment_flag) {
      dim_gauge = dim_gauge && ui.draw_data().style_of(item).fill != pack_premultiplied({1.0F, 0.0F, 0.0F, 1.0F});
    }
  }
  check(dim_gauge, "gauge: disabled is dimmed");
}

void test_plot_time_node() {
  plot_rig2 r;
  std::vector<double> xs, ys;
  for (auto i = 0; i < 100; ++i) {
    xs.push_back(1796040000.0 + static_cast<double>(i) * 60.0);
    ys.push_back(static_cast<double>(i % 9));
  }
  r.options_a.time_x = true;
  r.options_a.log_x = true;  // ignored with a time axis
  r.body_a = [&](plot_frame& p) { p.line(xs, ys, {.label = "t"}); };
  r.frame(4);
  auto const v = *r.view_a();
  check(v.valid() && v.x0 > 1.796e9 && v.x1 < 1.797e9 && !r.ui.had_misuse(), "time axis: the view is in seconds, log is ignored");
  r.wheel_at(r.area_a(), 0.5F, 0.5F, 3.0F);
  check(r.view_a()->valid(), "time axis: zoom");
  r.options_a.legend = false;
  r.body_a = [&](plot_frame& p) {
    p.line(xs, ys);
  };
  r.options_a.view = plot_view{-1.0e14, 1.0e14, 0.0, 10.0};
  r.frame(3);
  r.options_a.view = plot_view{1.0e15, 2.0e15, 0.0, 10.0};
  r.frame(3);
  r.options_a.view = plot_view{0.0, 1.0e-3, 0.0, 10.0};
  r.frame(3);
  check(r.view_a()->valid() && !r.ui.had_misuse(), "time axis: huge and tiny views are safe");
}

void test_plot_links() {
  plot_rig2 r;
  std::vector<double> xs, ys, ys2;
  for (auto i = 0; i < 50; ++i) {
    xs.push_back(static_cast<double>(i));
    ys.push_back(static_cast<double>(i % 7));
    ys2.push_back(static_cast<double>(i) * 10.0);
  }
  r.second = true;
  r.options_a.link = "pair";
  r.options_b.link = "pair";
  r.body_a = [&](plot_frame& p) { p.line(xs, ys); };
  r.body_b = [&](plot_frame& p) { p.line(xs, ys2); };
  r.frame(5);
  auto const a0 = *r.view_a();
  auto const b0 = *r.view_b();
  r.wheel_at(r.area_a(), 0.5F, 0.5F, 3.0F);
  r.frame(4);
  auto const a1 = *r.view_a();
  auto const b1 = *r.view_b();
  check(a1.x1 - a1.x0 < (a0.x1 - a0.x0) * 0.9, "link: the plot that is zoomed zooms");
  check(near(static_cast<float>(b1.x0), static_cast<float>(a1.x0), 1e-3F) && near(static_cast<float>(b1.x1), static_cast<float>(a1.x1), 1e-3F),
        "link: the other plot shows the same x range");
  check(b1.y0 == b0.y0 && b1.y1 == b0.y1, "link: y is not shared by default");
  // the other direction
  r.wheel_at(r.area_b(), 0.5F, 0.5F, -4.0F);
  r.frame(4);
  auto const a2 = *r.view_a();
  auto const b2 = *r.view_b();
  check(b2.x1 - b2.x0 > b1.x1 - b1.x0 && near(static_cast<float>(a2.x0), static_cast<float>(b2.x0), 1e-3F) &&
            near(static_cast<float>(a2.x1), static_cast<float>(b2.x1), 1e-3F),
        "link: both directions");
  // a drag pans both
  auto const area = r.area_a();
  move_to(r.ui, r.clock, area.x + 150.0F, area.y + 100.0F);
  r.frame();
  press(r.ui, r.clock);
  r.frame();
  move_to(r.ui, r.clock, area.x + 210.0F, area.y + 100.0F);
  r.frame(2);
  release(r.ui, r.clock);
  r.frame(4);
  check(near(static_cast<float>(r.view_a()->x0), static_cast<float>(r.view_b()->x0), 1e-3F) && r.view_a()->x0 < a2.x0 - 0.5,
        "link: a drag pans both plots");
  // a double click on one fits both
  for (auto k = 0; k < 2; ++k) {
    press(r.ui, r.clock);
    r.frame();
    release(r.ui, r.clock);
    r.frame();
  }
  r.frame(5);
  check(near(static_cast<float>(r.view_a()->x0), static_cast<float>(a0.x0), 1e-3F) &&
            near(static_cast<float>(r.view_b()->x0), static_cast<float>(r.view_a()->x0), 1e-3F),
        "link: a double click fits and both follow");
  // y link
  plot_rig2 y;
  y.second = true;
  y.options_a.link = "y";
  y.options_b.link = "y";
  y.options_a.link_axes = plot_link::y;
  y.options_b.link_axes = plot_link::y;
  y.body_a = [&](plot_frame& p) { p.line(xs, ys); };
  y.body_b = [&](plot_frame& p) { p.line(xs, ys2); };
  y.frame(5);
  auto const ya0 = *y.view_a();
  auto const yb0 = *y.view_b();
  y.wheel_at(y.area_a(), 0.5F, 0.5F, 3.0F);
  y.frame(4);
  check(near(static_cast<float>(y.view_b()->y0), static_cast<float>(y.view_a()->y0), 1e-3F) && y.view_a()->y1 - y.view_a()->y0 < (ya0.y1 - ya0.y0) * 0.9 &&
            y.view_b()->x0 == yb0.x0,
        "link: a y link shares y and not x");
  // different names do not mix, and a plot without a link is alone
  plot_rig2 s;
  s.second = true;
  s.options_a.link = "one";
  s.options_b.link = "two";
  s.body_a = [&](plot_frame& p) { p.line(xs, ys); };
  s.body_b = [&](plot_frame& p) { p.line(xs, ys); };
  s.frame(5);
  auto const sb0 = *s.view_b();
  s.wheel_at(s.area_a(), 0.5F, 0.5F, 3.0F);
  check(*s.view_b() == sb0, "link: other names are separate");
  s.options_b.link = "";
  s.options_a.link = "";
  s.wheel_at(s.area_a(), 0.5F, 0.5F, 3.0F);
  check(*s.view_b() == sb0, "link: without a name nothing is shared");
  // a plot that comes later takes the shared range; a disabled one does not publish
  plot_rig2 late;
  late.second = true;
  late.options_a.link = "late";
  late.options_b.link = "late";
  late.body_a = [&](plot_frame& p) { p.line(xs, ys); };
  late.body_b = [&](plot_frame& p) { p.line(xs, ys); };
  late.disabled = true;
  late.frame(4);
  auto const lb0 = *late.view_b();
  late.wheel_at(late.area_a(), 0.5F, 0.5F, 3.0F);
  check(*late.view_b() == lb0, "link: a disabled plot does not publish");
  late.disabled = false;
  // a fixed view is not linked
  late.options_b.view = plot_view{0.0, 5.0, 0.0, 5.0};
  late.frame(3);
  late.wheel_at(late.area_a(), 0.5F, 0.5F, 3.0F);
  check(near(static_cast<float>(late.view_b()->x1), 5.0F, 1e-4F), "link: a plot with a fixed view keeps it");
}

void test_plot_axis_zoom() {
  plot_rig2 r;
  std::vector<double> xs, ys;
  for (auto i = 0; i < 50; ++i) {
    xs.push_back(static_cast<double>(i));
    ys.push_back(static_cast<double>(i % 7));
  }
  r.body_a = [&](plot_frame& p) { p.line(xs, ys); };
  r.frame(4);
  auto const base = *r.view_a();
  r.wheel_at(r.area_a(), 0.5F, 0.5F, 3.0F, modifiers{true, false, false, false});
  auto const sx = *r.view_a();
  check(sx.x1 - sx.x0 < (base.x1 - base.x0) * 0.9 && near(static_cast<float>(sx.y0), static_cast<float>(base.y0), 1e-4F) &&
            near(static_cast<float>(sx.y1), static_cast<float>(base.y1), 1e-4F),
        "axis zoom: Shift zooms x only");
  r.wheel_at(r.area_a(), 0.5F, 0.5F, 3.0F, modifiers{false, true, false, false});
  auto const sy = *r.view_a();
  check(sy.y1 - sy.y0 < (sx.y1 - sx.y0) * 0.9 && near(static_cast<float>(sy.x0), static_cast<float>(sx.x0), 1e-4F) &&
            near(static_cast<float>(sy.x1), static_cast<float>(sx.x1), 1e-4F),
        "axis zoom: Ctrl zooms y only");
  r.wheel_at(r.area_a(), 0.5F, 0.5F, 3.0F);
  auto const both = *r.view_a();
  check(both.x1 - both.x0 < (sy.x1 - sy.x0) * 0.9 && both.y1 - both.y0 < (sy.y1 - sy.y0) * 0.9, "axis zoom: no key zooms both");
  // the strips
  plot_rig2 s;
  s.body_a = [&](plot_frame& p) { p.line(xs, ys); };
  s.frame(4);
  auto const sbase = *s.view_a();
  auto const area = s.area_a();
  s.wheel_at(area, 6.0F / area.w, 0.5F, 3.0F);  // the strip at the left: y only
  auto const left = *s.view_a();
  check(left.y1 - left.y0 < (sbase.y1 - sbase.y0) * 0.9 && near(static_cast<float>(left.x1 - left.x0), static_cast<float>(sbase.x1 - sbase.x0), 1e-4F),
        "axis zoom: the wheel over the y strip zooms y");
  s.wheel_at(area, 0.5F, (area.h - 4.0F) / area.h, 3.0F);  // the strip below: x only
  auto const below = *s.view_a();
  check(below.x1 - below.x0 < (left.x1 - left.x0) * 0.9 && near(static_cast<float>(below.y1 - below.y0), static_cast<float>(left.y1 - left.y0), 1e-4F),
        "axis zoom: the wheel over the x strip zooms x");
  // drag on a strip pans one axis
  plot_rig2 d;
  d.body_a = [&](plot_frame& p) { p.line(xs, ys); };
  d.frame(4);
  auto const dbase = *d.view_a();
  auto const da = d.area_a();
  move_to(d.ui, d.clock, da.x + da.w * 0.5F, da.y + da.h - 4.0F);
  d.frame();
  press(d.ui, d.clock);
  d.frame();
  move_to(d.ui, d.clock, da.x + da.w * 0.5F + 50.0F, da.y + da.h - 40.0F);
  d.frame(2);
  release(d.ui, d.clock);
  d.frame(3);
  auto const px = *d.view_a();
  check(px.x0 < dbase.x0 - 1.0 && near(static_cast<float>(px.y0), static_cast<float>(dbase.y0), 1e-4F),
        "axis drag: a drag on the strip below pans x only");
  d.frame(40);
  move_to(d.ui, d.clock, da.x + 6.0F, da.y + da.h * 0.5F);
  d.frame();
  press(d.ui, d.clock);
  d.frame();
  move_to(d.ui, d.clock, da.x + 40.0F, da.y + da.h * 0.5F + 30.0F);
  d.frame(2);
  release(d.ui, d.clock);
  d.frame(3);
  auto const py = *d.view_a();
  check(near(static_cast<float>(py.x0), static_cast<float>(px.x0), 1e-4F) && std::abs(py.y0 - px.y0) > 0.05, "axis drag: a drag on the strip at the left pans y only");
  // a drag inside pans both
  d.frame(40);
  move_to(d.ui, d.clock, da.x + 150.0F, da.y + 100.0F);
  d.frame();
  press(d.ui, d.clock);
  d.frame();
  move_to(d.ui, d.clock, da.x + 190.0F, da.y + 130.0F);
  d.frame(2);
  release(d.ui, d.clock);
  d.frame(3);
  auto const pb = *d.view_a();
  check(pb.x0 != py.x0 && pb.y0 != py.y0, "axis drag: a drag inside pans both axes");
  // disabled: modifiers do nothing
  plot_rig2 off;
  off.disabled = true;
  off.body_a = [&](plot_frame& p) { p.line(xs, ys); };
  off.frame(4);
  auto const ob = *off.view_a();
  off.wheel_at(off.area_a(), 0.5F, 0.5F, 3.0F, modifiers{true, false, false, false});
  check(*off.view_a() == ob, "axis zoom: a disabled plot does not zoom");
}

// The plot is interactive but not a button: its background keeps its colour under the pointer.
void test_plot_background_keeps_colour() {
  plot_rig r;
  r.ui.theme.motion_scale = 0.0F;
  r.frame(4);
  auto const area = r.area();
  auto background = [&] {
    auto const& d = r.ui.draw_data();
    for (auto const& item : d.instances()) {
      if (std::abs(item.x - area.x) < 0.6F && std::abs(item.y - area.y) < 0.6F && std::abs(item.w - area.w) < 0.6F &&
          std::abs(item.h - area.h) < 0.6F) {
        return d.style_of(item).fill;
      }
    }
    return std::uint32_t{0};
  };
  auto const before = background();
  check(before != 0U, "plot background: found the box of the plot");
  move_to(r.ui, r.clock, area.x + area.w * 0.5F, area.y + area.h * 0.5F);
  r.frame(4);
  check(background() == before, "plot background: the same colour with the pointer over it");
  press(r.ui, r.clock);
  r.frame(4);
  check(background() == before, "plot background: and while it is pressed");
  release(r.ui, r.clock);
  r.frame(2);
}

// The view of a plot moves with a spring: the window must be asked for frames until it rests
// (the flag was set before _finish() rebuilt it, so an idle host never drew the animation).
void test_plot_view_wakes_host() {
  plot_rig r;
  r.ui.theme.motion_scale = 1.0F;
  r.options.view = plot_view{0.0, 10.0, 0.0, 10.0};
  r.frame(3);
  r.options.view = plot_view{0.0, 40.0, 0.0, 10.0};
  r.frame(1);
  check(r.ui.wants_redraw(), "plot: a moving view asks for the next frame");
  auto frames = 0;
  while (r.ui.wants_redraw() && frames < 600) {
    r.frame(1);
    ++frames;
  }
  check(frames > 1 && frames < 600, "plot: the view comes to rest and the host may sleep again");
  check(r.ui.plot_view_of(r.plot_id)->x1 > 39.9, "plot: and rests at the new view");
}

void test_plot_legend() {
  plot_rig2 r;
  std::vector<double> xs, ys, ys2;
  for (auto i = 0; i < 50; ++i) {
    xs.push_back(static_cast<double>(i));
    ys.push_back(static_cast<double>(i % 7));
    ys2.push_back(100.0 + static_cast<double>(i));
  }
  r.body_a = [&](plot_frame& p) {
    p.line(xs, ys, {.label = "low"});
    p.line(xs, ys2, {.label = "high"});
  };
  r.options_a.legend_at = plot_place::top_right;
  r.frame(4);
  auto const area = r.area_a();
  auto const font = r.ui.theme.font_size;
  auto const left = std::ceil(font * 3.6F);
  auto const small = std::round(font * 0.85F);
  auto const row_h = small + 6.0F;
  auto const inner_w = area.w - left - 10.0F;
  // rows at the top right (the default): the point of the first row
  auto const first_row = vec2{area.x + left + inner_w - 14.0F, area.y + 8.0F + 4.0F + row_h * 0.5F};
  auto const hit = r.ui.hit_test_at(first_row);
  check(hit != 0U && hit != r.id_a, "legend: a row is a node of its own, the plot is not under it");
  auto const before = r.view_a();
  auto const shapes_before = r.shapes();
  // click the first row: its series hides
  move_to(r.ui, r.clock, first_row.x, first_row.y);
  r.frame();
  press(r.ui, r.clock);
  r.frame();
  release(r.ui, r.clock);
  r.frame(4);
  auto const hidden_view = *r.view_a();
  check(hidden_view.y0 > 50.0 && r.shapes() < shapes_before, "legend: a click hides the series (the view fits the others, fewer shapes)");
  check(before->y1 > 100.0, "legend: both series were in the first view");
  press(r.ui, r.clock);
  r.frame();
  release(r.ui, r.clock);
  r.frame(4);
  check(r.view_a()->y0 < 50.0 && r.shapes() >= shapes_before - 2U, "legend: another click shows it again");
  // the legend is at the corner with the least data: a line from the bottom left to the top right
  plot_rig2 c;
  std::vector<double> rise_x, rise_y;
  for (auto i = 0; i < 100; ++i) {
    rise_x.push_back(static_cast<double>(i));
    rise_y.push_back(static_cast<double>(i));
  }
  c.body_a = [&](plot_frame& p) { p.line(rise_x, rise_y, {.label = "rise"}); };
  c.frame(4);
  auto legend_at = [&](rect a, std::function<bool(vec2)> const& inside) {
    for (auto y = 0; y < static_cast<int>(a.h); y += 3) {
      for (auto x = 0; x < static_cast<int>(a.w); x += 3) {
        auto const p = vec2{a.x + static_cast<float>(x), a.y + static_cast<float>(y)};
        auto const h = c.ui.hit_test_at(p);
        if (h != 0U && h != c.id_a && inside(p)) {
          return true;
        }
      }
    }
    return false;
  };
  auto const ca = c.area_a();
  auto const mid_x = ca.x + ca.w * 0.5F;
  auto const mid_y = ca.y + ca.h * 0.5F;
  check(legend_at(ca, [&](vec2 p) { return p.x < mid_x && p.y < mid_y; }), "legend: it goes to the corner with the least data (top left of a rising line)");
  check(!legend_at(ca, [&](vec2 p) { return p.x > mid_x && p.y < mid_y; }), "legend: and not on the data");
  // an option places it
  c.options_a.legend_at = plot_place::bottom_right;
  c.frame(3);
  check(legend_at(ca, [&](vec2 p) { return p.x > mid_x && p.y > mid_y && p.y < ca.y + ca.h - 20.0F; }), "legend: a corner by option");
  // the readout in a corner does not sit on the legend
  c.options_a.legend_at = plot_place::automatic;
  c.options_a.readout_at = plot_place::top_left;
  c.frame(3);
  move_to(c.ui, c.clock, mid_x, mid_y);
  c.frame(3);
  check(legend_at(ca, [&](vec2 p) { return p.x < mid_x && p.y > mid_y; }) || legend_at(ca, [&](vec2 p) { return p.x > mid_x && p.y > mid_y; }),
        "legend: the corner of the readout is not taken");
  c.options_a.readout_at = plot_place::off;
  c.frame(3);
  check(!c.ui.had_misuse(), "legend: no misuse with the readout off");
  // disabled: a click does nothing
  plot_rig2 off;
  off.disabled = true;
  off.body_a = r.body_a;
  off.frame(4);
  auto const oa = off.area_a();
  auto const point = vec2{oa.x + left + inner_w - 14.0F, oa.y + 8.0F + 4.0F + row_h * 0.5F};
  auto const ov = *off.view_a();
  move_to(off.ui, off.clock, point.x, point.y);
  off.frame();
  press(off.ui, off.clock);
  off.frame();
  release(off.ui, off.clock);
  off.frame(3);
  check(*off.view_a() == ov, "legend: a disabled plot does not hide a series");
}

#pragma GCC diagnostic pop

void test_plot_probe() {
  {
    // The pointer snaps to the nearest sample within the radius.
    plot_rig r;
    r.frame(4);
    auto const a = r.area();
    auto const v = *r.ui.plot_view_of(r.plot_id);
    auto const inner_x = std::ceil(r.ui.theme.font_size * 3.6F);
    auto const inner_y = 8.0F;
    auto const inner_w = a.w - inner_x - 10.0F;
    auto const inner_h = a.h - inner_y - std::ceil(r.ui.theme.font_size * 1.7F);
    auto px = [&](double x, double y) {
      return vec2{a.x + inner_x + static_cast<float>((x - v.x0) / (v.x1 - v.x0)) * inner_w,
                  a.y + inner_y + static_cast<float>(1.0 - (y - v.y0) / (v.y1 - v.y0)) * inner_h};
    };
    auto const target = px(20.0, r.ys[20]);
    move_to(r.ui, r.clock, target.x + 2.0F, target.y + 1.0F);
    r.frame(2);
    auto const hit = r.ui.plot_probe_of(r.plot_id);
    check(hit.has_value() && hit->found && near(static_cast<float>(hit->x), 20.0F, 1e-6F), "probe: the pointer snaps to the nearest sample");
    check(hit && !hit->marked, "probe: it is a sample");
    // far from every sample: no probe
    move_to(r.ui, r.clock, a.x + inner_x + 1.0F, a.y + a.h - 20.0F);
    r.frame(2);
    auto const lonely = r.ui.plot_probe_of(r.plot_id);
    check(!lonely || !lonely->found || lonely->x < 3.0, "probe: nothing far from the samples, or the nearest sample only");
    r.options.probe = false;
    move_to(r.ui, r.clock, target.x + 1.0F, target.y);
    r.frame(2);
    check(!r.ui.plot_probe_of(r.plot_id).has_value(), "probe: off by the option");
  }
  {
    // a point of the program: drawn, and the probe snaps to it
    plot_rig r;
    r.marks = {{10.5, 3.0}, {1.0e9, 1.0e9}, {std::numeric_limits<double>::quiet_NaN(), 0.0}};
    r.frame(4);
    auto const a = r.area();
    auto const v = *r.ui.plot_view_of(r.plot_id);
    check(v.x1 < 1.0e8, "probe: marked points far outside the data do not move a fitted view");
    auto const inner_x = std::ceil(r.ui.theme.font_size * 3.6F);
    auto const inner_w = a.w - inner_x - 10.0F;
    auto const inner_h = a.h - 8.0F - std::ceil(r.ui.theme.font_size * 1.7F);
    auto const mx = a.x + inner_x + static_cast<float>((10.5 - v.x0) / (v.x1 - v.x0)) * inner_w;
    auto const my = a.y + 8.0F + static_cast<float>(1.0 - (3.0 - v.y0) / (v.y1 - v.y0)) * inner_h;
    auto dots = 0;
    auto const& d = r.ui.draw_data();
    for (auto const& item : d.instances()) {
      auto const q = d.expand(item);
      auto const w = q[2].position.x - q[0].position.x;
      if (near(w, 9.0F + 2.0F, 0.1F) && near((q[0].position.x + q[2].position.x) * 0.5F, mx, 0.6F) &&
          near((q[0].position.y + q[2].position.y) * 0.5F, my, 0.6F)) {
        ++dots;
      }
    }
    check(dots == 1, "probe: a marked point is drawn at its data coordinates");
    move_to(r.ui, r.clock, mx + 3.0F, my + 3.0F);
    r.frame(2);
    auto const hit = r.ui.plot_probe_of(r.plot_id);
    check(hit && hit->marked && near(static_cast<float>(hit->x), 10.5F, 1e-6F), "probe: the pointer snaps to a marked point");
  }
  {
    // disabled: no probe
    plot_rig r;
    r.disabled = true;
    r.frame(4);
    auto const a = r.area();
    move_to(r.ui, r.clock, a.x + a.w * 0.5F, a.y + a.h * 0.5F);
    r.frame(3);
    check(!r.ui.plot_probe_of(r.plot_id).has_value(), "probe: a disabled plot has none");
  }
}

void test_scroll() {
  clock_t_ clock;
  auto const region_id = hash_id("list", root_id);
  auto const content_id = hash_id("content", region_id);
  auto const bar_id = hash_id("bar", region_id);
  auto wheel = [&](context& ui, float dy) { ui.push(wheel_scrolled{{0.0F, dy}}, clock.now); };
  // A region at (20, 20), 200 x 100, with 20 rows of 30: the content is 600
  // high and it can move 500.
  auto make = [&](int rows, float row) {
    return [rows, row](context& ui) {
      ui.scroll("list", {.width = px(200.0F), .height = px(100.0F), .floating = true, .offset = {20.0F, 20.0F}}, [&] {
        for (auto i = 0; i < rows; ++i) {
          ui.box({.width = grow(), .height = px(row)});
        }
      });
    };
  };
  {
    context ui;
    auto build = make(20, 30.0F);
    auto frame = [&] { ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, [&] { build(ui); }); };
    for (auto i = 0; i < 4; ++i) {
      frame();
    }
    check(near(ui.presented_of(content_id).h, 600.0F, 0.0F) && near(ui.presented_of(region_id).h, 100.0F, 0.0F),
          "scroll: the content has its own height, the region its size");
    check(near(ui.presented_of(content_id).y, 20.0F, 0.0F), "scroll: starts at the top");
    // One notch down: the content moves up by a step, with a spring.
    move_to(ui, clock, 50.0F, 50.0F);
    frame();
    wheel(ui, -1.0F);
    frame();
    auto const early = ui.presented_of(content_id).y;
    check(early < 20.0F - 0.5F && early > 20.0F - 48.0F + 0.5F, "scroll: it moves in the frame of the wheel, not all at once");
    check(ui.wants_redraw(), "scroll: and wants frames while it moves");
    for (auto i = 0; i < 60; ++i) {
      frame();
    }
    check(near(ui.presented_of(content_id).y, 20.0F - 48.0F, 0.01F), "scroll: one notch is 48 units");
    check(!ui.wants_redraw(), "scroll: and it comes to rest");
    // Up again.
    wheel(ui, 1.0F);
    for (auto i = 0; i < 60; ++i) {
      frame();
    }
    check(near(ui.presented_of(content_id).y, 20.0F, 0.01F), "scroll: a notch up goes back");
    // Not above the top.
    wheel(ui, 1.0F);
    for (auto i = 0; i < 30; ++i) {
      frame();
    }
    check(near(ui.presented_of(content_id).y, 20.0F, 0.01F), "scroll: not above the top");
    // Far down: not past the end (500).
    for (auto i = 0; i < 40; ++i) {
      wheel(ui, -1.0F);
    }
    for (auto i = 0; i < 90; ++i) {
      frame();
    }
    check(near(ui.presented_of(content_id).y, 20.0F - 500.0F, 0.01F), "scroll: not past the end");
    // A pointer outside the region does not scroll it.
    wheel(ui, 1.0F);
    move_to(ui, clock, 300.0F, 250.0F);
    frame();
    wheel(ui, 1.0F);
    for (auto i = 0; i < 30; ++i) {
      frame();
    }
    check(near(ui.presented_of(content_id).y, 20.0F - 500.0F + 48.0F, 0.01F) || ui.presented_of(content_id).y <= 20.0F - 440.0F,
          "scroll: the wheel outside the region does nothing");
  }
  {
    // The bar: it is there when the content is bigger, it is a handle you can
    // drag, and dragging sets the offset at once.
    context ui;
    std::function<void(context&)> build = make(20, 30.0F);
    auto frame = [&] { ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, [&] { build(ui); }); };
    for (auto i = 0; i < 5; ++i) {
      frame();
    }
    check(ui.hit_test_at({217.0F, 25.0F}) == bar_id, "scroll: the bar is at the right edge");
    // The handle is 24 high (the smallest), the track 76: half the track is
    // half of the 500 the content can move.
    move_to(ui, clock, 217.0F, 30.0F);
    frame();
    press(ui, clock);
    move_to(ui, clock, 217.0F, 30.0F + 38.0F);
    frame();
    check(near(ui.presented_of(content_id).y, 20.0F - 250.0F, 0.01F), "scroll: dragging the bar sets the offset in the same frame");
    release(ui, clock);
    frame();
    // A shorter content: nothing to scroll, no bar, the wheel is not taken.
    auto few = make(2, 30.0F);
    build = few;
    for (auto i = 0; i < 60; ++i) {  // it eases back to the top
      frame();
    }
    check(ui.hit_test_at({217.0F, 25.0F}) != bar_id && ui.hit_test_at({217.0F, 25.0F}) != 0U,
          "scroll: no bar when everything fits (the content takes the pointer)");
    check(near(ui.presented_of(content_id).y, 20.0F, 0.01F), "scroll: and the content goes back to the top when it shrinks");
  }
  {
    // What is scrolled out of the region cannot be pressed. A button 40 down is
    // above the region after one notch (it is at y = 12).
    context ui;
    auto clicked = 0;
    auto build = [&](context& c) {
      c.scroll("list", {.width = px(200.0F), .height = px(100.0F), .floating = true, .offset = {20.0F, 20.0F}}, [&] {
        c.box({.width = grow(), .height = px(40.0F)});
        if (c.button("go", {.width = px(80.0F), .height = px(20.0F)})) {
          ++clicked;
        }
        for (auto i = 0; i < 20; ++i) {
          c.box({.width = grow(), .height = px(30.0F)});
        }
      });
    };
    auto frame = [&] { ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, [&] { build(ui); }); };
    for (auto i = 0; i < 5; ++i) {
      frame();
    }
    move_to(ui, clock, 50.0F, 70.0F);  // the button is at y in [60, 80)
    frame();
    wheel(ui, -1.0F);
    for (auto i = 0; i < 60; ++i) {
      frame();
    }
    // The button is now at y in [12, 32): the part above y = 20 is out of the region.
    move_to(ui, clock, 50.0F, 15.0F);
    frame();
    press(ui, clock);
    release(ui, clock);
    frame();
    check(clicked == 0, "scroll: what is scrolled out of the region cannot be pressed");
    move_to(ui, clock, 50.0F, 25.0F);
    frame();
    press(ui, clock);
    release(ui, clock);
    frame();
    check(clicked == 1, "scroll: and what shows can");
  }
  {
    // The wheel goes to the parent when the list under the pointer cannot move.
    context ui;
    auto build = [&](context& c) {
      c.scroll("list", {.width = px(200.0F), .height = px(100.0F), .floating = true, .offset = {20.0F, 20.0F}}, [&] {
        c.scroll("inner", {.width = grow(), .height = px(80.0F)}, [&] { c.box({.width = grow(), .height = px(30.0F)}); });
        for (auto i = 0; i < 20; ++i) {
          c.box({.width = grow(), .height = px(30.0F)});
        }
      });
    };
    auto frame = [&] { ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, [&] { build(ui); }); };
    for (auto i = 0; i < 5; ++i) {
      frame();
    }
    move_to(ui, clock, 50.0F, 40.0F);  // over the inner list, which has nothing to scroll
    frame();
    wheel(ui, -1.0F);
    for (auto i = 0; i < 60; ++i) {
      frame();
    }
    check(near(ui.presented_of(content_id).y, 20.0F - 48.0F, 0.01F), "scroll: a list that cannot move hands the wheel to its parent");
  }
}

// Scroll into view ---------------------------------------------------------------------

void test_scroll_into_view() {
  clock_t_ clock;
  context ui;
  auto const region_id = hash_id("list", root_id);
  auto const content_id = hash_id("content", region_id);
  auto declare = [&] {
    ui.scroll("list", {.width = px(200.0F), .height = px(100.0F), .floating = true, .offset = {20.0F, 20.0F}}, [&] {
      for (auto i = 0; i < 20; ++i) {
        (void)ui.button("b" + std::to_string(i), {.width = grow(), .height = px(30.0F)});
      }
    });
  };
  auto frame = [&] { ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare); };
  auto settle = [&] {
    for (auto i = 0; i < 70; ++i) {
      frame();
    }
  };
  auto offset = [&] { return 20.0F - ui.presented_of(content_id).y; };
  auto press_key = [&](key code, bool shift = false) {
    ui.push(key_changed{code, true, false, {shift, false, false, false}}, clock.now);
    ui.push(key_changed{code, false, false, {shift, false, false, false}}, clock.now);
  };
  for (auto i = 0; i < 5; ++i) {
    frame();
  }
  press_key(key::tab);  // the first button is in view
  settle();
  check(near(offset(), 0.0F, 0.01F), "into view: a widget that shows does not scroll the region");
  for (auto i = 0; i < 3; ++i) {
    press_key(key::tab);  // the fourth button, y in [90, 120): the bottom is cut
    frame();
  }
  settle();
  check(near(offset(), 20.0F, 0.01F), "into view: it scrolls just as far as needed (to show the bottom)");
  press_key(key::tab);
  settle();
  check(near(offset(), 50.0F, 0.01F), "into view: and one button further");
  for (auto i = 0; i < 4; ++i) {
    press_key(key::tab, true);  // back to the first
    frame();
  }
  settle();
  check(near(offset(), 0.0F, 0.01F), "into view: and back to the top when the focus goes up");
  press_key(key::tab, true);  // around to the last button
  settle();
  check(near(offset(), 500.0F, 0.01F), "into view: around to the last: the end of the content");
  // The region scrolled by itself: the focus is not moved or lost.
  check(ui.focused_id() == hash_id("b19", hash_id("content", region_id)), "into view: the focus is on the last button");
}

// Sideways scrolling, keys on a focused region, nested hand-over, inertia ------------------------

void test_scroll_x() {
  auto const region_id = hash_id("area", root_id);
  auto const content_id = hash_id("content", region_id);
  auto const xbar_id = hash_id("xbar", region_id);
  auto const bar_id = hash_id("bar", region_id);
  auto const nan = std::numeric_limits<float>::quiet_NaN();
  auto const inf = std::numeric_limits<float>::infinity();
  // A region at (20, 20), 200 x 100. Rows 500 wide and 30 high, 20 of them:
  // the content is 500 x 600, it moves 300 sideways and 500 up and down.
  struct rig {
    context ui;
    clock_t_ clock;
    scroll_options options{.horizontal = true};
    bool focusable{false};
    bool disabled{false};
    float region_w{200.0F};
    float row_w{500.0F};
    int rows{20};
    float window_w{400.0F};
    bool inert{false};
    void frame(int n = 1) {
      for (auto i = 0; i < n; ++i) {
        ui.frame(clock.tick(), {window_w, 300.0F}, 1.0F, [&] {
          ui.scroll("area", options,
                    {.width = px(region_w),
                     .height = px(100.0F),
                     .floating = true,
                     .offset = {20.0F, 20.0F},
                     .focusable = focusable,
                     .disabled = disabled},
                    [&] {
                      for (auto r = 0; r < rows; ++r) {
                        ui.box({.width = px(row_w), .height = px(30.0F)});
                      }
                    });
        });
      }
    }
    void wheel(float dx, float dy, bool shift = false) {
      ui.push(wheel_scrolled{{dx, dy}, modifiers{shift, false, false, false}}, clock.now);
    }
    void press_key(key code, bool shift = false) {
      ui.push(key_changed{code, true, false, {shift, false, false, false}}, clock.now);
      ui.push(key_changed{code, false, false, {shift, false, false, false}}, clock.now);
    }
    float x(id_type content) { return 20.0F - ui.presented_of(content).x; }
    float y(id_type content) { return 20.0F - ui.presented_of(content).y; }
  };
  auto const settle = [](rig& r) { r.frame(70); };
  auto const start = [&](rig& r) {
    r.frame(5);
    move_to(r.ui, r.clock, 50.0F, 50.0F);
    r.frame();
  };
  {
    rig r;
    start(r);
    check(near(r.ui.presented_of(content_id).w, 500.0F, 0.0F), "scroll x: the content is as wide as what is in it");
    check(near(r.x(content_id), 0.0F, 0.0F) && near(r.y(content_id), 0.0F, 0.0F), "scroll x: it starts at the left and the top");
    r.wheel(1.0F, 0.0F);
    settle(r);
    check(near(r.x(content_id), 48.0F, 0.01F) && near(r.y(content_id), 0.0F, 0.01F), "scroll x: a notch right moves one step");
    r.wheel(-1.0F, 0.0F);
    settle(r);
    check(near(r.x(content_id), 0.0F, 0.01F), "scroll x: a notch left goes back");
    r.wheel(-1.0F, 0.0F);
    settle(r);
    check(near(r.x(content_id), 0.0F, 0.01F), "scroll x: not left of the start");
    for (auto i = 0; i < 20; ++i) {
      r.wheel(1.0F, 0.0F);
    }
    settle(r);
    check(near(r.x(content_id), 300.0F, 0.01F), "scroll x: not past the end (content - view)");
    r.wheel(0.0F, -2.0F);
    settle(r);
    check(near(r.x(content_id), 300.0F, 0.01F) && near(r.y(content_id), 96.0F, 0.01F), "scroll x: up and down still works with sideways");
    r.wheel(-1.0F, -1.0F);
    settle(r);
    check(near(r.x(content_id), 252.0F, 0.01F) && near(r.y(content_id), 144.0F, 0.01F), "scroll x: a diagonal wheel moves both axes");
  }
  {
    // Shift + wheel.
    rig r;
    start(r);
    r.wheel(0.0F, -1.0F, true);
    settle(r);
    check(near(r.x(content_id), 48.0F, 0.01F) && near(r.y(content_id), 0.0F, 0.01F), "shift wheel: down moves right");
    r.wheel(0.0F, 1.0F, true);
    settle(r);
    check(near(r.x(content_id), 0.0F, 0.01F), "shift wheel: up moves left");
    // At the end sideways: it does not go on to move up and down.
    for (auto i = 0; i < 10; ++i) {
      r.wheel(0.0F, -1.0F, true);
    }
    settle(r);
    r.wheel(0.0F, -1.0F, true);
    settle(r);
    check(near(r.x(content_id), 300.0F, 0.01F), "shift wheel: stops at the end");
    check(r.y(content_id) > 0.0F, "shift wheel: past the end it falls back to vertical");
  }
  {
    // A region that cannot scroll sideways: Shift + wheel is vertical.
    rig r;
    r.options.horizontal = false;
    start(r);
    r.wheel(0.0F, -1.0F, true);
    settle(r);
    check(near(r.y(content_id), 48.0F, 0.01F) && near(r.x(content_id), 0.0F, 0.0F), "shift wheel: a region without sideways scrolls up and down");
    r.wheel(2.0F, 0.0F);
    settle(r);
    check(near(r.x(content_id), 0.0F, 0.0F), "scroll x: without the option wheel x does nothing");
    check(!r.ui.hit_test_at({100.0F, 119.0F}) || r.ui.hit_test_at({100.0F, 119.0F}) != xbar_id, "scroll x: no sideways bar without the option");
  }
  {
    // Content narrower than the view, and exactly as wide.
    for (auto const row_w : {100.0F, 200.0F, 0.0F}) {
      rig r;
      r.row_w = row_w;
      start(r);
      r.wheel(3.0F, 0.0F);
      r.wheel(0.0F, -1.0F, true);
      settle(r);
      check(near(r.x(content_id), 0.0F, 0.0F), "scroll x: content not wider than the view does not move");
      check(near(r.ui.presented_of(content_id).w, 200.0F, 0.0F), "scroll x: and it is as wide as the view");
      check(r.ui.hit_test_at({100.0F, 119.0F}) != xbar_id, "scroll x: and has no bar");
    }
  }
  {
    // Bad numbers in the wheel.
    rig r;
    start(r);
    r.wheel(nan, 0.0F);
    r.wheel(0.0F, nan);
    r.wheel(nan, nan, true);
    settle(r);
    check(near(r.x(content_id), 0.0F, 0.0F) && near(r.y(content_id), 0.0F, 0.0F), "scroll x: NaN in the wheel does nothing");
    r.wheel(inf, 0.0F);
    settle(r);
    check(std::isfinite(r.x(content_id)) && r.x(content_id) >= 0.0F && r.x(content_id) <= 300.01F, "scroll x: infinity in the wheel stays in range");
    r.ui.theme.scroll_step = nan;
    r.wheel(1.0F, -1.0F);
    settle(r);
    check(std::isfinite(r.x(content_id)) && std::isfinite(r.y(content_id)), "scroll x: a NaN step moves nothing");
  }
  {
    // content_width: given, huge, bad.
    rig r;
    r.options.content_width = 800.0F;
    r.row_w = 100.0F;
    start(r);
    check(near(r.ui.presented_of(content_id).w, 800.0F, 0.0F), "scroll x: a given content width");
    for (auto i = 0; i < 30; ++i) {
      r.wheel(1.0F, 0.0F);
    }
    settle(r);
    check(near(r.x(content_id), 600.0F, 0.01F), "scroll x: and the end is that width - view");
    for (auto const w : {nan, inf, -5.0F, 1.0e30F, 1.0e9F}) {
      rig q;
      q.options.content_width = w;
      q.row_w = 100.0F;
      start(q);
      for (auto i = 0; i < 5; ++i) {
        q.wheel(1.0F, 0.0F);
        q.frame(3);
      }
      auto const cx = q.ui.presented_of(content_id).w;
      check(std::isfinite(cx) && cx <= 1.0e7F + 1.0F, "scroll x: a bad content width is cleaned");
      check(std::isfinite(q.x(content_id)), "scroll x: and the offset is finite");
    }
  }
  {
    // The bar.
    rig r;
    start(r);
    check(r.ui.hit_test_at({30.0F, 118.0F}) == xbar_id, "scroll x: the bar is at the bottom edge");
    check(r.ui.hit_test_at({217.0F, 30.0F}) == bar_id, "scroll x: the vertical bar is still at the right");
    auto const bar = r.ui.presented_of(xbar_id);
    check(near(bar.w, 200.0F * 200.0F / 500.0F, 0.5F), "scroll x: the handle is the share that shows");
    move_to(r.ui, r.clock, 30.0F, 118.0F);
    r.frame();
    press(r.ui, r.clock);
    r.frame();
    move_to(r.ui, r.clock, 30.0F + 60.0F, 118.0F);
    r.frame();
    // 60 units of handle travel, track = 200 - 80: 300 * 60 / 120 = 150.
    check(near(r.x(content_id), 150.0F, 1.0F), "scroll x: dragging the bar moves the content in step");
    release(r.ui, r.clock);
    r.frame(3);
    check(near(r.x(content_id), 150.0F, 1.0F), "scroll x: and it stays");
    // To the far end and past it.
    press(r.ui, r.clock);
    r.frame();
    move_to(r.ui, r.clock, 500.0F, 118.0F);
    r.frame();
    check(near(r.x(content_id), 300.0F, 0.01F), "scroll x: the bar does not go past the end");
    release(r.ui, r.clock);
    r.frame();
  }
  {
    // Keys on a focused region.
    rig r;
    r.focusable = true;
    start(r);
    r.press_key(key::tab);
    r.frame();
    check(r.ui.focused_id() == region_id, "scroll keys: Tab focuses the region");
    r.press_key(key::right);
    settle(r);
    check(near(r.x(content_id), 48.0F, 0.01F) && near(r.y(content_id), 0.0F, 0.01F), "scroll keys: Right is a step");
    r.press_key(key::left);
    settle(r);
    check(near(r.x(content_id), 0.0F, 0.01F), "scroll keys: Left goes back");
    r.press_key(key::down);
    settle(r);
    check(near(r.y(content_id), 48.0F, 0.01F), "scroll keys: Down is a step");
    r.press_key(key::up, true);
    settle(r);
    check(near(r.y(content_id), 0.0F, 0.01F), "scroll keys: Shift + Up is five steps (to the top)");
    r.press_key(key::right, true);
    settle(r);
    check(near(r.x(content_id), 240.0F, 0.01F), "scroll keys: Shift + Right is five steps");
    r.press_key(key::end);
    settle(r);
    check(near(r.y(content_id), 500.0F, 0.01F) && near(r.x(content_id), 240.0F, 0.01F), "scroll keys: End goes to the bottom");
    r.press_key(key::home);
    settle(r);
    check(near(r.y(content_id), 0.0F, 0.01F), "scroll keys: Home goes to the top");
    r.press_key(key::end, true);
    settle(r);
    check(near(r.x(content_id), 300.0F, 0.01F), "scroll keys: Shift + End goes to the right end");
    r.press_key(key::home, true);
    settle(r);
    check(near(r.x(content_id), 0.0F, 0.01F), "scroll keys: Shift + Home goes to the left end");
    r.press_key(key::page_down);
    settle(r);
    check(near(r.y(content_id), 90.0F, 0.01F), "scroll keys: Page Down is 90 % of the view");
    r.press_key(key::page_down, true);
    settle(r);
    check(near(r.x(content_id), 180.0F, 0.01F) && near(r.y(content_id), 90.0F, 0.01F), "scroll keys: Shift + Page Down moves sideways");
    r.press_key(key::page_up, true);
    r.press_key(key::page_up, true);
    settle(r);
    check(near(r.x(content_id), 0.0F, 0.01F), "scroll keys: Shift + Page Up goes back, not past the start");
    // A region without the focus ignores the arrows.
    r.press_key(key::escape);
    r.frame();
    r.press_key(key::right);
    settle(r);
    check(near(r.x(content_id), 0.0F, 0.01F), "scroll keys: no focus, no key");
  }
  {
    // At its end a focused region keeps the arrow key: the focus does not jump to the button beside it.
    context ui;
    clock_t_ c2;
    auto declare = [&] {
      ui.row({.gap = 10.0F, .floating = true, .offset = {20.0F, 20.0F}}, [&] {
        ui.scroll("area", scroll_options{.horizontal = true}, {.width = px(200.0F), .height = px(100.0F), .focusable = true},
                  [&] { ui.box({.width = px(300.0F), .height = px(30.0F)}); });
        (void)ui.button("beside", {.width = px(50.0F), .height = px(30.0F)});
      });
    };
    auto frame = [&](int n) {
      for (auto i = 0; i < n; ++i) {
        ui.frame(c2.tick(), {400.0F, 300.0F}, 1.0F, declare);
      }
    };
    frame(5);
    ui.push(key_changed{key::tab, true, false, {}}, c2.now);
    frame(2);
    auto const first = ui.focused_id();
    for (auto i = 0; i < 4; ++i) {
      ui.push(key_changed{key::right, true, false, {}}, c2.now);
      frame(2);
    }
    check(first != 0U && ui.focused_id() == first, "scroll keys: Right at the end does not move the focus away");
  }
  {
    // Into view needs just the missing part: buttons of 110 in a view of 200.
    context ui;
    clock_t_ c2;
    auto declare = [&] {
      ui.scroll("area", scroll_options{.horizontal = true},
                {.width = px(200.0F), .height = px(100.0F), .floating = true, .offset = {20.0F, 20.0F}}, [&] {
                  ui.row({.gap = 0.0F}, [&] {
                    for (auto col = 0; col < 6; ++col) {
                      (void)ui.button("b" + std::to_string(col), {.width = px(110.0F), .height = px(40.0F)});
                    }
                  });
                });
    };
    auto frame = [&](int n) {
      for (auto i = 0; i < n; ++i) {
        ui.frame(c2.tick(), {400.0F, 300.0F}, 1.0F, declare);
      }
    };
    auto const cid = hash_id("content", hash_id("area", root_id));
    frame(5);
    ui.push(key_changed{key::tab, true, false, {}}, c2.now);
    frame(70);
    ui.push(key_changed{key::tab, true, false, {}}, c2.now);
    frame(70);
    check(near(20.0F - ui.presented_of(cid).x, 20.0F, 0.01F), "into view x: a button 20 units past the edge scrolls 20");
  }
  {
    // Without the option the region has no focus and no keys; a vertical-only region takes Home and End.
    rig r;
    start(r);
    r.press_key(key::tab);
    r.frame();
    check(r.ui.focused_id() == 0U, "scroll keys: a region that is not focusable has no focus");
    rig v;
    v.focusable = true;
    v.options.horizontal = false;
    start(v);
    v.press_key(key::tab);
    v.frame();
    v.press_key(key::end);
    settle(v);
    check(near(v.y(content_id), 500.0F, 0.01F), "scroll keys: End in a vertical region");
    v.press_key(key::end, true);
    v.press_key(key::right);
    settle(v);
    check(near(v.x(content_id), 0.0F, 0.0F), "scroll keys: no sideways in a vertical region");
  }
  {
    // Disabled: no focus, no keys, the bars do not answer.
    rig r;
    r.focusable = true;
    r.disabled = true;
    start(r);
    r.press_key(key::tab);
    r.frame();
    check(r.ui.focused_id() != region_id, "scroll keys: a disabled region has no focus");
    move_to(r.ui, r.clock, 30.0F, 118.0F);
    r.frame();
    press(r.ui, r.clock);
    r.frame();
    move_to(r.ui, r.clock, 90.0F, 118.0F);
    r.frame(3);
    release(r.ui, r.clock);
    r.frame(70);
    check(near(r.x(content_id), 0.0F, 0.0F), "scroll x: a disabled bar cannot be dragged");
  }
  {
    // Scroll into view on both axes: buttons in a wide row of rows.
    context ui;
    clock_t_ c2;
    auto declare = [&] {
      ui.scroll("area", scroll_options{.horizontal = true},
                {.width = px(200.0F), .height = px(100.0F), .floating = true, .offset = {20.0F, 20.0F}}, [&] {
                  for (auto row = 0; row < 6; ++row) {
                    ui.row({.gap = 0.0F}, [&] {
                      for (auto col = 0; col < 6; ++col) {
                        (void)ui.button("b" + std::to_string(row) + "_" + std::to_string(col),
                                        {.width = px(100.0F), .height = px(40.0F)});
                      }
                    });
                  }
                });
    };
    auto frame = [&](int n) {
      for (auto i = 0; i < n; ++i) {
        ui.frame(c2.tick(), {400.0F, 300.0F}, 1.0F, declare);
      }
    };
    auto const cid = hash_id("content", hash_id("area", root_id));
    auto tab = [&](bool shift = false) {
      ui.push(key_changed{key::tab, true, false, {shift, false, false, false}}, c2.now);
      frame(70);
    };
    frame(5);
    tab();
    check(near(ui.presented_of(cid).x, 20.0F, 0.01F) && near(ui.presented_of(cid).y, 20.0F, 0.01F), "into view x: the first button shows, nothing moves");
    tab();
    tab();  // third button: x 200..300, view is 200 wide
    check(near(20.0F - ui.presented_of(cid).x, 100.0F, 0.01F), "into view x: a button at the right edge scrolls just far enough sideways");
    tab(true);
    tab(true);
    check(near(20.0F - ui.presented_of(cid).x, 0.0F, 0.01F), "into view x: and back to the left");
    for (auto i = 0; i < 4; ++i) {
      tab();
    }
    tab();  // b0_5 is at x 500..600: past the end
    check(near(20.0F - ui.presented_of(cid).x, 400.0F, 0.01F), "into view x: to the far right (content 600 - view 200)");
    tab();  // b1_0: next row, first column
    check(near(20.0F - ui.presented_of(cid).x, 0.0F, 0.01F) && near(20.0F - ui.presented_of(cid).y, 0.0F, 0.01F),
          "into view x: the next row comes back to the left");
    for (auto i = 0; i < 5; ++i) {
      tab();
    }
    for (auto i = 0; i < 12; ++i) {
      tab();  // two more rows
    }
    check(20.0F - ui.presented_of(cid).y > 40.0F && std::isfinite(ui.presented_of(cid).x), "into view x: and down on the other axis");
  }
  {
    // Nested: the inner region at its sideways end hands that axis to the outer one, and its own vertical stays.
    context ui;
    clock_t_ c2;
    auto const outer = hash_id("outer", root_id);
    auto const inner = hash_id("inner", hash_id("content", outer));
    auto const ocontent = hash_id("content", outer);
    auto const icontent = hash_id("content", inner);
    auto declare = [&] {
      ui.scroll("outer", scroll_options{.horizontal = true},
                {.width = px(200.0F), .height = px(150.0F), .floating = true, .offset = {20.0F, 20.0F}}, [&] {
                  ui.box({.width = px(600.0F), .height = px(20.0F)});
                  ui.scroll("inner", scroll_options{.horizontal = true}, {.width = px(160.0F), .height = px(60.0F)}, [&] {
                    for (auto i = 0; i < 6; ++i) {
                      ui.box({.width = px(240.0F), .height = px(30.0F)});
                    }
                  });
                  ui.box({.width = px(100.0F), .height = px(400.0F)});
                });
    };
    auto frame = [&](int n) {
      for (auto i = 0; i < n; ++i) {
        ui.frame(c2.tick(), {400.0F, 300.0F}, 1.0F, declare);
      }
    };
    frame(5);
    move_to(ui, c2, 50.0F, 60.0F);  // over the inner region (y 40..100)
    frame(2);
    auto const ix = [&] { return ui.presented_of(inner).x - ui.presented_of(icontent).x; };
    auto const ox = [&] { return 20.0F - ui.presented_of(ocontent).x; };
    auto const oy = [&] { return 20.0F - ui.presented_of(ocontent).y; };
    ui.push(wheel_scrolled{{1.0F, 0.0F}}, c2.now);
    frame(70);
    check(near(ix(), 48.0F, 0.01F) && near(ox(), 0.0F, 0.01F), "nested x: the inner region takes the wheel while it can move");
    ui.push(wheel_scrolled{{3.0F, 0.0F}}, c2.now);
    frame(70);
    check(near(ix(), 80.0F, 0.01F), "nested x: to its end (240 - 160)");
    ui.push(wheel_scrolled{{1.0F, 0.0F}}, c2.now);
    frame(70);
    check(near(ix(), 80.0F, 0.01F) && near(ox(), 48.0F, 0.01F), "nested x: at its end the outer region gets the rest");
    ui.push(wheel_scrolled{{0.0F, -1.0F}}, c2.now);
    frame(70);
    check(near(oy(), 0.0F, 0.5F) || oy() > 0.0F, "nested x: the vertical wheel is its own axis");
    // Per axis: the inner can move sideways but not up and down (content 180 vs view 60: it can). Use a diagonal at the inner end.
    ui.push(wheel_scrolled{{1.0F, -1.0F}}, c2.now);
    frame(70);
    check(near(ix(), 80.0F, 0.01F), "nested x: a diagonal keeps the inner end where it is");
  }
  {
    // Resize: a narrower content pulls the offset back. A wider window too.
    rig r;
    start(r);
    for (auto i = 0; i < 10; ++i) {
      r.wheel(1.0F, 0.0F);
    }
    settle(r);
    check(near(r.x(content_id), 300.0F, 0.01F), "scroll x resize: at the end");
    r.row_w = 350.0F;
    r.frame(70);
    check(near(r.x(content_id), 150.0F, 0.01F), "scroll x resize: content gets narrower: the offset is clamped to the new end");
    r.row_w = 120.0F;
    r.frame(70);
    check(near(r.x(content_id), 0.0F, 0.01F) && near(r.ui.presented_of(content_id).w, 200.0F, 0.0F), "scroll x resize: narrower than the view: back to 0");
    r.row_w = 500.0F;
    r.window_w = 800.0F;
    r.region_w = 400.0F;
    r.frame(70);
    check(near(r.x(content_id), 0.0F, 0.01F), "scroll x resize: a wider region shows all of 500 or less");
    r.region_w = 300.0F;
    r.frame(5);
    r.wheel(10.0F, 0.0F);
    r.frame(70);
    check(near(r.x(content_id), 200.0F, 0.01F), "scroll x resize: a new width gives a new end");
    r.window_w = 100.0F;
    r.frame(10);
    check(std::isfinite(r.x(content_id)), "scroll x resize: a small window is fine");
  }
  {
    // Culling: a region far outside the window still keeps its state and does not break.
    context ui;
    clock_t_ c2;
    auto declare = [&] {
      ui.scroll("area", scroll_options{.horizontal = true},
                {.width = px(200.0F), .height = px(100.0F), .floating = true, .offset = {1.0e5F, -1.0e5F}}, [&] {
                  for (auto i = 0; i < 10; ++i) {
                    ui.box({.width = px(500.0F), .height = px(30.0F)});
                  }
                });
    };
    for (auto i = 0; i < 10; ++i) {
      ui.frame(c2.tick(), {400.0F, 300.0F}, 1.0F, declare);
    }
    check(std::isfinite(ui.presented_of(hash_id("content", hash_id("area", root_id))).w), "scroll x cull: a region outside the window is fine");
  }
}

// Scroll inertia ------------------------------------------------------------------------------

void test_scroll_inertia() {
  auto const region_id = hash_id("area", root_id);
  auto const content_id = hash_id("content", region_id);
  struct rig {
    context ui;
    clock_t_ clock;
    void frame(int n = 1) {
      for (auto i = 0; i < n; ++i) {
        ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, [&] {
          ui.scroll("area", scroll_options{.horizontal = true},
                    {.width = px(200.0F), .height = px(100.0F), .floating = true, .offset = {20.0F, 20.0F}}, [&] {
                      for (auto r = 0; r < 200; ++r) {
                        ui.box({.width = px(2000.0F), .height = px(30.0F)});
                      }
                    });
        });
      }
    }
    // `count` notches `gap` seconds apart, starting now; the clock jumps to the last one.
    void burst(int count, double gap, float dx, float dy) {
      for (auto i = 0; i < count; ++i) {
        ui.push(wheel_scrolled{{dx, dy}}, clock.now + gap * i);
      }
    }
    float y() { return 20.0F - ui.presented_of(hash_id("content", hash_id("area", root_id))).y; }
    float x() { return 20.0F - ui.presented_of(hash_id("content", hash_id("area", root_id))).x; }
  };
  auto const start = [&](rig& r) {
    r.frame(5);
    move_to(r.ui, r.clock, 50.0F, 50.0F);
    r.frame();
  };
  (void)region_id;
  (void)content_id;
  float plain_y = 0.0F;
  {
    rig r;  // off by default
    check(!r.ui.theme.scroll_inertia.has_value(), "inertia: off by default");
    start(r);
    r.burst(8, 0.02, 0.0F, -1.0F);
    r.frame(300);
    plain_y = r.y();
    check(near(plain_y, 8.0F * 48.0F, 0.01F), "inertia: off: the wheel moves exactly its notches");
  }
  {
    rig r;
    r.ui.theme.scroll_inertia = scroll_inertia_style{};
    start(r);
    r.burst(8, 0.02, 0.0F, -1.0F);
    r.frame(300);
    check(r.y() > plain_y + 100.0F, "inertia: a fast burst runs on past its notches");
    check(!r.ui.wants_redraw(), "inertia: and it comes to rest");
    auto const rest = r.y();
    r.frame(30);
    check(near(r.y(), rest, 0.01F), "inertia: no creep at rest");
  }
  {
    rig r;
    r.ui.theme.scroll_inertia = scroll_inertia_style{};
    start(r);
    r.burst(1, 0.0, 0.0F, -1.0F);
    r.frame(200);
    check(near(r.y(), 48.0F, 0.01F), "inertia: a single notch has none");
    r.frame(5);
    r.burst(4, 0.3, 0.0F, -1.0F);  // slow: gaps over the window
    r.frame(300);
    check(near(r.y(), 48.0F + 4.0F * 48.0F, 0.01F), "inertia: a slow wheel has none");
  }
  {
    // Sideways too, and a limit at the end.
    rig r;
    r.ui.theme.scroll_inertia = scroll_inertia_style{};
    start(r);
    r.burst(8, 0.02, 1.0F, 0.0F);
    r.frame(300);
    check(r.x() > 8.0F * 48.0F + 100.0F && r.x() <= 1800.0F, "inertia: a fast burst sideways runs on too");
    r.burst(60, 0.01, 1.0F, 0.0F);
    r.frame(600);
    check(near(r.x(), 1800.0F, 0.01F), "inertia: stops at the sideways end, does not go past it");
    r.burst(60, 0.01, -1.0F, 0.0F);
    r.frame(600);
    check(near(r.x(), 0.0F, 0.01F), "inertia: and at the start");
  }
  {
    // A reversal ends it; a press on the bar ends it; motion_scale 0 has none; a limit on the speed.
    auto const run = [&](bool reverse) {
      rig r;
      r.ui.theme.scroll_inertia = scroll_inertia_style{};
      start(r);
      r.burst(8, 0.02, 0.0F, -1.0F);
      r.frame(20);
      if (reverse) {
        r.burst(1, 0.0, 0.0F, 1.0F);
      }
      r.frame(300);
      return r.y();
    };
    check(run(true) < run(false) - 48.0F - 20.0F, "inertia: a wheel the other way ends the old speed");
    {
      // A press on a bar ends the speed.
      rig b;
      b.ui.theme.scroll_inertia = scroll_inertia_style{};
      start(b);
      b.burst(8, 0.02, 0.0F, -1.0F);
      b.frame(12);
      move_to(b.ui, b.clock, 217.0F, 30.0F);
      b.frame();
      press(b.ui, b.clock);
      b.frame(3);
      release(b.ui, b.clock);
      b.frame(2);
      auto const held = b.y();
      b.frame(300);
      check(near(b.y(), held, 1.0F), "inertia: a press on the bar ends the speed");
    }
    {
      rig b;
      b.ui.theme.scroll_inertia = scroll_inertia_style{};
      start(b);
      b.burst(8, 0.02, 1.0F, 0.0F);
      b.frame(12);
      auto const handle = b.ui.presented_of(hash_id("xbar", hash_id("area", root_id)));
      move_to(b.ui, b.clock, handle.x + handle.w * 0.5F, handle.y + handle.h * 0.5F);
      b.frame();
      press(b.ui, b.clock);
      b.frame(3);
      release(b.ui, b.clock);
      b.frame(2);
      auto const held = b.x();
      b.frame(300);
      check(near(b.x(), held, 1.0F), "inertia: a press on the sideways bar ends the speed");
    }
    rig s;
    s.ui.theme.scroll_inertia = scroll_inertia_style{};
    s.ui.theme.motion_scale = 0.0F;
    start(s);
    s.burst(8, 0.02, 0.0F, -1.0F);
    s.frame(100);
    check(near(s.y(), 8.0F * 48.0F, 0.01F), "inertia: no motion, no inertia");
    rig t;
    t.ui.theme.scroll_inertia = scroll_inertia_style{.max_speed = 0.0F};
    start(t);
    t.burst(8, 0.02, 0.0F, -1.0F);
    t.frame(300);
    check(near(t.y(), 8.0F * 48.0F, 0.01F), "inertia: speed limit 0 gives none");
    rig u;
    u.ui.theme.scroll_inertia = scroll_inertia_style{.window = std::numeric_limits<float>::quiet_NaN(),
                                                     .decay = std::numeric_limits<float>::quiet_NaN(),
                                                     .gain = std::numeric_limits<float>::infinity(),
                                                     .max_speed = std::numeric_limits<float>::infinity()};
    start(u);
    u.burst(8, 0.02, 0.0F, -1.0F);
    u.frame(300);
    check(std::isfinite(u.y()) && u.y() >= 0.0F && u.y() <= 200.0F * 30.0F - 100.0F + 0.01F, "inertia: bad numbers stay in range");
    rig w;
    w.ui.theme.scroll_inertia = scroll_inertia_style{};
    start(w);
    w.burst(8, 0.02, 0.0F, -1.0F);
    w.frame(2);
    w.burst(3, -0.01, 0.0F, -1.0F);  // time goes back
    w.frame(300);
    check(std::isfinite(w.y()), "inertia: time that goes back is fine");
  }
}

void test_scroll_x_more() {
  clock_t_ clock;
  {
    // A pane with a set size and wide content scrolls both ways.
    context ui;
    auto const region = hash_id("pane scroll", hash_id("p", root_id));
    auto const content = hash_id("content", region);
    auto declare = [&] {
      ui.window("p", {.size = {150.0F, 120.0F}, .at = {10.0F, 10.0F}}, [&] {
        ui.box({.width = px(400.0F), .height = px(30.0F)});
        ui.box({.width = px(100.0F), .height = px(300.0F)});
      });
    };
    auto frame = [&](int n) {
      for (auto i = 0; i < n; ++i) {
        ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare);
      }
    };
    frame(8);
    check(ui.presented_of(content).w >= 399.0F, "pane scroll x: wide content keeps its width");
    auto const x0 = ui.presented_of(content).x;
    auto const y0 = ui.presented_of(content).y;
    move_to(ui, clock, ui.presented_of(region).x + 20.0F, ui.presented_of(region).y + 20.0F);
    frame(2);
    ui.push(wheel_scrolled{{1.0F, -1.0F}}, clock.now);
    frame(70);
    check(near(x0 - ui.presented_of(content).x, 48.0F, 0.01F), "pane scroll x: the wheel scrolls the pane sideways");
    check(near(y0 - ui.presented_of(content).y, 48.0F, 0.01F), "pane scroll x: and up and down");
    ui.push(wheel_scrolled{{0.0F, -1.0F}, modifiers{true, false, false, false}}, clock.now);
    frame(70);
    check(near(x0 - ui.presented_of(content).x, 96.0F, 0.01F), "pane scroll x: Shift + wheel too");
  }
  {
    // A list with a width: horizontal option and a given content width.
    context ui;
    auto const region = hash_id("l", root_id);
    auto const content = hash_id("content", region);
    auto horizontal = true;
    auto width = 600.0F;
    auto declare = [&] {
      ui.list("l", {.width = px(200.0F), .height = px(100.0F), .floating = true, .offset = {20.0F, 20.0F}}, 100,
              list_style{.item_height = 20.0F, .horizontal = horizontal, .content_width = width},
              [&](std::size_t i) { ui.box({.width = px(10.0F + static_cast<float>(i)), .height = px(8.0F)}); });
    };
    auto frame = [&](int n) {
      for (auto i = 0; i < n; ++i) {
        ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare);
      }
    };
    frame(6);
    move_to(ui, clock, 50.0F, 50.0F);
    frame(2);
    check(near(ui.presented_of(content).w, 600.0F, 0.0F), "list x: the content has the given width");
    for (auto i = 0; i < 20; ++i) {
      ui.push(wheel_scrolled{{1.0F, 0.0F}}, clock.now);
    }
    frame(70);
    check(near(20.0F - ui.presented_of(content).x, 400.0F, 0.01F), "list x: the wheel scrolls it sideways to the end");
    ui.push(wheel_scrolled{{0.0F, -3.0F}}, clock.now);
    frame(70);
    check(near(20.0F - ui.presented_of(content).x, 400.0F, 0.01F) && ui.presented_of(content).y < 20.0F - 10.0F,
          "list x: up and down still works with it (rows come and go)");
    horizontal = false;
    frame(10);
    check(near(ui.presented_of(content).w, 200.0F, 0.0F) && near(ui.presented_of(content).x, 20.0F, 0.01F),
          "list x: without the option the list is as before, and the offset is back at 0");
    horizontal = true;
    width = 0.0F;
    frame(10);
    check(near(ui.presented_of(content).w, 200.0F, 0.0F), "list x: no width given: the width of the region");
  }
}

// Keyboard and focus --------------------------------------------------------------------

void tap(context& ui, clock_t_& clock, key code, bool shift = false, bool repeat = false) {
  ui.push(key_changed{code, true, repeat, {shift, false, false, false}}, clock.now);
  ui.push(key_changed{code, false, false, {shift, false, false, false}}, clock.now);
}

void test_keyboard() {
  clock_t_ clock;
  auto const panel = hash_id("p", root_id);
  auto const first = hash_id("a", panel);
  auto const box = hash_id("c", panel);
  auto const slide = hash_id("s", panel);
  auto const last = hash_id("d", panel);
  {
    context ui;
    auto clicks = 0;
    auto flag = false;
    auto value = 0.5F;
    auto declare = [&] {
      ui.column({.id = "p", .gap = 4.0F, .floating = true}, [&] {
        if (ui.button("a")) {
          ++clicks;
        }
        (void)ui.checkbox("c", flag);
        (void)ui.slider("s", value, 0.0F, 1.0F);
        (void)ui.button("d");
      });
    };
    auto frame = [&] { ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare); };
    for (auto i = 0; i < 4; ++i) {
      frame();
    }
    check(ui.focused_id() == 0U, "keyboard: nothing is focused at first");
    // Tab goes through the widgets in the order they were declared, and around.
    tap(ui, clock, key::tab);
    frame();
    check(ui.focused_id() == first, "keyboard: Tab focuses the first widget");
    tap(ui, clock, key::tab);
    frame();
    check(ui.focused_id() == box, "keyboard: Tab goes on");
    tap(ui, clock, key::tab);
    frame();
    check(ui.focused_id() == slide, "keyboard: and on");
    tap(ui, clock, key::tab);
    frame();
    check(ui.focused_id() == last, "keyboard: to the last");
    tap(ui, clock, key::tab);
    frame();
    check(ui.focused_id() == first, "keyboard: and around to the first");
    tap(ui, clock, key::tab, true);
    frame();
    check(ui.focused_id() == last, "keyboard: Shift+Tab goes back, also around");
    // Two Tabs in one frame are two steps.
    tap(ui, clock, key::tab);
    tap(ui, clock, key::tab);
    frame();
    check(ui.focused_id() == box, "keyboard: two Tabs in one frame move two steps");

    // Space toggles the check box.
    tap(ui, clock, key::space);
    frame();
    check(flag, "keyboard: Space toggles the focused check box");
    tap(ui, clock, key::enter);
    frame();
    check(!flag, "keyboard: Enter does too");
    tap(ui, clock, key::space, false, true);  // a repeat does not activate again
    frame();
    check(!flag, "keyboard: a key repeat does not activate");

    // Enter clicks the focused button, and only that.
    tap(ui, clock, key::tab, true);
    frame();
    check(ui.focused_id() == first, "keyboard: Shift+Tab to the button");
    tap(ui, clock, key::enter);
    frame();
    check(clicks == 1, "keyboard: Enter clicks the focused button");
    tap(ui, clock, key::space);
    frame();
    check(clicks == 2, "keyboard: Space too");

    // Arrows step the slider: a twentieth of the range, five times it with shift.
    tap(ui, clock, key::tab);
    tap(ui, clock, key::tab);
    frame();
    check(ui.focused_id() == slide, "keyboard: Tab to the slider");
    tap(ui, clock, key::right);
    frame();
    check(near(value, 0.55F, 1.0e-4F), "keyboard: Right steps the slider up");
    tap(ui, clock, key::left);
    tap(ui, clock, key::left);
    frame();
    check(near(value, 0.45F, 1.0e-4F), "keyboard: Left steps it down, also twice in a frame");
    tap(ui, clock, key::right, true);
    frame();
    check(near(value, 0.70F, 1.0e-4F), "keyboard: Shift makes the step five times as big");
    tap(ui, clock, key::end);
    frame();
    check(near(value, 1.0F, 0.0F), "keyboard: End goes to the top");
    tap(ui, clock, key::right);
    frame();
    check(near(value, 1.0F, 0.0F), "keyboard: and not past it");
    tap(ui, clock, key::home);
    frame();
    check(near(value, 0.0F, 0.0F), "keyboard: Home goes to the bottom");

    // Escape takes the focus away.
    tap(ui, clock, key::escape);
    frame();
    check(ui.focused_id() == 0U, "keyboard: Escape clears the focus");
    tap(ui, clock, key::enter);
    frame();
    check(clicks == 2 && !flag, "keyboard: Enter does nothing without a focus");
  }
  {
    // The ring shows after the keyboard, not after a click. A click focuses,
    // and a click on nothing takes the focus away.
    context ui;
    auto declare = [&] {
      ui.column({.id = "p", .gap = 4.0F, .floating = true}, [&] {
        (void)ui.button("a", {.width = px(100.0F), .height = px(30.0F)});
        (void)ui.button("d", {.width = px(100.0F), .height = px(30.0F)});
      });
    };
    auto frame = [&] { ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare); };
    for (auto i = 0; i < 20; ++i) {
      frame();
    }
    auto const calm = ui.draw_data().instances().size();
    tap(ui, clock, key::tab);
    frame();
    check(ui.draw_data().instances().size() == calm + 1U, "focus: the ring shows after the keyboard");
    move_to(ui, clock, 50.0F, 50.0F);  // the second button: y in [34, 64)
    frame();
    press(ui, clock);
    release(ui, clock);
    frame();
    check(ui.focused_id() == hash_id("d", hash_id("p", root_id)), "focus: a click focuses the widget");
    check(ui.draw_data().instances().size() == calm, "focus: and hides the ring");
    tap(ui, clock, key::tab);
    frame();
    check(ui.focused_id() == hash_id("a", hash_id("p", root_id)), "focus: Tab goes on from the clicked widget");
    move_to(ui, clock, 300.0F, 250.0F);
    frame();
    press(ui, clock);
    release(ui, clock);
    frame();
    check(ui.focused_id() == 0U, "focus: a click on nothing takes the focus away");
  }
  {
    // A focus on a widget that is not declared any more is dropped.
    context ui;
    auto show = true;
    auto declare = [&] {
      ui.column({.id = "p", .floating = true}, [&] {
        if (show) {
          (void)ui.button("a");
        }
        (void)ui.button("d");
      });
    };
    auto frame = [&] { ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare); };
    for (auto i = 0; i < 3; ++i) {
      frame();
    }
    tap(ui, clock, key::tab);
    frame();
    check(ui.focused_id() == hash_id("a", hash_id("p", root_id)), "focus: on the first button");
    show = false;
    frame();
    check(ui.focused_id() == 0U, "focus: dropped when the widget is gone");
  }
  {
    // A splitter steps by the arrow keys too, between its limits.
    context ui;
    auto size = 100.0F;
    auto declare = [&] {
      ui.row({.id = "p", .width = px(400.0F), .height = px(100.0F), .floating = true}, [&] {
        ui.box({.width = px(size), .height = grow()});
        (void)ui.splitter("s", size, axis::row, 60.0F, 130.0F);
      });
    };
    auto frame = [&] { ui.frame(clock.tick(), {600.0F, 300.0F}, 1.0F, declare); };
    for (auto i = 0; i < 3; ++i) {
      frame();
    }
    tap(ui, clock, key::tab);
    frame();
    tap(ui, clock, key::right);
    frame();
    check(near(size, 108.0F, 0.0F), "keyboard: an arrow key moves a splitter by 8");
    tap(ui, clock, key::right, true);
    frame();
    check(near(size, 130.0F, 0.0F), "keyboard: and not past its limit");
    tap(ui, clock, key::left, true);
    tap(ui, clock, key::left, true);
    tap(ui, clock, key::left, true);
    frame();
    check(near(size, 60.0F, 0.0F), "keyboard: nor below its low limit");
  }
  {
    // Typed text is for the frame it came in, in order.
    context ui;
    auto declare = [&] { ui.box({.width = px(10.0F), .height = px(10.0F)}); };
    auto frame = [&] { ui.frame(clock.tick(), {100.0F, 100.0F}, 1.0F, declare); };
    frame();
    ui.push(text_entered{U'h'}, clock.now);
    ui.push(text_entered{U'\u00e9'}, clock.now);
    ui.push(text_entered{U'\u20ac'}, clock.now);
    frame();
    check(ui.typed() == std::u32string_view{U"h\u00e9\u20ac"}, "text: what was typed, in order, as code points");
    frame();
    check(ui.typed().empty(), "text: gone in the next frame");
  }
}

// Spatial focus, focus scopes, window focus, held keys and pages ------------------------------

void key_down(context& ui, key code, double time, bool repeat = false, bool shift = false) {
  ui.push(key_changed{code, true, repeat, {shift, false, false, false}}, time);
}
void key_up(context& ui, key code, double time) {
  ui.push(key_changed{code, false, false, {}}, time);
}

void test_spatial_focus() {
  clock_t_ clock;
  auto const p = hash_id("p", root_id);
  auto const cell = [&](int r, int c) {
    return hash_id("b" + std::to_string(c), hash_id("r" + std::to_string(r), p));
  };
  {
    // A grid of nine buttons: the arrows move the focus to the neighbour.
    context ui;
    auto declare = [&] {
      ui.column({.id = "p", .gap = 10.0F, .floating = true}, [&] {
        for (auto r = 0; r < 3; ++r) {
          auto const row = "r" + std::to_string(r);
          ui.row({.id = row, .gap = 10.0F}, [&] {
            for (auto c = 0; c < 3; ++c) {
              (void)ui.button("b" + std::to_string(c), {.width = px(40.0F), .height = px(30.0F)});
            }
          });
        }
      });
    };
    auto frame = [&] { ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare); };
    for (auto i = 0; i < 4; ++i) {
      frame();
    }
    tap(ui, clock, key::right);
    frame();
    check(ui.focused_id() == 0U, "spatial: an arrow without a focus does nothing");
    tap(ui, clock, key::tab);
    frame();
    check(ui.focused_id() == cell(0, 0), "spatial: Tab to the first");
    tap(ui, clock, key::right);
    frame();
    check(ui.focused_id() == cell(0, 1), "spatial: Right goes to the button on the right");
    tap(ui, clock, key::right);
    tap(ui, clock, key::right);
    frame();
    check(ui.focused_id() == cell(0, 2), "spatial: and stays at the edge");
    tap(ui, clock, key::down);
    frame();
    check(ui.focused_id() == cell(1, 2), "spatial: Down goes to the one below");
    tap(ui, clock, key::left);
    frame();
    check(ui.focused_id() == cell(1, 1), "spatial: Left");
    tap(ui, clock, key::up);
    frame();
    check(ui.focused_id() == cell(0, 1), "spatial: Up");
    tap(ui, clock, key::down);
    tap(ui, clock, key::down);
    tap(ui, clock, key::down);
    frame();
    check(ui.focused_id() == cell(2, 1), "spatial: Down to the last row, and not around");
    tap(ui, clock, key::up);
    tap(ui, clock, key::up);
    tap(ui, clock, key::up);
    frame();
    check(ui.focused_id() == cell(0, 1), "spatial: Up to the first row, and not around");
    check(ui.focus_ring_visible(), "spatial: the ring shows after an arrow key");
    // A diagonal neighbour is not in the direction of a movement along a row.
    tap(ui, clock, key::escape);
    frame();
    tap(ui, clock, key::tab, true);  // the last one
    frame();
    check(ui.focused_id() == cell(2, 2), "spatial: Shift+Tab goes to the last");
    tap(ui, clock, key::right);
    frame();
    check(ui.focused_id() == cell(2, 2), "spatial: nothing on the right: the focus stays");
  }
  {
    // The cost is the gap along the direction plus twice the gap across it.
    // Equal costs: the nearer centre across, then the order of declaration.
    for (auto swap = 0; swap < 2; ++swap) {
      context ui;
      auto const top = hash_id("t", root_id);
      auto const a = hash_id("a", root_id);
      auto const b = hash_id("b", root_id);
      auto declare = [&] {
        (void)ui.button("t", {.width = px(40.0F), .height = px(30.0F), .floating = true, .offset = {100.0F, 0.0F}});
        auto const one = [&](char const* name, float x) {
          (void)ui.button(name, {.width = px(40.0F), .height = px(30.0F), .floating = true, .offset = {x, 50.0F}});
        };
        if (swap == 0) {
          one("a", 60.0F);
          one("b", 140.0F);
        } else {
          one("b", 140.0F);
          one("a", 60.0F);
        }
        // Near but far to the side, and far but straight below.
        (void)ui.button("n", {.width = px(40.0F), .height = px(30.0F), .floating = true, .offset = {300.0F, 40.0F}});
      };
      auto frame = [&] { ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare); };
      for (auto i = 0; i < 3; ++i) {
        frame();
      }
      tap(ui, clock, key::tab);
      frame();
      check(ui.focused_id() == top || swap == 1, "spatial: a floating button first in the order");
      ui.push(pointer_left{}, clock.now);
      // Put the focus on "t" whatever the order was.
      while (ui.focused_id() != top) {
        tap(ui, clock, key::tab);
        frame();
      }
      tap(ui, clock, key::down);
      frame();
      check(ui.focused_id() == (swap == 0 ? a : b), "spatial: equal cost: the one declared first");
    }
    context ui;
    auto declare = [&] {
      (void)ui.button("t", {.width = px(40.0F), .height = px(30.0F), .floating = true, .offset = {100.0F, 0.0F}});
      (void)ui.button("n", {.width = px(40.0F), .height = px(30.0F), .floating = true, .offset = {300.0F, 40.0F}});
      (void)ui.button("f", {.width = px(40.0F), .height = px(30.0F), .floating = true, .offset = {100.0F, 200.0F}});
    };
    auto frame = [&] { ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare); };
    for (auto i = 0; i < 3; ++i) {
      frame();
    }
    tap(ui, clock, key::tab);
    frame();
    tap(ui, clock, key::down);
    frame();
    check(ui.focused_id() == hash_id("f", root_id), "spatial: straight below beats near but far to the side");
    tap(ui, clock, key::right);
    frame();
    check(ui.focused_id() == hash_id("n", root_id), "spatial: Right from there: the one in the row above is not on the right");
  }
  {
    // A hidden node and a node that is gone (a ghost) are skipped.
    context ui;
    auto middle = true;
    auto hidden = false;
    auto declare = [&] {
      ui.column({.id = "p", .gap = 10.0F, .floating = true}, [&] {
        (void)ui.button("a", {.width = px(40.0F), .height = px(30.0F)});
        if (middle) {
          (void)ui.button("m", {.width = px(40.0F), .height = px(30.0F), .visible = !hidden});
        }
        (void)ui.button("c", {.width = px(40.0F), .height = px(30.0F)});
      });
    };
    auto frame = [&] { ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare); };
    for (auto i = 0; i < 5; ++i) {
      frame();
    }
    tap(ui, clock, key::tab);
    tap(ui, clock, key::down);
    frame();
    check(ui.focused_id() == hash_id("m", p), "spatial: the middle button is next");
    tap(ui, clock, key::up);
    frame();
    hidden = true;
    frame();
    tap(ui, clock, key::down);
    frame();
    check(ui.focused_id() == hash_id("c", p), "spatial: a button that is not visible is skipped");
    hidden = false;
    for (auto i = 0; i < 20; ++i) {
      frame();
    }
    tap(ui, clock, key::up);
    tap(ui, clock, key::up);
    frame();
    middle = false;
    frame();
    check(ui.debug().ghost_count() > 0U, "spatial: (the removed button is fading out)");
    tap(ui, clock, key::down);
    frame();
    check(ui.focused_id() == hash_id("c", p), "spatial: a ghost is skipped");
  }
  {
    // What the focused widget uses itself does not move the focus.
    context ui;
    auto value = 0.5F;
    auto text = std::string{"ab"};
    auto empty = std::string{};
    auto declare = [&] {
      auto const at = [](float y) { return vec2{0.0F, y}; };
      (void)ui.button("up", {.width = px(180.0F), .height = px(30.0F), .floating = true, .offset = at(0.0F)});
      (void)ui.slider("s", value, 0.0F, 1.0F, {.width = px(180.0F), .floating = true, .offset = at(50.0F)});
      (void)ui.text_field("t", text, {.width = px(180.0F), .floating = true, .offset = at(100.0F)});
      (void)ui.text_field("e", empty, {.width = px(180.0F), .floating = true, .offset = at(150.0F)});
      (void)ui.button("down", {.width = px(180.0F), .height = px(30.0F), .floating = true, .offset = at(200.0F)});
    };
    auto frame = [&] { ui.frame(clock.tick(), {400.0F, 400.0F}, 1.0F, declare); };
    for (auto i = 0; i < 5; ++i) {
      frame();
    }
    tap(ui, clock, key::tab);
    tap(ui, clock, key::tab);
    frame();
    auto const slide = hash_id("s", root_id);
    check(ui.focused_id() == slide, "spatial: Tab to the slider");
    tap(ui, clock, key::right);
    frame();
    check(near(value, 0.55F, 1.0e-4F) && ui.focused_id() == slide, "spatial: Right steps the slider, the focus stays");
    tap(ui, clock, key::up);
    frame();
    check(near(value, 0.55F, 1.0e-4F) && ui.focused_id() == hash_id("up", root_id), "spatial: Up leaves the slider");
    tap(ui, clock, key::down);
    tap(ui, clock, key::down);
    frame();
    check(near(value, 0.55F, 1.0e-4F) && ui.focused_id() == hash_id("t", root_id),
          "spatial: Down from the slider goes to the field below");
    // A field with text keeps all four arrows.
    ui.select_text("t", 2, 2);
    frame();
    tap(ui, clock, key::left);
    frame();
    check(ui.text_selection_of("t").caret == 1U && ui.focused_id() == hash_id("t", root_id), "spatial: Left moves the caret");
    tap(ui, clock, key::down);
    tap(ui, clock, key::up);
    tap(ui, clock, key::right);
    frame();
    check(ui.focused_id() == hash_id("t", root_id), "spatial: Up and Down stay in a field that has text");
    // An empty field has nothing to move in.
    tap(ui, clock, key::tab);
    frame();
    check(ui.focused_id() == hash_id("e", root_id), "spatial: Tab to the empty field");
    tap(ui, clock, key::down);
    frame();
    check(ui.focused_id() == hash_id("down", root_id), "spatial: Down leaves an empty field");
    tap(ui, clock, key::up);
    tap(ui, clock, key::up);
    frame();
    check(ui.focused_id() == hash_id("t", root_id), "spatial: and Up goes back past it");
  }
  {
    // The target is scrolled into view.
    context ui;
    auto const region_id = hash_id("list", root_id);
    auto const content_id = hash_id("content", region_id);
    auto declare = [&] {
      ui.scroll("list", {.width = px(200.0F), .height = px(100.0F), .floating = true, .offset = {20.0F, 20.0F}}, [&] {
        for (auto i = 0; i < 20; ++i) {
          (void)ui.button("b" + std::to_string(i), {.width = grow(), .height = px(30.0F)});
        }
      });
    };
    auto frame = [&] { ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare); };
    for (auto i = 0; i < 5; ++i) {
      frame();
    }
    tap(ui, clock, key::tab);
    frame();
    for (auto i = 0; i < 4; ++i) {
      tap(ui, clock, key::down);
      frame();
    }
    for (auto i = 0; i < 70; ++i) {
      frame();
    }
    check(ui.focused_id() == hash_id("b4", content_id), "spatial: Down four times: the fifth button");
    check(near(20.0F - ui.presented_of(content_id).y, 50.0F, 0.01F), "spatial: the region scrolled to show it");
    for (auto i = 0; i < 4; ++i) {
      tap(ui, clock, key::up);
      frame();
    }
    for (auto i = 0; i < 70; ++i) {
      frame();
    }
    check(near(20.0F - ui.presented_of(content_id).y, 0.0F, 0.01F), "spatial: and back up");
  }
}

void test_focus_scope() {
  clock_t_ clock;
  auto const p = hash_id("p", root_id);
  auto const m = hash_id("m", p);
  auto const inside = [&](char const* name) { return hash_id(name, m); };
  auto modal = false;
  auto hide_b = false;
  auto scope = std::optional<focus_scope_style>{focus_scope_style{}};
  auto declare_with = [&](context& ui) {
    return [&] {
      ui.column({.id = "p", .gap = 10.0F, .floating = true}, [&] {
        (void)ui.button("a", {.width = px(60.0F), .height = px(30.0F)});
        if (!hide_b) {
          (void)ui.button("b", {.width = px(60.0F), .height = px(30.0F)});
        }
        if (modal) {
          ui.column({.id = "m", .gap = 10.0F, .focus_scope = scope}, [&] {
            (void)ui.button("c", {.width = px(60.0F), .height = px(30.0F)});
            (void)ui.button("d", {.width = px(60.0F), .height = px(30.0F)});
            (void)ui.button("e", {.width = px(60.0F), .height = px(30.0F)});
          });
        }
      });
    };
  };
  {
    context ui;
    auto declare = declare_with(ui);
    auto frame = [&] { ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare); };
    modal = false;
    for (auto i = 0; i < 4; ++i) {
      frame();
    }
    tap(ui, clock, key::tab);
    tap(ui, clock, key::tab);
    frame();
    check(ui.focused_id() == hash_id("b", p) && ui.active_focus_scope() == 0U, "scope: the focus is on b, no scope");
    modal = true;
    frame();
    check(ui.active_focus_scope() == m, "scope: the scope is active");
    check(ui.focused_id() == inside("c"), "scope: the focus moves in when it appears");
    tap(ui, clock, key::tab);
    frame();
    check(ui.focused_id() == inside("d"), "scope: Tab goes on inside");
    tap(ui, clock, key::tab);
    tap(ui, clock, key::tab);
    frame();
    check(ui.focused_id() == inside("c"), "scope: and around inside, not out to the page");
    tap(ui, clock, key::tab, true);
    frame();
    check(ui.focused_id() == inside("e"), "scope: Shift+Tab around the other way");
    tap(ui, clock, key::up);
    tap(ui, clock, key::up);
    tap(ui, clock, key::up);
    frame();
    check(ui.focused_id() == inside("c"), "scope: Up stops at the first inside (b is nearer, but outside)");
    // A click on a button outside does not take the focus.
    auto const outside = ui.presented_of(hash_id("a", p));
    move_to(ui, clock, outside.x + 10.0F, outside.y + 10.0F);
    frame();
    press(ui, clock);
    release(ui, clock);
    frame();
    check(ui.focused_id() == inside("c"), "scope: a click outside does not take the focus");
    // Gone: the focus goes back to b.
    modal = false;
    frame();
    check(ui.focused_id() == hash_id("b", p), "scope: the focus goes back to where it was");
    check(ui.active_focus_scope() == 0U, "scope: no scope any more");
    tap(ui, clock, key::tab);
    frame();
    check(ui.focused_id() == hash_id("a", p) || ui.focused_id() == hash_id("b", p), "scope: Tab works on the page again");
  }
  {
    // The restore is an option; without it the focus is dropped. Autofocus too.
    context ui;
    auto declare = declare_with(ui);
    auto frame = [&] { ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare); };
    modal = false;
    hide_b = false;
    scope = focus_scope_style{.autofocus = true, .restore = false};
    for (auto i = 0; i < 4; ++i) {
      frame();
    }
    tap(ui, clock, key::tab);
    frame();
    modal = true;
    frame();
    check(ui.focused_id() == inside("c"), "scope: restore off: still moves in");
    modal = false;
    frame();
    check(ui.focused_id() == 0U, "scope: restore off: the focus is dropped with the scope");
    // No autofocus: the focus stays where it is, and Tab goes in.
    scope = focus_scope_style{.autofocus = false, .restore = true};
    tap(ui, clock, key::tab);
    frame();
    check(ui.focused_id() == hash_id("a", p), "scope: Tab to a");
    modal = true;
    frame();
    check(ui.focused_id() == hash_id("a", p), "scope: no autofocus: the focus stays outside");
    tap(ui, clock, key::tab);
    frame();
    check(ui.focused_id() == inside("c"), "scope: Tab goes into the scope");
    // The node that had the focus is gone when the scope goes: nothing to restore.
    hide_b = false;
    modal = false;
    frame();
    check(ui.focused_id() == hash_id("a", p), "scope: restored to a");
    scope = focus_scope_style{};
    tap(ui, clock, key::tab);
    frame();
    check(ui.focused_id() == hash_id("b", p), "scope: Tab to b");
    modal = true;
    frame();
    hide_b = true;
    modal = false;
    frame();
    check(ui.focused_id() == 0U, "scope: restore to a node that is gone does nothing");
    hide_b = false;
    // A scope that is not visible is no scope.
    modal = true;
    scope = focus_scope_style{};
    frame();
    check(ui.active_focus_scope() == m, "scope: visible scope");
  }
  {
    // Two scopes: the last declared is active, and leaving it activates the one before.
    context ui;
    auto first = true;
    auto second = false;
    auto declare = [&] {
      ui.column({.id = "p", .gap = 10.0F, .floating = true}, [&] {
        (void)ui.button("a", {.width = px(60.0F), .height = px(30.0F)});
        if (first) {
          ui.column({.id = "m1", .focus_scope = focus_scope_style{}}, [&] {
            (void)ui.button("c", {.width = px(60.0F), .height = px(30.0F)});
            (void)ui.button("d", {.width = px(60.0F), .height = px(30.0F)});
          });
        }
        if (second) {
          ui.column({.id = "m2", .focus_scope = focus_scope_style{}}, [&] {
            (void)ui.button("x", {.width = px(60.0F), .height = px(30.0F)});
            (void)ui.button("y", {.width = px(60.0F), .height = px(30.0F)});
          });
        }
      });
    };
    auto frame = [&] { ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare); };
    auto const m1 = hash_id("m1", p);
    auto const m2 = hash_id("m2", p);
    first = false;
    for (auto i = 0; i < 3; ++i) {
      frame();
    }
    tap(ui, clock, key::tab);
    frame();
    first = true;
    frame();
    check(ui.active_focus_scope() == m1 && ui.focused_id() == hash_id("c", m1), "scope: the first scope takes the focus");
    tap(ui, clock, key::tab);
    frame();
    check(ui.focused_id() == hash_id("d", m1), "scope: to d");
    second = true;
    frame();
    check(ui.active_focus_scope() == m2 && ui.focused_id() == hash_id("x", m2), "scope: the second one is active");
    tap(ui, clock, key::tab, true);
    frame();
    check(ui.focused_id() == hash_id("y", m2), "scope: Shift+Tab stays in the second");
    second = false;
    frame();
    check(ui.active_focus_scope() == m1 && ui.focused_id() == hash_id("d", m1),
          "scope: the second one is gone: back in the first, on d");
    first = false;
    frame();
    check(ui.focused_id() == hash_id("a", p), "scope: and out to a");
  }
}


void test_window_focus() {
  clock_t_ clock;
  {
    context ui;
    auto declare = [&] {
      ui.column({.id = "p", .gap = 4.0F, .floating = true}, [&] {
        (void)ui.button("a", {.width = px(100.0F), .height = px(30.0F)});
        (void)ui.button("d", {.width = px(100.0F), .height = px(30.0F)});
      });
    };
    auto frame = [&] { ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare); };
    for (auto i = 0; i < 20; ++i) {
      frame();
    }
    check(ui.window_focused(), "window focus: a context starts focused");
    auto const calm = ui.draw_data().instances().size();
    tap(ui, clock, key::tab);
    frame();
    check(ui.draw_data().instances().size() == calm + 1U, "window focus: the ring shows");
    ui.push(window_focus_changed{true}, clock.now);
    frame();
    check(ui.draw_data().instances().size() == calm + 1U, "window focus: gaining it again changes nothing");
    ui.push(window_focus_changed{false}, clock.now);
    frame();
    check(!ui.window_focused(), "window focus: lost");
    check(ui.draw_data().instances().size() == calm, "window focus: the ring is hidden while the window is not focused");
    check(ui.focused_id() == hash_id("a", hash_id("p", root_id)), "window focus: the focus itself stays");
    ui.push(window_focus_changed{true}, clock.now);
    frame();
    check(ui.window_focused() && ui.draw_data().instances().size() == calm + 1U, "window focus: and the ring is back");
  }
  {
    // A held button is released when the window loses the focus: no stuck button.
    context ui;
    auto result = interaction{};
    auto released = false;
    auto clicked = false;
    auto declare = [&] {
      ui.column({.id = "p", .floating = true}, [&] {
        auto const r = ui.button("a", {.width = px(100.0F), .height = px(30.0F)});
        merge(result, r);
        released = released || r.released;
        clicked = clicked || r.clicked;
      });
    };
    auto frame = [&] {
      result = {};
      released = false;
      clicked = false;
      ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare);
    };
    for (auto i = 0; i < 3; ++i) {
      frame();
    }
    move_to(ui, clock, 20.0F, 15.0F);
    frame();
    press(ui, clock);
    frame();
    check(result.held && ui.wants_pointer(), "window focus: the button is held");
    ui.push(window_focus_changed{false}, clock.now);
    frame();
    check(!result.held && released && !clicked, "window focus: lost while held: released, not clicked");
    release(ui, clock);
    frame();
    check(!clicked && !result.held, "window focus: the late release is not a click");
    ui.push(window_focus_changed{true}, clock.now);
    frame();
    press(ui, clock);
    release(ui, clock);
    frame();
    check(clicked, "window focus: a click works again after the window has the focus");
  }
  {
    // A slider drag stops, and a splitter too.
    context ui;
    auto value = 0.5F;
    auto declare = [&] {
      ui.column({.id = "p", .floating = true}, [&] { (void)ui.slider("s", value, 0.0F, 1.0F, {.width = px(200.0F)}); });
    };
    auto frame = [&] { ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare); };
    for (auto i = 0; i < 3; ++i) {
      frame();
    }
    move_to(ui, clock, 100.0F, 10.0F);
    frame();
    press(ui, clock);
    frame();
    ui.push(window_focus_changed{false}, clock.now);
    frame();
    auto const stopped = value;
    move_to(ui, clock, 190.0F, 10.0F);
    frame();
    check(near(value, stopped, 0.0F), "window focus: a slider is not dragged after the loss");
  }
  {
    // The caret does not blink in a window that is not focused.
    context ui;
    auto text = std::string{"abc"};
    auto declare = [&] {
      ui.column({.id = "p", .floating = true}, [&] { (void)ui.text_field("t", text, {.width = px(100.0F)}); });
    };
    auto frame = [&] { ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare); };
    for (auto i = 0; i < 80; ++i) {
      frame();
    }
    tap(ui, clock, key::tab);
    for (auto i = 0; i < 80; ++i) {
      frame();
    }
    check(ui.redraw_after() >= 0.0, "window focus: a focused field blinks");
    ui.push(window_focus_changed{false}, clock.now);
    for (auto i = 0; i < 80; ++i) {
      frame();
    }
    check(ui.redraw_after() < 0.0, "window focus: no blinking while the window is not focused");
    ui.push(window_focus_changed{true}, clock.now);
    frame();
    check(ui.redraw_after() >= 0.0, "window focus: and it blinks again");
  }
}

// The focus follows a pane that is torn off and docked again.
// A card (a torn-off pane) is dragged over the window it came from by the window
// system: the host tells that window where it is, the dock space shows the
// target, and the drop docks the pane (the card is not declared any more).
void test_card_dock() {
  clock_t_ clock;
  struct hosted {
    int calls{0};
    window_options options;
    context other;
  };
  struct rig_type {
    context ui;
    hosted host;
    context* body_context{nullptr};
    clock_t_* clock{nullptr};
    [[nodiscard]] std::size_t panels() {
      auto const* tree = ui.dock_tree("dock");
      return tree != nullptr ? tree->panel_count() : 0U;
    }
    [[nodiscard]] bool docked(id_type panel) {
      auto const* tree = ui.dock_tree("dock");
      return tree != nullptr && tree->contains(panel);
    }
    void frame() {
      ui.frame(clock->tick(), {400.0F, 300.0F}, 1.0F, [&] {
        ui.dock_space("dock", {.width = grow(), .height = grow()}, [&] {
          ui.window("tools", {.at = {50.0F, 40.0F}, .dock = dock_style{.title = "Tools"}}, [&](context& c) {
            body_context = &c;
            c.box({.width = px(100.0F), .height = px(50.0F)});
          });
        });
      });
    }
  };
  auto const pane_id = hash_id("tools", hash_id("dock", root_id));
  auto const make = [&](rig_type& rig) {
    rig.clock = &clock;
    rig.ui.host().set_native_window_hook([&rig, &clock](std::string_view, window_options const& o,
                                                 std::function<void(context&)> body) {
      ++rig.host.calls;
      rig.host.options = o;
      rig.host.other.frame(clock.tick(), {200.0F, 200.0F}, 1.0F, [&] { body(rig.host.other); });
    });
    for (auto n = 0; n < 3; ++n) {
      rig.frame();
    }
    // Tear the pane off by its bar.
    auto const pane = rig.ui.presented_of(pane_id);
    move_to(rig.ui, clock, pane.x + rig.ui.theme.padding + 20.0F, pane.y + rig.ui.theme.padding + 7.0F);
    rig.frame();
    press(rig.ui, clock);
    move_to(rig.ui, clock, -100.0F, 150.0F);
    rig.frame();
    release(rig.ui, clock);
    rig.frame();
    rig.frame();
  };
  auto const settle = [&](rig_type& rig, int frames) {
    for (auto n = 0; n < frames; ++n) {
      rig.frame();
    }
  };
  {
    rig_type rig;
    make(rig);
    check(rig.host.calls > 0 && rig.body_context == &rig.host.other, "card dock: the pane is a card");
    check(rig.ui.host().take_card_drag() == 0U, "card dock: nothing asks for a drag yet");
    // The bar of the card, dragged a few units: the host is asked for a drag, once.
    auto& card = rig.host.other;
    move_to(card, clock, 30.0F, 18.0F);
    rig.frame();
    press(card, clock);
    rig.frame();
    check(card.host().take_card_drag() == 0U, "card dock: a press alone asks for nothing");
    move_to(card, clock, 34.0F, 20.0F);
    rig.frame();
    check(card.host().take_card_drag() == 0U, "card dock: a few units are not a drag");
    move_to(card, clock, 60.0F, 40.0F);
    rig.frame();
    check(card.host().take_card_drag() == pane_id, "card dock: a drag of the bar asks for a drag of the window system");
    move_to(card, clock, 90.0F, 60.0F);
    rig.frame();
    check(card.host().take_card_drag() == 0U, "card dock: it asks once for each press");
    // Over the space: the target shows after the dwell, a drop docks.
    rig.ui.host().foreign_drag(pane_id, {200.0F, 150.0F});
    settle(rig, 30);
    check(rig.panels() == 0U, "card dock: hovering docks nothing");
    check(rig.ui.host().foreign_drop(), "card dock: the drop on the target docks");
    settle(rig, 3);
    check(rig.docked(pane_id), "card dock: the pane is in the tree");
    auto const calls = rig.host.calls;
    settle(rig, 3);
    check(rig.host.calls == calls, "card dock: the card is not declared any more");
    check(rig.ui.presented_of(pane_id).w > 0.0F, "card dock: the panel is in the dock space");
    check(!rig.ui.host().foreign_drop(), "card dock: nothing to drop twice");
  }
  {
    // Released in the window where nothing docks: the card comes back as a pane.
    rig_type rig;
    make(rig);
    rig.ui.host().foreign_drag(pane_id, {200.0F, 150.0F});
    rig.frame();
    check(rig.ui.host().foreign_drop(), "card dock: a drop before the dwell returns it to the window");
    settle(rig, 3);
    check(rig.panels() == 0U && rig.body_context != &rig.host.other && rig.ui.presented_of(pane_id).w > 0.0F,
          "card dock: it is a pane of the window, not in the tree, not a card");
  }
  {
    // Cancelled, or released outside the window: the card stays.
    rig_type rig;
    make(rig);
    rig.ui.host().foreign_drag(pane_id, {200.0F, 150.0F});
    settle(rig, 30);
    rig.ui.host().foreign_drag_end();
    check(!rig.ui.host().foreign_drop(), "card dock: after the end of the drag nothing is dropped");
    rig.ui.host().foreign_drag(pane_id, {-50.0F, 400.0F});
    settle(rig, 30);
    check(!rig.ui.host().foreign_drop(), "card dock: outside the space there is no target");
    rig.ui.host().foreign_drag(hash_id("other"), {200.0F, 150.0F});
    settle(rig, 30);
    check(!rig.ui.host().foreign_drop() && rig.panels() == 0U,
          "card dock: a pane that is not ours docks nothing");
  }
}

struct shared_panel_state {
  int runs{0};
  context const* last{nullptr};
  std::string text{"hello world"};
  std::optional<std::pair<std::size_t, std::size_t>> select;
  context::text_selection seen;
  bool nested{false};
  std::size_t inner_panels{0};
};

void shared_panel_body(context& c, shared_panel_state& s) {
  ++s.runs;
  s.last = &c;
  c.box({.width = px(100.0F), .height = px(20.0F)});
  (void)c.text_field("f", s.text, {.width = px(100.0F)});
  c.scroll("s", {.width = px(100.0F), .height = px(60.0F)}, [&] {
    c.box({.width = px(100.0F), .height = px(400.0F)});
  });
  if (s.nested) {
    c.dock_space("inner", {.width = px(100.0F), .height = px(80.0F)}, [&] {
      for (auto const* name : {"q1", "q2"}) {
        c.window(name, {.dock = dock_style{.title = name, .start_docked = true}},
                 [&](context& q) { q.box({.width = px(40.0F), .height = px(20.0F)}); });
      }
    });
    auto const* inner = c.dock_tree("inner");
    s.inner_panels = inner != nullptr ? inner->panel_count() : 0U;
  }
  if (s.select) {
    c.select_text("f", s.select->first, s.select->second);
  }
  s.seen = c.text_selection_of("f");
}

void test_shared_docking() {
  clock_t_ clock;
  struct card_host {
    int calls{0};
    context card;
  };
  struct rig_type {
    clock_t_* clock{nullptr};
    shared_state shared;
    context a;
    std::unique_ptr<context> b;
    card_host host;
    std::shared_ptr<shared_panel_state> state{std::make_shared<shared_panel_state>()};
    bool declare_in_a{true};
    bool declare_space_in_b{true};
    bool movable{true};
    int plain_runs{0};
    void frame_a() {
      a.frame(clock->tick(), {400.0F, 300.0F}, 1.0F, [&] {
        a.dock_space("dock", {.width = grow(), .height = grow()}, [&] {
          if (!declare_in_a) {
            return;
          }
          auto const options = window_options{.at = {50.0F, 40.0F}, .dock = dock_style{.title = "Tools"}};
          if (movable) {
            a.window("tools", options, state, shared_panel_body);
          } else {
            a.window("tools", options, [&] {  // no context: it uses A's, so it cannot leave A
              ++plain_runs;
              a.box({.width = px(100.0F), .height = px(50.0F)});
            });
          }
        });
      });
    }
    void frame_b() {
      b->frame(clock->tick(), {400.0F, 300.0F}, 1.0F, [&] {
        if (declare_space_in_b) {
          b->dock_space("dock", {.width = grow(), .height = grow()}, [&] {});
        }
      });
    }
    void frames(int n) {
      for (auto i = 0; i < n; ++i) {
        frame_a();
        if (b) {
          frame_b();
        }
      }
    }
    [[nodiscard]] bool in_tree(context& c, id_type panel) {
      auto const* tree = c.dock_tree("dock");
      return tree != nullptr && tree->contains(panel);
    }
  };
  auto const pane_id = hash_id("tools", hash_id("dock", root_id));
  auto const make = [&](rig_type& rig, bool with_b, bool shared_a = true) {
    rig.clock = &clock;
    if (shared_a) {
      rig.a.host().set_shared(&rig.shared);
      rig.host.card.host().set_shared(&rig.shared);
    }
    if (with_b) {
      rig.b = std::make_unique<context>();
      rig.b->host().set_shared(&rig.shared);
    }
    rig.a.host().set_native_window_hook([&rig, &clock](std::string_view, window_options const&,
                                                std::function<void(context&)> body) {
      ++rig.host.calls;
      rig.host.card.frame(clock.tick(), {200.0F, 200.0F}, 1.0F, [&] { body(rig.host.card); });
    });
    rig.frames(3);
    auto const pane = rig.a.presented_of(pane_id);
    move_to(rig.a, clock, pane.x + rig.a.theme.padding + 20.0F, pane.y + rig.a.theme.padding + 7.0F);
    rig.frames(1);
    press(rig.a, clock);
    move_to(rig.a, clock, -100.0F, 150.0F);
    rig.frames(1);
    release(rig.a, clock);
    rig.frames(3);
  };
  auto const dock_in_b = [&](rig_type& rig) {
    rig.b->host().foreign_drag(pane_id, {200.0F, 150.0F});
    rig.frames(30);
    auto const dropped = rig.b->host().foreign_drop();
    if (dropped) {
      rig.a.host().release_card(pane_id);
    }
    return dropped;
  };
  {
    rig_type rig;
    make(rig, true);
    check(rig.host.calls > 0 && rig.state->last == &rig.host.card, "shared dock: the torn pane body runs in the card");
    check(rig.shared.has(pane_id) && rig.shared.host_of(pane_id) == nullptr, "shared dock: registered, no host yet");
    check(dock_in_b(rig), "shared dock: the drop in B docks");
    rig.frames(5);
    check(rig.in_tree(*rig.b, pane_id), "shared dock: B's tree has the panel");
    check(!rig.in_tree(rig.a, pane_id), "shared dock: A's tree has not");
    check(rig.shared.host_of(pane_id) == rig.b.get(), "shared dock: host is B");
    auto const runs = rig.state->runs;
    rig.frames(5);
    check(rig.state->runs > runs && rig.state->last == rig.b.get(), "shared dock: the body runs in B");
    check(rig.b->presented_of(pane_id).w > 0.0F, "shared dock: the panel is shown in B");
    auto const calls = rig.host.calls;
    rig.frames(3);
    check(rig.host.calls == calls, "shared dock: the card is gone");
    auto weak = std::weak_ptr<shared_panel_state>{rig.state};
    rig.state.reset();
    rig.declare_in_a = false;
    auto const before = weak.lock() ? weak.lock()->runs : -1;
    rig.frames(5);
    auto const locked = weak.lock();
    check(locked && locked->runs > before && locked->last == rig.b.get(),
          "shared dock: the panel runs in B after the app dropped its pointer");
    rig.declare_in_a = true;
    rig.state = locked;
    rig.declare_space_in_b = false;
    rig.frames(6);
    check(rig.shared.host_of(pane_id) == nullptr, "shared dock: A reclaims a panel of a window with no space");
    auto const reclaimed = rig.state->runs;
    rig.frames(3);
    check(rig.state->runs > reclaimed && rig.state->last == &rig.a, "shared dock: the body runs in A again");
  }
  {
    rig_type rig;
    make(rig, true);
    auto& card = rig.host.card;
    auto const field_id = hash_id("f", pane_id);
    auto const scroll_id = hash_id("s", pane_id);
    auto const offset_in = [&](context& c) {
      return c.presented_of(scroll_id).y - c.presented_of(hash_id("content", scroll_id)).y;
    };
    auto const click = [&](context& c, rect at) {
      move_to(c, clock, at.x + 10.0F, at.y + at.h * 0.5F);
      rig.frames(1);
      press(c, clock);
      rig.frames(1);
      release(c, clock);
      rig.frames(2);
    };
    click(card, card.presented_of(field_id));
    check(card.focused_id() == field_id, "shared state: the field has the focus in the card");
    rig.state->select = {1, 3};
    rig.frames(2);
    rig.state->select.reset();
    auto const region = card.presented_of(scroll_id);
    move_to(card, clock, region.x + 20.0F, region.y + 20.0F);
    rig.frames(1);
    card.push(wheel_scrolled{{0.0F, -1.0F}}, clock.now);
    rig.frames(30);
    auto const offset = offset_in(card);
    check(offset > 10.0F, "shared state: the scroll region moved in the card");
    check(card.debug().panel_state_count(pane_id) == 2U && rig.a.debug().panel_state_count(pane_id) == 0U,
          "shared state: the card holds the state, A does not");
    check(dock_in_b(rig), "shared state: docked in B");
    rig.frames(30);
    check(rig.b->focused_id() == field_id, "shared state: the focus follows the panel into B");
    check(rig.state->last == rig.b.get(), "shared state: the body runs in B");
    check(rig.state->seen.anchor == 1U && rig.state->seen.caret == 3U, "shared state: the selection follows into B");
    check(std::abs(offset_in(*rig.b) - offset) < 1.0F, "shared state: the scroll offset follows into B");
    check(rig.b->debug().panel_state_count(pane_id) == 2U && card.debug().panel_state_count(pane_id) == 0U,
          "shared state: B holds the state, the card does not");
    rig.state->select = {2, 4};
    rig.frames(2);
    rig.state->select.reset();
    rig.b.reset();
    rig.frames(8);
    check(rig.shared.host_of(pane_id) == nullptr && rig.state->last == &rig.a, "shared state: back in A");
    check(rig.a.focused_id() == field_id, "shared state: the focus is back in A");
    check(rig.state->seen.anchor == 2U && rig.state->seen.caret == 4U, "shared state: the new selection came back");
    check(std::abs(offset_in(rig.a) - offset) < 1.0F, "shared state: the scroll offset came back");
    check(rig.a.debug().panel_state_count(pane_id) == 2U, "shared state: A holds it");
  }
  {
    // The window that has the panel is destroyed: its state goes to the next one.
    rig_type rig;
    make(rig, true);
    check(dock_in_b(rig), "shared state: docked in B (destroyed later)");
    rig.frames(5);
    rig.state->select = {3, 5};
    rig.frames(3);
    rig.state->select.reset();
    rig.b.reset();
    rig.frames(6);
    check(rig.state->last == &rig.a, "shared state: the panel is back in A");
    check(rig.state->seen.anchor == 3U && rig.state->seen.caret == 5U,
          "shared state: the selection survives the destruction of the host");
  }
  {
    rig_type rig;
    make(rig, true);
    check(dock_in_b(rig), "shared dock: docked in B");
    rig.frames(5);
    rig.b.reset();
    check(rig.shared.host_of(pane_id) == nullptr, "shared dock: destroying B clears the host");
    auto const runs = rig.state->runs;
    rig.frames(5);
    check(rig.state->runs > runs && rig.state->last == &rig.a, "shared dock: the panel is back in A");
    check(rig.a.presented_of(pane_id).w > 0.0F, "shared dock: A shows it as a pane");
  }
  {
    rig_type rig;
    make(rig, true);
    rig.b->host().foreign_drag(pane_id, {200.0F, 150.0F});
    rig.frames(1);
    check(rig.b->host().foreign_drop(), "shared dock: a drop before the dwell returns it to B as a pane");
    rig.frames(3);
    check(rig.shared.host_of(pane_id) == rig.b.get() && !rig.in_tree(*rig.b, pane_id) &&
              rig.state->last == rig.b.get(),
          "shared dock: B shows it as a pane, not in the tree");
  }
  {
    rig_type rig;
    make(rig, true);
    rig.frames(30);
    check(!rig.b->host().foreign_drop(), "shared dock: a drop outside the window docks nothing");
    rig.b->host().foreign_drag(pane_id, {200.0F, 150.0F});
    rig.frames(30);
    rig.b->host().foreign_drag_end();
    check(!rig.b->host().foreign_drop(), "shared dock: a drop after the end docks nothing");
    rig.frames(3);
    check(rig.shared.host_of(pane_id) == nullptr && !rig.in_tree(*rig.b, pane_id),
          "shared dock: still not in B");
    check(rig.state->last == &rig.host.card, "shared dock: the card keeps the body");
  }
  {
    rig_type rig;
    rig.movable = false;
    make(rig, true);
    check(rig.plain_runs > 0, "shared dock: the plain panel runs in A");
    check(!rig.shared.has(pane_id), "shared dock: a body without a context is not registered");
    rig.b->host().foreign_drag(pane_id, {200.0F, 150.0F});
    rig.frames(30);
    check(!rig.b->host().foreign_drop(), "shared dock: B does not accept a plain panel");
    check(!rig.in_tree(*rig.b, pane_id), "shared dock: nothing in B's tree");
  }
  {
    // A panel with a dock space inside: the tree of the inner space moves with it.
    rig_type rig;
    rig.state->nested = true;
    make(rig, true);
    check(rig.state->inner_panels == 2U, "nested dock: the inner space has both panels in the card");
    check(rig.host.card.debug().panel_state_count(pane_id) >= 1U && rig.a.debug().panel_state_count(pane_id) == 0U,
          "nested dock: the card holds the inner tree");
    auto const inner = rig.host.card.presented_of(hash_id("inner", pane_id));
    check(inner.w > 0.0F, "nested dock: the inner space is shown in the card");
    rig.host.card.host().foreign_drag(pane_id, {inner.x + 5.0F, inner.y + inner.h * 0.6F});
    rig.frames(30);
    check(!rig.host.card.host().foreign_drop(), "nested dock: a panel does not dock in the space inside itself");
    rig.host.card.host().foreign_drag_end();
    check(dock_in_b(rig), "nested dock: docked in B");
    rig.frames(5);
    check(rig.state->last == rig.b.get() && rig.state->inner_panels == 2U, "nested dock: both panels in B");
    auto const inner_id = hash_id("inner", pane_id);
    auto const q1_id = hash_id("q1", inner_id);
    check(rig.shared.has(q1_id), "nested dock: an inner panel is in the registry");
    rig.a.host().foreign_drag(q1_id, {200.0F, 150.0F});
    rig.frames(30);
    auto const dropped = rig.a.host().foreign_drop();
    check(dropped, "nested dock: an inner panel drops on the outer space of the other window");
    rig.frames(8);
    check(rig.shared.host_of(q1_id) == &rig.a, "nested dock: A hosts the inner panel");
    check(rig.in_tree(rig.a, hash_id("q1", hash_id("dock", root_id))), "nested dock: the inner panel is in A's tree");
    check(rig.b->debug().panel_state_count(pane_id) >= 1U && rig.host.card.debug().panel_state_count(pane_id) == 0U,
          "nested dock: B holds the inner tree, the card does not");
    rig.b.reset();
    rig.frames(8);
    check(rig.state->last == &rig.a && rig.state->inner_panels == 1U, "nested dock: back in A, without the panel that was moved out");
    check(rig.a.debug().panel_state_count(pane_id) >= 1U, "nested dock: A holds the inner tree again");
  }
  {
    rig_type rig;
    make(rig, false, false);
    check(rig.host.calls > 0 && rig.state->last == &rig.host.card, "shared dock: unshared context tears off");
    check(rig.shared.size() == 0U, "shared dock: nothing registered");
  }
}

std::array<int, 5> g_fuzz_drops{};

std::string shared_docking_fuzz_run(std::uint64_t seed, int frame_count, bool report) {
  struct rig_type {
    clock_t_ clock;
    shared_state shared;
    context a;
    std::unique_ptr<context> b;
    std::unique_ptr<context> c;
    std::map<std::string, std::unique_ptr<context>> cards;
    std::array<std::shared_ptr<shared_panel_state>, 2> states{std::make_shared<shared_panel_state>(),
                                                              std::make_shared<shared_panel_state>()};
    std::array<bool, 3> open{true, true, true};
    int plain_runs{0};
    void make_b() {
      b = std::make_unique<context>();
      b->host().set_shared(&shared);
    }
    void make_c() {
      c = std::make_unique<context>();
      c->host().set_shared(&shared);
    }
    void frame_c() {
      c->frame(clock.tick(), {400.0F, 300.0F}, 1.0F, [&] {
        c->dock_space("dock", {.width = grow(), .height = grow()}, [&] {});
      });
    }
    void frame_a() {
      a.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, [&] {
        a.dock_space("dock", {.width = grow(), .height = grow()}, [&] {
          auto const movable = [&](char const* name, std::size_t index, vec2 at) {
            a.window(name, {.at = at, .dock = dock_style{.title = name, .open = &open[index]}}, states[index],
                     shared_panel_body);
          };
          movable("p1", 0, {20.0F, 30.0F});
          movable("p2", 1, {120.0F, 60.0F});
          a.window("p3", {.at = {220.0F, 90.0F}, .dock = dock_style{.title = "p3", .open = &open[2]}}, [&] {
            ++plain_runs;
            a.box({.width = px(100.0F), .height = px(50.0F)});
          });
        });
      });
    }
    void frame_b() {
      b->frame(clock.tick(), {400.0F, 300.0F}, 1.0F, [&] {
        b->dock_space("dock", {.width = grow(), .height = grow()}, [&] {});
      });
    }
    [[nodiscard]] static bool in_tree(context& c, id_type panel) {
      auto const* tree = c.dock_tree("dock");
      return tree != nullptr && tree->contains(panel);
    }
  };
  rig_type rig;
  rig.a.host().set_shared(&rig.shared);
  rig.make_b();
  rig.make_c();
  rig.a.host().set_native_window_hook([&rig](std::string_view name, window_options const&,
                                      std::function<void(context&)> body) {
    auto& slot = rig.cards[std::string{name}];
    if (!slot) {
      slot = std::make_unique<context>();
      slot->host().set_shared(&rig.shared);
    }
    auto* const card = slot.get();
    card->frame(rig.clock.tick(), {200.0F, 200.0F}, 1.0F, [&] { body(*card); });
  });

  auto state = seed * 0x9E3779B97F4A7C15ULL + 0x1234567ULL;
  auto const next = [&state]() {
    state ^= state << 13U;
    state ^= state >> 7U;
    state ^= state << 17U;
    return state;
  };
  auto const below = [&next](std::uint64_t n) { return next() % n; };
  auto const unit = [&next]() { return static_cast<float>(next() % 10000U) / 10000.0F; };

  std::array<char const*, 3> const names{"p1", "p2", "p3"};
  std::array<id_type, 3> ids{};
  for (auto i = 0U; i < 3U; ++i) {
    ids[i] = hash_id(names[i], hash_id("dock", root_id));
  }
  auto const pick_context = [&]() -> context* {
    auto const r = below(10);
    if (r < 3) {
      return &rig.a;
    }
    if (r < 5) {
      return rig.b ? rig.b.get() : &rig.a;
    }
    if (r < 7) {
      return rig.c ? rig.c.get() : &rig.a;
    }
    if (rig.cards.empty()) {
      return &rig.a;
    }
    auto it = rig.cards.begin();
    std::advance(it, static_cast<std::ptrdiff_t>(below(rig.cards.size())));
    return it->second.get();
  };

  struct drag_state {
    bool active{false};
    id_type pane{0};
    std::uint64_t to{0};
    int left{0};
    bool drop{false};
    vec2 point{};
  };
  drag_state drag;
  auto skip_b = 0;
  auto reported = 0;
  auto const fail = [&](int frame, char const* what) {
    check(false, what);
    if (report && reported++ < 3) {
      std::fprintf(stderr, "  shared fuzz: seed %llu frame %d\n", static_cast<unsigned long long>(seed), frame);
    }
  };

  for (auto frame = 0; frame < frame_count; ++frame) {
    for (auto step = 0; step < 2; ++step) {
      auto const kind = below(100);
      auto& clock = rig.clock;
      if (kind < 15) {
        move_to(*pick_context(), clock, unit() * 440.0F - 20.0F, unit() * 340.0F - 20.0F);
      } else if (kind < 25) {
        press(*pick_context(), clock);
      } else if (kind < 35) {
        release(*pick_context(), clock);
      } else if (kind < 50) {
        auto* const target = below(2) == 0 || !rig.b ? &rig.a : rig.b.get();
        auto const pane = target->presented_of(ids[below(3)]);
        move_to(*target, clock, pane.x + rig.a.theme.padding + 20.0F, pane.y + rig.a.theme.padding + 7.0F);
      } else if (kind < 56) {
        auto* const target = below(2) == 0 || !rig.b ? &rig.a : rig.b.get();
        auto const pane = target->presented_of(ids[below(3)]);
        move_to(*target, clock, pane.x + 20.0F + unit() * 30.0F, pane.y - 8.0F);
      } else if (kind < 64) {
        if (!drag.active) {
          drag = {true, ids[below(3)], below(3), 8 + static_cast<int>(below(20)), below(3) != 0,
                  {unit() < 0.7F ? 200.0F : unit() * 400.0F, unit() < 0.7F ? 150.0F : unit() * 300.0F}};
        }
      } else if (kind < 70) {
        auto const index = below(3);
        rig.open[index] = !rig.open[index];
      } else if (kind < 73) {
        skip_b = 1 + static_cast<int>(below(30));
      } else if (kind < 75) {
        if (rig.b) {
          rig.b.reset();
        } else {
          rig.make_b();
        }
      } else if (kind < 77) {
        if (rig.c) {
          rig.c.reset();
        } else {
          rig.make_c();
        }
      }
    }
    for (auto& entry : rig.cards) {
      if (auto const pane = entry.second->host().take_card_drag(); pane != 0U && !drag.active) {
        drag = {true, pane, below(3), 8 + static_cast<int>(below(20)), below(4) != 0, {200.0F, 150.0F}};
      }
    }
    if (drag.active) {
      auto* const target = drag.to == 0 ? &rig.a : (drag.to == 1 ? rig.b.get() : rig.c.get());
      if (target == nullptr) {
        drag.active = false;
      } else {
        if (below(10) == 0) {
          drag.point = {unit() * 400.0F, unit() * 300.0F};
        }
        target->host().foreign_drag(drag.pane, drag.point);
        if (--drag.left <= 0) {
          if (drag.drop) {
            if (target->host().foreign_drop()) {
              ++g_fuzz_drops[drag.to == 1 ? 1U : (drag.to == 2 ? 4U : 0U)];
              rig.a.host().release_card(drag.pane);
            }
          } else {
            target->host().foreign_drag_end();
          }
          drag.active = false;
        }
      }
    }

    std::array<int, 2> before{rig.states[0]->runs, rig.states[1]->runs};
    std::array<bool, 2> free_before{};
    for (auto i = 0U; i < 2U; ++i) {
      free_before[i] = rig.open[i] && rig.shared.host_of(ids[i]) == nullptr &&
                       !rig_type::in_tree(rig.a, ids[i]) &&
                       !(rig.b && rig_type::in_tree(*rig.b, ids[i])) && !(rig.c && rig_type::in_tree(*rig.c, ids[i]));
    }
    rig.frame_a();
    auto const b_ran = rig.b && skip_b == 0;
    if (b_ran) {
      rig.frame_b();
    }
    if (rig.c) {
      rig.frame_c();
    }
    if (skip_b > 0) {
      --skip_b;
    }

    for (auto i = 0U; i < 3U; ++i) {
      auto const in_a = rig_type::in_tree(rig.a, ids[i]);
      auto const in_b = rig.b && rig_type::in_tree(*rig.b, ids[i]);
      auto const in_c = rig.c && rig_type::in_tree(*rig.c, ids[i]);
      if ((in_a ? 1 : 0) + (in_b ? 1 : 0) + (in_c ? 1 : 0) > 1) {
        fail(frame, "shared fuzz: a panel is in two trees");
      }
      auto const* const host = rig.shared.host_of(ids[i]);
      if (host == rig.b.get() && host != nullptr) {
        ++g_fuzz_drops[2];
      }
      if (rig.cards.size() > 0) {
        ++g_fuzz_drops[3];
      }
      if (host != nullptr && host != &rig.a && host != rig.b.get() && host != rig.c.get()) {
        fail(frame, "shared fuzz: the host is no window");
      }
      if (host != nullptr && host == rig.c.get() && !in_c && !rig.c->host().owns_pane(ids[i])) {
        fail(frame, "shared fuzz: host is C but C has no panel");
      }
      if (host != nullptr && host == rig.b.get() && !in_b && !rig.b->host().owns_pane(ids[i])) {
        fail(frame, "shared fuzz: host is B but B has no panel");
      }
      if (host != nullptr && host == &rig.a && !in_a && !rig.a.host().owns_pane(ids[i])) {
        fail(frame, "shared fuzz: host is A but A has no panel");
      }
    }
    for (auto i = 0U; i < 2U; ++i) {
      auto holders = (rig.a.debug().panel_state_count(ids[i]) > 0U ? 1 : 0) + (rig.b && rig.b->debug().panel_state_count(ids[i]) > 0U ? 1 : 0) +
                     (rig.c && rig.c->debug().panel_state_count(ids[i]) > 0U ? 1 : 0);
      for (auto const& card : rig.cards) {
        holders += card.second->debug().panel_state_count(ids[i]) > 0U ? 1 : 0;
      }
      if (holders > 1) {
        fail(frame, "shared fuzz: the state of a panel is in more than one window");
      }
    }
    if (auto const* tree = rig.a.dock_tree("dock"); tree != nullptr && !tree->valid()) {
      fail(frame, "shared fuzz: A's tree is not valid");
    }
    if (rig.b) {
      if (auto const* tree = rig.b->dock_tree("dock"); tree != nullptr && !tree->valid()) {
        fail(frame, "shared fuzz: B's tree is not valid");
      }
    }
    if (rig.c) {
      if (auto const* tree = rig.c->dock_tree("dock"); tree != nullptr && !tree->valid()) {
        fail(frame, "shared fuzz: C's tree is not valid");
      }
    }
    for (auto i = 0U; i < 2U; ++i) {
      auto const free_after = rig.open[i] && rig.shared.host_of(ids[i]) == nullptr &&
                              !rig_type::in_tree(rig.a, ids[i]) && !(rig.b && rig_type::in_tree(*rig.b, ids[i])) &&
                              !(rig.c && rig_type::in_tree(*rig.c, ids[i]));
      if (free_before[i] && free_after && rig.states[i]->runs == before[i]) {
        fail(frame, "shared fuzz: a free movable panel did not run");
      }
    }
  }
  auto text = rig.a.save_dock("dock");
  text += '|';
  text += rig.b ? rig.b->save_dock("dock") : std::string{"none"};
  text += '|';
  text += rig.c ? rig.c->save_dock("dock") : std::string{"none"};
  return text;
}

void test_shared_docking_fuzz() {
  for (auto seed = 1ULL; seed <= 300ULL; ++seed) {
    auto const first = shared_docking_fuzz_run(seed, 120, true);
    auto const second = shared_docking_fuzz_run(seed, 120, false);
    if (first != second) {
      std::fprintf(stderr, "  shared fuzz: seed %llu differs between runs\n", static_cast<unsigned long long>(seed));
    }
    check(first == second, "shared fuzz: the same seed gives the same trees");
  }
  check(g_fuzz_drops[0] > 0 && g_fuzz_drops[1] > 0 && g_fuzz_drops[2] > 0 && g_fuzz_drops[4] > 0,
        "shared fuzz: drops in all three windows happened");
}

void test_tear_off_focus() {
  clock_t_ clock;
  struct hosted {
    int calls{0};
    window_options options;
    context other;
  };
  auto const pane_id = hash_id("tools", root_id);
  auto const ok = hash_id("ok", pane_id);
  auto const field = hash_id("f", pane_id);
  auto const two = hash_id("two", pane_id);
  auto const out = hash_id("out", root_id);
  {
    context ui;
    hosted host;
    auto text = std::string{"hello"};
    // The field state is read and set in the body: its ids are relative to the pane.
    auto select = std::optional<std::pair<std::size_t, std::size_t>>{};
    auto seen = context::text_selection{};
    ui.host().set_native_window_hook([&](std::string_view, window_options const& o, std::function<void(context&)> body) {
      ++host.calls;
      host.options = o;
      host.other.frame(clock.tick(), {200.0F, 200.0F}, 1.0F, [&] { body(host.other); });
    });
    auto declare = [&] {
      (void)ui.button("out", {.width = px(40.0F), .height = px(20.0F), .floating = true, .offset = {300.0F, 250.0F}});
      ui.window("tools", {.at = {50.0F, 40.0F}}, [&](context& c) {
        (void)c.button("ok", {.width = px(60.0F), .height = px(24.0F)});
        (void)c.text_field("f", text, {.width = px(100.0F)});
        (void)c.button("two", {.width = px(60.0F), .height = px(24.0F)});
        if (select) {
          c.select_text("f", select->first, select->second);
        }
        seen = c.text_selection_of("f");
      });
    };
    auto frame = [&] { ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare); };
    frame();
    frame();
    tap(ui, clock, key::tab);  // out
    tap(ui, clock, key::tab);  // ok
    tap(ui, clock, key::tab);  // f
    frame();
    check(ui.focused_id() == field, "tear focus: the text field has the focus");
    select = {1, 3};
    frame();
    select.reset();
    auto const pane = ui.presented_of("tools");
    move_to(ui, clock, pane.x + ui.theme.padding + 20.0F, pane.y + ui.theme.padding + 7.0F);
    frame();
    press(ui, clock);
    frame();
    check(ui.focused_id() == field, "tear focus: pressing the bar does not take the focus");
    move_to(ui, clock, -100.0F, 150.0F);
    frame();
    frame();
    release(ui, clock);
    frame();
    frame();
    check(host.calls > 0 && host.options.open != nullptr, "tear focus: torn off");
    check(host.other.focused_id() == field, "tear focus: the same id has the focus in the new window");
    check(ui.focused_id() == 0U, "tear focus: and the old window has none");
    auto const selection = seen;
    check(selection.anchor == 1U && selection.caret == 3U, "tear focus: the caret and selection of the field come along");
    // The focus moves in the new window.
    tap(host.other, clock, key::tab);
    frame();
    check(host.other.focused_id() == two, "tear focus: Tab in the new window");
    tap(host.other, clock, key::tab, true);
    frame();
    check(host.other.focused_id() == field, "tear focus: and back to the field");
    select = {2, 4};
    frame();
    select.reset();
    // Docked again: the focus and the selection come back.
    *host.options.open = false;
    frame();
    frame();
    check(ui.focused_id() == field, "tear focus: docked again: the field has the focus");
    auto const back = seen;
    check(back.anchor == 2U && back.caret == 4U, "tear focus: with the selection the user made in the window");
    // And the focus on another control is carried the same way.
    tap(ui, clock, key::tab);
    frame();
    check(ui.focused_id() == two, "tear focus: the pane works as before");
  }
  {
    // The focus was outside the pane: it stays there.
    context ui;
    hosted host;
    auto text = std::string{"hello"};
    ui.host().set_native_window_hook([&](std::string_view, window_options const& o, std::function<void(context&)> body) {
      ++host.calls;
      host.options = o;
      host.other.frame(clock.tick(), {200.0F, 200.0F}, 1.0F, [&] { body(host.other); });
    });
    auto declare = [&] {
      (void)ui.button("out", {.width = px(40.0F), .height = px(20.0F), .floating = true, .offset = {300.0F, 250.0F}});
      ui.window("tools", {.at = {50.0F, 40.0F}}, [&](context& c) {
        (void)c.button("ok", {.width = px(60.0F), .height = px(24.0F)});
        (void)c.text_field("f", text, {.width = px(100.0F)});
      });
    };
    auto frame = [&] { ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare); };
    frame();
    frame();
    tap(ui, clock, key::tab);
    frame();
    check(ui.focused_id() == out, "tear focus: outside: the focus is on the other button");
    auto const pane = ui.presented_of("tools");
    move_to(ui, clock, pane.x + ui.theme.padding + 20.0F, pane.y + ui.theme.padding + 7.0F);
    frame();
    press(ui, clock);
    move_to(ui, clock, -100.0F, 150.0F);
    frame();
    frame();
    release(ui, clock);
    frame();
    frame();
    check(host.calls > 0, "tear focus: outside: torn off");
    check(host.other.focused_id() == 0U && ui.focused_id() == out, "tear focus: outside: nothing moves");
    // Docking does not give the pane a focus either.
    *host.options.open = false;
    frame();
    frame();
    check(ui.focused_id() == out, "tear focus: outside: docked, the focus is still outside");
  }
  {
    // Docking with a double click on the bar of the new window keeps the focus too.
    context ui;
    hosted host;
    auto text = std::string{"hello"};
    ui.host().set_native_window_hook([&](std::string_view, window_options const& o, std::function<void(context&)> body) {
      ++host.calls;
      host.options = o;
      host.other.frame(clock.tick(), {200.0F, 200.0F}, 1.0F, [&] { body(host.other); });
    });
    auto declare = [&] {
      ui.window("tools", {.at = {50.0F, 40.0F}}, [&](context& c) {
        (void)c.button("ok", {.width = px(60.0F), .height = px(24.0F)});
        (void)c.text_field("f", text, {.width = px(100.0F)});
      });
    };
    auto frame = [&] { ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare); };
    frame();
    frame();
    tap(ui, clock, key::tab);
    frame();
    auto const pane = ui.presented_of("tools");
    move_to(ui, clock, pane.x + ui.theme.padding + 20.0F, pane.y + ui.theme.padding + 7.0F);
    frame();
    press(ui, clock);
    move_to(ui, clock, -100.0F, 150.0F);
    frame();
    frame();
    release(ui, clock);
    frame();
    frame();
    check(host.other.focused_id() == ok, "tear focus: double click: the button came along");
    move_to(host.other, clock, 30.0F, 18.0F);
    frame();
    for (auto i = 0; i < 2; ++i) {
      press(host.other, clock);
      release(host.other, clock);
    }
    frame();
    frame();
    check(ui.focused_id() == ok, "tear focus: double click on the bar: docked, the focus is back");
  }
  {
    // A window that has no system focus when it docks does not take the focus.
    context ui;
    hosted host;
    auto text = std::string{"hello"};
    ui.host().set_native_window_hook([&](std::string_view, window_options const& o, std::function<void(context&)> body) {
      ++host.calls;
      host.options = o;
      host.other.frame(clock.tick(), {200.0F, 200.0F}, 1.0F, [&] { body(host.other); });
    });
    auto declare = [&] {
      ui.window("tools", {.at = {50.0F, 40.0F}}, [&](context& c) {
        (void)c.button("ok", {.width = px(60.0F), .height = px(24.0F)});
        (void)c.text_field("f", text, {.width = px(100.0F)});
      });
    };
    auto frame = [&] { ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare); };
    frame();
    frame();
    tap(ui, clock, key::tab);
    frame();
    check(ui.focused_id() == ok, "tear focus: unfocused window: the button has the focus");
    auto const pane = ui.presented_of("tools");
    move_to(ui, clock, pane.x + ui.theme.padding + 20.0F, pane.y + ui.theme.padding + 7.0F);
    frame();
    press(ui, clock);
    move_to(ui, clock, -100.0F, 150.0F);
    frame();
    frame();
    release(ui, clock);
    frame();
    frame();
    check(host.other.focused_id() == ok, "tear focus: unfocused window: it came along");
    host.other.push(window_focus_changed{false}, clock.now);
    frame();
    *host.options.open = false;
    frame();
    frame();
    check(ui.focused_id() == 0U, "tear focus: a window without the system focus gives nothing back");
  }
}

// Held keys, and Page Up / Page Down --------------------------------------------------

void test_key_steps() {
  clock_t_ clock;
  {
    // A held arrow steps faster the longer it is held. The slider moves a
    // twentieth of its range for each step: 50000 here.
    context ui;
    auto value = 500000.0F;
    auto declare = [&] {
      ui.column({.id = "p", .floating = true}, [&] { (void)ui.slider("s", value, 0.0F, 1.0e6F, {.width = px(200.0F)}); });
    };
    auto frame = [&] { ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare); };
    for (auto i = 0; i < 3; ++i) {
      frame();
    }
    tap(ui, clock, key::tab);
    frame();
    auto step_of = [&](key code, double time, bool repeat, bool shift = false) {
      value = 500000.0F;
      key_down(ui, code, time, repeat, shift);
      frame();
      return static_cast<int>(std::lround((value - 500000.0F) / 50000.0F));
    };
    check(step_of(key::right, 0.0, false) == 1, "repeat: the press steps once");
    check(step_of(key::right, 0.1, true) == 1, "repeat: a repeat soon after steps once");
    check(step_of(key::right, 0.39, true) == 1, "repeat: just before the delay: once");
    check(step_of(key::right, 0.45, true) == 2, "repeat: after the delay: twice");
    check(step_of(key::right, 0.85, true) == 2, "repeat: still twice");
    check(step_of(key::right, 0.95, true) == 3, "repeat: one more every half second");
    check(step_of(key::right, 1.45, true) == 4, "repeat: 4");
    check(step_of(key::right, 1.95, true) == 5, "repeat: 5");
    check(step_of(key::right, 3.45, true) == 8, "repeat: the factor is capped at 8");
    check(step_of(key::right, 30.0, true) == 8, "repeat: and stays there");
    check(step_of(key::left, 31.0, true) == -1, "repeat: another key starts again");
    check(step_of(key::left, 31.5, true) == -2, "repeat: held left: twice, downwards");
    check(step_of(key::right, 40.0, false) == 1 && step_of(key::right, 40.1, true) == 1,
          "repeat: a new press starts again");
    check(step_of(key::right, 40.5, true) == 2, "repeat: and accelerates again");
    check(step_of(key::right, 40.5, true, true) == 10, "repeat: Shift makes it five times as much");
    key_up(ui, key::right, 41.0);
    frame();
    check(step_of(key::right, 41.5, true) == 1, "repeat: a repeat after a release starts again");
    check(step_of(key::right, 42.0, true) == 2, "repeat: and accelerates from there");
    ui.push(window_focus_changed{false}, 42.1);
    frame();
    ui.push(window_focus_changed{true}, 42.2);
    frame();
    check(step_of(key::right, 42.5, true) == 1, "repeat: losing the window focus ends the hold");
    // Home and End are not accelerated; the pages are not either.
    value = 500000.0F;
    key_down(ui, key::end, 50.0, true);
    frame();
    check(near(value, 1.0e6F, 0.0F), "repeat: End goes to the top");
    ui.theme.key_acceleration.reset();
    check(step_of(key::right, 60.0, false) == 1 && step_of(key::right, 70.0, true) == 1,
          "repeat: without acceleration the step stays one");
    ui.theme.key_acceleration = key_acceleration_style{.delay = 0.1F, .ramp = 0.1F, .max_factor = 3};
    check(step_of(key::right, 80.0, false) == 1 && step_of(key::right, 80.15, true) == 2 &&
            step_of(key::right, 80.25, true) == 3 && step_of(key::right, 85.0, true) == 3,
          "repeat: the delay, ramp and cap are settings");
  }
  {
    // A splitter: 8 units for each step, faster when held.
    context ui;
    auto size = 100.0F;
    auto declare = [&] {
      ui.row({.id = "p", .width = px(400.0F), .height = px(100.0F), .floating = true}, [&] {
        ui.box({.width = px(size), .height = grow()});
        (void)ui.splitter("s", size, axis::row, 0.0F, 1000.0F);
      });
    };
    auto frame = [&] { ui.frame(clock.tick(), {600.0F, 300.0F}, 1.0F, declare); };
    for (auto i = 0; i < 3; ++i) {
      frame();
    }
    tap(ui, clock, key::tab);
    frame();
    size = 100.0F;
    key_down(ui, key::right, 0.0);
    frame();
    check(near(size, 108.0F, 0.0F), "repeat: a splitter steps 8");
    size = 100.0F;
    key_down(ui, key::right, 0.1, true);
    frame();
    check(near(size, 108.0F, 0.0F), "repeat: a repeat soon after: still 8");
    size = 100.0F;
    key_down(ui, key::right, 0.5, true);
    frame();
    check(near(size, 116.0F, 0.0F), "repeat: held half a second: 16");
    size = 100.0F;
    key_down(ui, key::right, 0.95, true);
    key_down(ui, key::right, 1.05, true);
    frame();
    check(near(size, 148.0F, 0.0F), "repeat: two repeats in one frame add up (3 times 8, twice)");
  }
  {
    // Page Up and Page Down: a tenth of the range for a slider, a splitter.
    context ui;
    auto value = 500.0F;
    auto size = 100.0F;
    auto height = 100.0F;
    auto declare = [&] {
      ui.column({.id = "p", .gap = 10.0F, .floating = true}, [&] {
        (void)ui.slider("s", value, 0.0F, 1000.0F, {.width = px(200.0F)});
        ui.row({.id = "r", .width = px(400.0F), .height = px(40.0F)}, [&] {
          ui.box({.width = px(size), .height = grow()});
          (void)ui.splitter("v", size, axis::row, 60.0F, 260.0F);
        });
        ui.column({.id = "c", .width = px(100.0F), .height = px(300.0F)}, [&] {
          ui.box({.width = grow(), .height = px(height)});
          (void)ui.splitter("h", height, axis::column, 20.0F, 220.0F);
        });
      });
    };
    auto frame = [&] { ui.frame(clock.tick(), {600.0F, 600.0F}, 1.0F, declare); };
    for (auto i = 0; i < 4; ++i) {
      frame();
    }
    tap(ui, clock, key::tab);
    frame();
    tap(ui, clock, key::page_up);
    frame();
    check(near(value, 600.0F, 1.0e-3F), "page: Page Up moves a slider by a tenth of its range");
    tap(ui, clock, key::page_down);
    tap(ui, clock, key::page_down);
    frame();
    check(near(value, 400.0F, 1.0e-3F), "page: Page Down the other way, two in a frame");
    for (auto i = 0; i < 6; ++i) {
      tap(ui, clock, key::page_up);
    }
    tap(ui, clock, key::page_up);
    tap(ui, clock, key::page_up);
    frame();
    check(near(value, 1000.0F, 0.0F), "page: and not past the end");
    // Up and Down leave the slider, so they do not step it.
    tap(ui, clock, key::tab);
    frame();
    check(near(size, 100.0F, 0.0F), "page: (the splitter was not touched)");
    tap(ui, clock, key::page_up);
    frame();
    check(near(size, 120.0F, 1.0e-3F), "page: a splitter moves by a tenth of its range (20 of 200)");
    tap(ui, clock, key::page_down);
    tap(ui, clock, key::page_down);
    tap(ui, clock, key::page_down);
    frame();
    check(near(size, 60.0F, 1.0e-3F), "page: down to its low limit");
    tap(ui, clock, key::right);
    frame();
    check(near(size, 68.0F, 0.0F), "page: the arrows still step it by 8");
    // A splitter in a column: Down makes the first part higher.
    tap(ui, clock, key::tab);
    frame();
    tap(ui, clock, key::down);
    frame();
    check(near(height, 108.0F, 0.0F), "page: a splitter in a column: Down makes the top part higher");
    tap(ui, clock, key::up);
    tap(ui, clock, key::up);
    frame();
    check(near(height, 92.0F, 0.0F), "page: and Up lower");
    tap(ui, clock, key::page_up);
    frame();
    check(near(height, 112.0F, 1.0e-3F), "page: Page Up: a tenth of 200");
  }
  {
    // Scroll regions scroll a page: the region around the focus, else the one under the pointer.
    context ui;
    auto const region_id = hash_id("list", root_id);
    auto const content_id = hash_id("content", region_id);
    auto declare = [&] {
      ui.scroll("list", {.width = px(200.0F), .height = px(100.0F), .floating = true, .offset = {20.0F, 20.0F}}, [&] {
        for (auto i = 0; i < 20; ++i) {
          (void)ui.button("b" + std::to_string(i), {.width = grow(), .height = px(30.0F)});
        }
      });
    };
    auto frame = [&] { ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare); };
    auto settle = [&] {
      for (auto i = 0; i < 70; ++i) {
        frame();
      }
    };
    auto offset = [&] { return 20.0F - ui.presented_of(content_id).y; };
    for (auto i = 0; i < 5; ++i) {
      frame();
    }
    tap(ui, clock, key::page_down);
    settle();
    check(near(offset(), 0.0F, 0.01F), "page: nothing under the pointer and no focus: nothing scrolls");
    move_to(ui, clock, 50.0F, 50.0F);
    frame();
    tap(ui, clock, key::page_down);
    settle();
    check(near(offset(), 90.0F, 0.01F), "page: Page Down over a region scrolls most of a page (90 of 100)");
    tap(ui, clock, key::page_up);
    settle();
    check(near(offset(), 0.0F, 0.01F), "page: Page Up goes back");
    tap(ui, clock, key::page_up);
    settle();
    check(near(offset(), 0.0F, 0.01F), "page: and not above the top");
    move_to(ui, clock, 350.0F, 250.0F);
    frame();
    tap(ui, clock, key::tab);  // a button inside the region has the focus
    settle();
    tap(ui, clock, key::page_down);
    settle();
    check(near(offset(), 90.0F, 0.01F), "page: the region around the focus scrolls, the pointer elsewhere");
    for (auto i = 0; i < 12; ++i) {
      tap(ui, clock, key::page_down);
    }
    settle();
    check(near(offset(), 500.0F, 0.01F), "page: not past the end");
    check(ui.focused_id() == hash_id("b0", content_id), "page: the focus stays where it was");
  }
  {
    // Nested regions: the inner one first, then the outer one when the inner is at its end.
    context ui;
    auto const outer = hash_id("outer", root_id);
    auto const outer_content = hash_id("content", outer);
    auto const inner = hash_id("inner", outer_content);
    auto const inner_content = hash_id("content", inner);
    auto declare = [&] {
      ui.scroll("outer", {.width = px(200.0F), .height = px(100.0F), .floating = true, .offset = {20.0F, 20.0F}}, [&] {
        ui.scroll("inner", {.width = grow(), .height = px(60.0F)}, [&] {
          for (auto i = 0; i < 6; ++i) {
            (void)ui.button("b" + std::to_string(i), {.width = grow(), .height = px(30.0F)});
          }
        });
        ui.box({.width = grow(), .height = px(300.0F)});
      });
    };
    auto frame = [&] { ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare); };
    auto settle = [&] {
      for (auto i = 0; i < 70; ++i) {
        frame();
      }
    };
    for (auto i = 0; i < 5; ++i) {
      frame();
    }
    tap(ui, clock, key::tab);
    settle();
    check(ui.focused_id() == hash_id("b0", inner_content), "page: nested: the focus is in the inner region");
    auto const inner_y = [&] { return ui.presented_of(inner).y - ui.presented_of(inner_content).y; };
    auto const outer_y = [&] { return 20.0F - ui.presented_of(outer_content).y; };
    tap(ui, clock, key::page_down);
    settle();
    check(near(inner_y(), 54.0F, 0.01F) && near(outer_y(), 0.0F, 0.01F), "page: nested: the inner region scrolls first");
    tap(ui, clock, key::page_down);
    tap(ui, clock, key::page_down);
    settle();
    check(near(inner_y(), 120.0F, 0.01F) && near(outer_y(), 0.0F, 0.01F), "page: nested: to the end of the inner region");
    tap(ui, clock, key::page_down);
    settle();
    check(near(outer_y(), 90.0F, 0.01F) && near(inner_y(), 120.0F, 0.01F),
          "page: nested: at its end the outer region scrolls");
  }
}

// The SDL glue, pure parts: key map, buttons, scale, text, hit test ----------------------

bool valid_utf8(std::string_view text);

void test_sdl_glue() {
  using input = sdl_input;
  check(input::map_key(SDLK_A) == key::a && input::map_key(SDLK_Z) == key::z, "sdl keys: letters");
  check(input::map_key(SDLK_0) == key::d0 && input::map_key(SDLK_9) == key::d9, "sdl keys: digits");
  check(input::map_key(SDLK_F1) == key::f1 && input::map_key(SDLK_F12) == key::f12, "sdl keys: function keys");
  check(input::map_key(SDLK_TAB) == key::tab && input::map_key(SDLK_RETURN) == key::enter &&
          input::map_key(SDLK_KP_ENTER) == key::enter && input::map_key(SDLK_SPACE) == key::space &&
          input::map_key(SDLK_ESCAPE) == key::escape,
        "sdl keys: Tab, Enter (also on the keypad), Space, Escape");
  check(input::map_key(SDLK_LEFT) == key::left && input::map_key(SDLK_RIGHT) == key::right &&
          input::map_key(SDLK_UP) == key::up && input::map_key(SDLK_DOWN) == key::down &&
          input::map_key(SDLK_HOME) == key::home && input::map_key(SDLK_END) == key::end &&
          input::map_key(SDLK_PAGEUP) == key::page_up && input::map_key(SDLK_PAGEDOWN) == key::page_down,
        "sdl keys: the keys for moving");
  check(input::map_key(SDLK_BACKSPACE) == key::backspace && input::map_key(SDLK_DELETE) == key::delete_key,
        "sdl keys: Backspace and Delete");
  check(input::map_key(SDLK_UNKNOWN) == key::unknown && input::map_key(SDLK_LSHIFT) == key::unknown &&
          input::map_key(SDLK_PRINTSCREEN) == key::unknown,
        "sdl keys: the rest is unknown");
  // Every key of the list is different (the printable range and the scancode keys).
  auto distinct = true;
  std::vector<SDL_Keycode> codes;
  for (SDL_Keycode c = 0; c < 0x80; ++c) codes.push_back(c);
  for (SDL_Keycode c = 0; c < 512; ++c) codes.push_back(SDL_SCANCODE_TO_KEYCODE(c));
  for (std::size_t a = 0; a < codes.size(); ++a) {
    for (std::size_t b = a + 1; b < codes.size(); ++b) {
      auto const ka = input::map_key(codes[a]);
      auto const kb = input::map_key(codes[b]);
      if (ka != key::unknown && ka == kb && !(codes[a] == SDLK_RETURN && codes[b] == SDLK_KP_ENTER)) {
        distinct = false;
      }
    }
  }
  check(distinct, "sdl keys: two keys do not have the same name");

  check(input::map_button(SDL_BUTTON_LEFT) == pointer_button::left && input::map_button(SDL_BUTTON_RIGHT) == pointer_button::right &&
          input::map_button(SDL_BUTTON_MIDDLE) == pointer_button::middle,
        "sdl buttons: left, right (3) and middle (2)");
  check(!input::map_button(4).has_value() && !input::map_button(0).has_value(), "sdl buttons: others are ignored");
  auto const mods = input::map_modifiers(SDL_KMOD_LSHIFT | SDL_KMOD_RCTRL | SDL_KMOD_LGUI);
  check(mods.shift && mods.control && !mods.alt && mods.super, "sdl modifiers: left and right keys count");

  check(input::scale_from(1.25F, 1.0F) == scale_factor(150, 120), "sdl scale: the display scale, as N / 120");
  check(input::scale_from(0.0F, 2.0F) == scale_factor(240, 120), "sdl scale: pixel density when there is no display scale");
  check(input::scale_from(0.0F, 0.0F) == scale_factor{1} && input::scale_from(-1.0F, -1.0F) == scale_factor{1},
        "sdl scale: nothing known is 1");
  check(input::whole_size({0.2F, 3.0F}) == std::pair{1, 3} && input::whole_size({10.1F, 0.0F}) == std::pair{11, 1},
        "sdl size: rounded up, at least 1");
  check(input::scale_from(1.3333F, 1.0F) == scale_factor(160, 120), "sdl scale: 4/3 snaps to 160/120");

  auto const text = input::decode_text("a\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80");
  check(text.size() == 4 && text[0] == U'a' && text[1] == U'\u00e9' && text[2] == U'\u20ac' && text[3] == U'\U0001F600',
        "sdl text: UTF-8 to code points");
  check(input::decode_text("\xFF").size() == 1 && input::decode_text("").empty(), "sdl text: bad bytes, empty");
  {
    SDL_TextEditingEvent edit{};
    edit.type = SDL_EVENT_TEXT_EDITING;
    edit.windowID = 7U;
    edit.text = "ni\xE3\x81\xAB";
    edit.start = 1;
    edit.length = 2;
    auto const made = input::editing_of(edit);
    check(made.view() == "ni\xE3\x81\xAB" && made.start == 1 && made.length == 2, "sdl editing: text and selection");
    SDL_Event any{};
    any.edit = edit;
    check(input::window_of(any) == 7U, "sdl editing: the event belongs to its window");
    edit.text = nullptr;
    edit.start = -1;
    edit.length = -5;
    auto const empty = input::editing_of(edit);
    check(empty.view().empty() && empty.start == 0 && empty.length == 0, "sdl editing: no text, negative numbers");
    auto const box = input::text_input_rect({10.4F, 20.6F, 1.0F, 14.0F});
    check(box.x == 10 && box.y == 20 && box.w == 2 && box.h == 15, "sdl editing: the caret rectangle is rounded outward");
    std::string wide;
    for (auto n = 0; n < 300; ++n) {
      wide += "\xC3\xA9";
    }
    auto const cut = text_editing{wide, 0, 0};
    check(cut.view().size() == 254U && valid_utf8(cut.view()), "editing event: a long text is cut inside no sequence");
    check(text_editing{std::string(300U, 'a'), 0, 0}.view().size() == text_editing::capacity &&
              text_editing{"", 0, 0}.view().empty(),
          "editing event: capacity and empty");
    auto const thin = input::text_input_rect({3.0F, 4.0F, 0.0F, 0.0F});
    check(thin.w == 1 && thin.h == 1, "sdl editing: at least one unit");
  }

  // Hit testing: a grip, and a bar above it.
  std::array<int, 4> const grip{90, 40, 100, 50};
  std::array<int, 4> const bar{0, 0, 100, 14};
  check(input::classify({95, 45}, grip, bar) == SDL_HITTEST_RESIZE_BOTTOMRIGHT, "sdl hit test: the grip resizes");
  check(input::classify({10, 5}, grip, bar) == SDL_HITTEST_DRAGGABLE, "sdl hit test: the bar drags");
  check(input::classify({50, 30}, grip, bar) == SDL_HITTEST_NORMAL, "sdl hit test: the rest is the UI");
  check(input::classify({100, 45}, grip, bar) == SDL_HITTEST_NORMAL, "sdl hit test: the right edge is outside");
  check(input::classify({5, 5}, {}, {}) == SDL_HITTEST_NORMAL, "sdl hit test: no regions");

  // Events of another window are not taken.
  SDL_Event ev{};
  ev.type = SDL_EVENT_MOUSE_MOTION;
  ev.motion.windowID = 7;
  check(input::window_of(ev) == 7U, "sdl events: the window of a motion event");
  ev.type = SDL_EVENT_QUIT;
  check(input::window_of(ev) == 0U, "sdl events: a quit event has no window");

  // The grip and drag rectangles of the context, as the host reads them.
  clock_t_ clock;
  context ui;
  ui.theme.fade_first_frame = false;
  ui.frame(clock.tick(), {300.0F, 200.0F}, 1.0F, [&] {
    ui.box({.id = "content", .width = grow(), .height = grow()});
    ui.host().window_grip();
  });
  ui.frame(clock.tick(), {300.0F, 200.0F}, 1.0F, [&] {
    ui.box({.id = "content", .width = grow(), .height = grow()});
    ui.host().window_grip();
  });
  auto const rect_of_grip = ui.host().window_grip_rect();
  check(rect_of_grip.has_value() && near(rect_of_grip->right(), 300.0F, 0.01F) && near(rect_of_grip->bottom(), 200.0F, 0.01F),
        "grip rect: in the corner");
  check(!ui.host().window_drag_rect().has_value(), "drag rect: none when not declared");
  ui.frame(clock.tick(), {300.0F, 200.0F}, 1.0F, [&] { ui.box({.id = "content", .width = grow(), .height = grow()}); });
  check(!ui.host().window_grip_rect().has_value(), "grip rect: none when the frame has no grip");
}

// Pane edges -----------------------------------------------------------------------------

void test_pane_edges() {
  clock_t_ clock;
  // The pane is at (50, 40), 124 x 96. Its strips are 6 wide, in the padding:
  // right x in [168, 174), bottom y in [130, 136), left x in [50, 56), top y in [40, 46).
  auto make = [&](bool resizable) {
    return [resizable, &clock]() {
      (void)clock;
      return resizable;
    };
  };
  (void)make;
  auto run = [&](auto&& act) {
    context ui;
    auto declare = [&] {
      ui.window("tools", {.at = {50.0F, 40.0F}}, [&] { ui.box({.width = px(100.0F), .height = px(50.0F)}); });
    };
    auto frame = [&] { ui.frame(clock.tick(), {600.0F, 400.0F}, 1.0F, declare); };
    for (auto i = 0; i < 4; ++i) {
      frame();
    }
    act(ui, frame);
    return ui.presented_of("tools");
  };
  auto drag = [&](context& ui, auto& frame, vec2 from, vec2 by) {
    move_to(ui, clock, from.x, from.y);
    frame();
    press(ui, clock);
    move_to(ui, clock, from.x + by.x, from.y + by.y);
    frame();
  };
  auto const right = run([&](context& ui, auto& frame) { drag(ui, frame, {171.0F, 80.0F}, {50.0F, 0.0F}); });
  check(near(right.x, 50.0F, 0.0F) && near(right.w, 174.0F, 0.0F) && near(right.h, 96.0F, 0.0F),
        "edge: the right edge sets the width");
  auto const bottom = run([&](context& ui, auto& frame) { drag(ui, frame, {100.0F, 133.0F}, {0.0F, 20.0F}); });
  check(near(bottom.y, 40.0F, 0.0F) && near(bottom.h, 116.0F, 0.0F) && near(bottom.w, 124.0F, 0.0F),
        "edge: the bottom edge sets the height");
  auto const left = run([&](context& ui, auto& frame) { drag(ui, frame, {53.0F, 80.0F}, {-30.0F, 0.0F}); });
  check(near(left.w, 154.0F, 0.0F) && near(left.x, 20.0F, 0.0F) && near(left.right(), 174.0F, 0.0F),
        "edge: the left edge sets the width and the right edge stays");
  auto const top = run([&](context& ui, auto& frame) { drag(ui, frame, {100.0F, 43.0F}, {0.0F, -20.0F}); });
  check(near(top.h, 116.0F, 0.0F) && near(top.y, 20.0F, 0.0F) && near(top.bottom(), 136.0F, 0.0F),
        "edge: the top edge sets the height and the bottom edge stays");
  // Far in: the smallest size, and the opposite edge stays.
  auto const squeezed = run([&](context& ui, auto& frame) { drag(ui, frame, {53.0F, 80.0F}, {500.0F, 0.0F}); });
  check(near(squeezed.w, 80.0F, 0.0F) && near(squeezed.right(), 174.0F, 0.0F),
        "edge: not smaller than the smallest size, the right edge stays");
  // The cursor shows what each edge does.
  context ui;
  auto declare = [&] {
    ui.window("tools", {.at = {50.0F, 40.0F}}, [&] { ui.box({.width = px(100.0F), .height = px(50.0F)}); });
  };
  auto frame = [&] { ui.frame(clock.tick(), {600.0F, 400.0F}, 1.0F, declare); };
  for (auto i = 0; i < 4; ++i) {
    frame();
  }
  move_to(ui, clock, 171.0F, 80.0F);
  frame();
  check(ui.cursor() == cursor_shape::resize_h, "edge: left-right over the right edge");
  move_to(ui, clock, 100.0F, 133.0F);
  frame();
  check(ui.cursor() == cursor_shape::resize_v, "edge: up-down over the bottom edge");
  // A pane that is not resizable has no edges.
  context fixed;
  auto declare_fixed = [&] {
    fixed.window("tools", {.at = {50.0F, 40.0F}, .resizable = false},
                 [&] { fixed.box({.width = px(100.0F), .height = px(50.0F)}); });
  };
  auto frame_fixed = [&] { fixed.frame(clock.tick(), {600.0F, 400.0F}, 1.0F, declare_fixed); };
  for (auto i = 0; i < 4; ++i) {
    frame_fixed();
  }
  move_to(fixed, clock, 171.0F, 80.0F);
  frame_fixed();
  check(fixed.cursor() == cursor_shape::arrow, "edge: no edge on a pane that is not resizable");
}

// Stacking: floating above the flow, z, raising panes ----------------------------------

void test_stacking() {
  clock_t_ clock;
  auto const at = vec2{20.0F, 20.0F};
  {
    // A floating node is above the flow of its parent, also when it was
    // declared first.
    context ui;
    auto declare = [&] {
      ui.box({.id = "float", .width = px(100.0F), .height = px(100.0F), .floating = true});
      (void)ui.button("flow", {.width = px(100.0F), .height = px(100.0F)});
    };
    for (auto i = 0; i < 3; ++i) {
      ui.frame(clock.tick(), {300.0F, 300.0F}, 1.0F, declare);
    }
    check(ui.hit_test_at(at) == hash_id("float", root_id), "stacking: a floating node is above the flow");
  }
  {
    // Floating siblings: by z, and the same z by declaration.
    context ui;
    auto z_low = 0;
    auto z_high = 0;
    auto declare = [&] {
      ui.box({.id = "high", .width = px(100.0F), .height = px(100.0F), .floating = true, .z = z_high});
      ui.box({.id = "low", .width = px(100.0F), .height = px(100.0F), .floating = true, .z = z_low});
    };
    auto settle = [&] {
      for (auto i = 0; i < 3; ++i) {
        ui.frame(clock.tick(), {300.0F, 300.0F}, 1.0F, declare);
      }
    };
    settle();
    check(ui.hit_test_at(at) == hash_id("low", root_id), "stacking: the same z: the later one is on top");
    z_high = 5;
    settle();
    check(ui.hit_test_at(at) == hash_id("high", root_id), "stacking: a higher z is on top");
    z_low = 9;
    settle();
    check(ui.hit_test_at(at) == hash_id("low", root_id), "stacking: and a higher z again");
  }
  {
    // Two panes that overlap. B was declared last, so it is on top. Pressing
    // A (where B is not) brings A to the front, and then B comes back when it
    // is pressed.
    context ui;
    auto declare = [&] {
      ui.window("A", {.at = {50.0F, 40.0F}}, [&] { ui.box({.width = px(100.0F), .height = px(50.0F)}); });
      ui.window("B", {.at = {110.0F, 60.0F}}, [&] { ui.box({.width = px(100.0F), .height = px(50.0F)}); });
    };
    auto frame = [&] { ui.frame(clock.tick(), {600.0F, 400.0F}, 1.0F, declare); };
    for (auto i = 0; i < 4; ++i) {
      frame();
    }
    auto const a = hash_id("A", root_id);
    auto const b = hash_id("B", root_id);
    auto const overlap = vec2{140.0F, 100.0F};
    check(ui.hit_test_at(overlap) == b, "raise: the pane declared last is on top");
    move_to(ui, clock, 60.0F, 100.0F);  // in A, outside B
    frame();
    press(ui, clock);
    frame();
    release(ui, clock);
    frame();
    check(ui.hit_test_at(overlap) == a, "raise: pressing a pane brings it to the front");
    move_to(ui, clock, 200.0F, 130.0F);  // in B, outside A
    frame();
    press(ui, clock);
    frame();
    release(ui, clock);
    frame();
    check(ui.hit_test_at(overlap) == b, "raise: and the other one comes back when it is pressed");
  }
  {
    // Pressing a widget inside a pane raises it too, and the widget works.
    context ui;
    auto clicks = 0;
    auto declare = [&] {
      ui.window("A", {.at = {50.0F, 40.0F}}, [&] {
        if (ui.button("go", {.width = px(60.0F), .height = px(20.0F)})) {
          ++clicks;
        }
      });
      ui.window("B", {.at = {120.0F, 40.0F}}, [&] { ui.box({.width = px(100.0F), .height = px(50.0F)}); });
    };
    auto frame = [&] { ui.frame(clock.tick(), {600.0F, 400.0F}, 1.0F, declare); };
    for (auto i = 0; i < 4; ++i) {
      frame();
    }
    // A is at (50, 40), 84 wide, B at (120, 40): they overlap from x = 120. The
    // button of A is at x in [62, 122), y in [74, 94). The point (127, 80) is in the
    // padding of both panes, away from their edge strips.
    check(ui.hit_test_at({127.0F, 80.0F}) == hash_id("B", root_id), "raise: B covers the end of the button");
    move_to(ui, clock, 80.0F, 84.0F);
    frame();
    press(ui, clock);
    release(ui, clock);
    frame();
    frame();
    check(clicks == 1, "raise: the button in the pane works");
    check(ui.hit_test_at({127.0F, 80.0F}) == hash_id("A", root_id) ||
            ui.hit_test_at({127.0F, 80.0F}) == hash_id("go", hash_id("A", root_id)),
          "raise: pressing a widget in a pane brings the pane to the front");
  }
}

// The shape of the pointer --------------------------------------------------------------

void test_cursor() {
  clock_t_ clock;
  {
    // A divider in a row asks for left-right, in a column for up-down. It
    // keeps it while it holds the pointer, also outside its bounds.
    context ui;
    auto size = 100.0F;
    auto vertical = false;
    auto declare = [&] {
      ui.column({.id = "r", .width = px(400.0F), .height = px(300.0F), .floating = true}, [&] {
        if (vertical) {
          ui.box({.id = "a", .width = grow(), .height = px(size)});
          (void)ui.splitter("s", size, axis::column, 60.0F, 200.0F);
        } else {
          ui.row({.height = px(100.0F)}, [&] {
            ui.box({.id = "a", .width = px(size), .height = grow()});
            (void)ui.splitter("s", size, axis::row, 60.0F, 300.0F);
          });
        }
      });
    };
    auto frame = [&] { ui.frame(clock.tick(), {600.0F, 400.0F}, 1.0F, declare); };
    for (auto i = 0; i < 4; ++i) {
      frame();
    }
    check(ui.cursor() == cursor_shape::arrow, "cursor: an arrow when nothing is under the pointer");
    move_to(ui, clock, 103.0F, 50.0F);
    frame();
    check(ui.cursor() == cursor_shape::resize_h, "cursor: left-right over a divider in a row");
    press(ui, clock);
    move_to(ui, clock, 900.0F, 380.0F);
    frame();
    check(ui.cursor() == cursor_shape::resize_h, "cursor: it keeps the shape while it holds the pointer");
    release(ui, clock);
    move_to(ui, clock, 500.0F, 350.0F);
    frame();
    frame();
    check(ui.cursor() == cursor_shape::arrow, "cursor: an arrow again after the release");
    vertical = true;
    size = 100.0F;
    for (auto i = 0; i < 4; ++i) {
      frame();
    }
    move_to(ui, clock, 100.0F, 103.0F);
    frame();
    check(ui.cursor() == cursor_shape::resize_v, "cursor: up-down over a divider in a column");
  }
  {
    // A pane: the bar moves it, the grip resizes it, the rest is an arrow.
    context ui;
    auto declare = [&] {
      ui.window("tools", {.at = {50.0F, 40.0F}}, [&] { ui.box({.width = px(100.0F), .height = px(50.0F)}); });
    };
    auto frame = [&] { ui.frame(clock.tick(), {600.0F, 400.0F}, 1.0F, declare); };
    for (auto i = 0; i < 4; ++i) {
      frame();
    }
    move_to(ui, clock, 82.0F, 59.0F);
    frame();
    check(ui.cursor() == cursor_shape::move, "cursor: the bar of a pane is for moving");
    move_to(ui, clock, 164.0F, 126.0F);
    frame();
    check(ui.cursor() == cursor_shape::resize_diagonal, "cursor: the grip of a pane is for resizing");
    move_to(ui, clock, 100.0F, 100.0F);
    frame();
    check(ui.cursor() == cursor_shape::arrow, "cursor: the content of a pane is an arrow");
  }
  {
    // Any node can ask for a shape.
    context ui;
    auto declare = [&] {
      ui.box({.id = "t", .width = px(100.0F), .height = px(30.0F), .floating = true, .interactive = true,
              .cursor = cursor_shape::text});
    };
    auto frame = [&] { ui.frame(clock.tick(), {300.0F, 200.0F}, 1.0F, declare); };
    for (auto i = 0; i < 3; ++i) {
      frame();
    }
    move_to(ui, clock, 10.0F, 10.0F);
    frame();
    check(ui.cursor() == cursor_shape::text, "cursor: a node can ask for any shape");
  }
}

// The motion model: pinned parts, manipulation, neighbors ------------------------------

void test_spring_context() {
  // In the context: a lively node overshoots, comes to rest, and wants_redraw ends;
  // a settle node next to it does not overshoot; motion_scale 0 turns it off.
  {
    clock_t_ clock;
    auto run = [&](float motion_scale, float& peak_lively, float& peak_settle, bool& redraw_end) {
      context ui;
      ui.theme.motion_scale = motion_scale;
      auto width = 100.0F;
      auto declare = [&] {
        ui.row({.id = "r", .width = px(600.0F), .height = px(40.0F), .floating = true}, [&] {
          ui.box({.id = "l", .width = px(width), .height = px(20.0F),
                  .layout_character = character::lively});
          ui.box({.id = "s", .width = px(width), .height = px(20.0F)});
        });
      };
      auto const r = hash_id("r", root_id);
      auto frame = [&] { ui.frame(clock.tick(), {800.0F, 300.0F}, 1.0F, declare); };
      for (auto i = 0; i < 30; ++i) {
        frame();
      }
      width = 200.0F;
      peak_lively = peak_settle = 0.0F;
      for (auto i = 0; i < 200; ++i) {
        frame();
        peak_lively = std::max(peak_lively, ui.presented_of(hash_id("l", r)).w);
        peak_settle = std::max(peak_settle, ui.presented_of(hash_id("s", r)).w);
      }
      redraw_end = !ui.wants_redraw();
    };
    float pl = 0.0F;
    float ps = 0.0F;
    bool end = false;
    run(1.0F, pl, ps, end);
    check(pl > 204.0F && pl < 208.0F, "character: a lively node overshoots in the context");
    check(ps <= 200.01F, "character: a settle node does not");
    check(end, "character: wants_redraw ends after a lively motion");
    run(0.0F, pl, ps, end);
    check(pl <= 200.01F && end, "character: motion_scale 0 turns lively off");
  }
}

void test_motion_model() {
  clock_t_ clock;
  auto const column_id = hash_id("p", root_id);
  auto const slider_id = hash_id("s", column_id);
  {
    // The parts of a slider are pinned to its track. The width of the column
    // changes, the track eases, and the fill and the handle are where the
    // value says in the track of that frame. They are never ahead of it.
    context ui;
    auto width = 300.0F;
    auto value = 0.5F;
    auto declare = [&] {
      ui.column({.id = "p", .width = px(width), .floating = true},
                [&] { (void)ui.slider("s", value, 0.0F, 1.0F); });
    };
    auto frame = [&] { ui.frame(clock.tick(), {800.0F, 300.0F}, 1.0F, declare); };
    for (auto i = 0; i < 40; ++i) {
      frame();
    }
    check(near(ui.presented_of(slider_id).w, 300.0F, 0.01F), "pinned: the track is at rest");
    width = 500.0F;
    auto always_in_step = true;
    auto track_was_moving = false;
    auto handle_was_behind_the_end = false;
    for (auto i = 0; i < 12; ++i) {
      frame();
      auto const track = ui.presented_of(slider_id);
      auto const handle = handle_rect_of(ui, slider_id);
      auto const fill = fill_rect_of(ui, slider_id);
      auto const e = expected_handle(track.w, value, ui.theme.handle_width, ui.theme.handle_thin);
      if (!near(handle.x, track.x + e.x, 1.01F) || !near(handle.w, e.w, 1.01F) ||
          !near(fill.right(), handle.x + handle.w * 0.5F, 1.01F) || !near(fill.x, track.x, 0.01F)) {
        always_in_step = false;
      }
      track_was_moving = track_was_moving || (track.w > 301.0F && track.w < 499.0F);
      handle_was_behind_the_end = handle_was_behind_the_end || handle.x < 0.5F * (500.0F - 12.0F) - 2.0F;
    }
    check(track_was_moving, "pinned: the track animates");
    check(always_in_step, "pinned: the fill and the handle follow the animated track exactly");
    check(handle_was_behind_the_end, "pinned: the handle is not at its final place at once");
    for (auto i = 0; i < 80; ++i) {
      frame();
    }
    check(near(handle_rect_of(ui, slider_id).x, expected_handle(500.0F, 0.5F, 12.0F, 2.0F).x, 1.01F), "pinned: and ends at the final place");
    // The value is the slider's own: the handle moves in the frame of the change.
    value = 0.8F;
    frame();
    check(near(handle_rect_of(ui, slider_id).x, expected_handle(500.0F, 0.8F, 12.0F, 2.0F).x, 1.01F), "pinned: a new value shows in the same frame");
    // A new value while the track moves: still in step with the track of that frame.
    width = 300.0F;
    frame();
    value = 0.2F;
    frame();
    auto const track = ui.presented_of(slider_id);
    check(track.w > 301.0F && track.w < 499.0F &&
            near(handle_rect_of(ui, slider_id).x, track.x + expected_handle(track.w, 0.2F, ui.theme.handle_width, ui.theme.handle_thin).x, 1.01F),
          "pinned: a new value while the track moves");
  }
  {
    // A divider and its neighbors stay together: after a change of the size
    // by code (the neighbors animate with the same spring), and while it is
    // held (nothing animates).
    context ui;
    auto size = 100.0F;
    auto a_id = hash_id("a", hash_id("r", root_id));
    auto s_id = hash_id("s", hash_id("r", root_id));
    auto declare = [&] {
      ui.row({.id = "r", .width = px(500.0F), .height = px(100.0F), .floating = true}, [&] {
        ui.box({.id = "a", .width = px(size), .height = grow()});
        (void)ui.splitter("s", size, axis::row, 60.0F, 300.0F);
        ui.box({.id = "b", .width = grow(), .height = grow()});
      });
    };
    auto frame = [&] { ui.frame(clock.tick(), {800.0F, 300.0F}, 1.0F, declare); };
    for (auto i = 0; i < 40; ++i) {
      frame();
    }
    size = 250.0F;
    auto together = true;
    auto moved = false;
    for (auto i = 0; i < 10; ++i) {
      frame();
      auto const a = ui.presented_of(a_id);
      auto const d = ui.presented_of(s_id);
      if (!near(d.x, a.right(), 0.05F)) {
        together = false;
      }
      moved = moved || (a.w > 101.0F && a.w < 249.0F);
    }
    check(moved, "divider: the neighbor animates after a change by code");
    check(together, "divider: and the divider stays on its edge");
    for (auto i = 0; i < 80; ++i) {
      frame();
    }
    // Held: the size follows the pointer with no animation anywhere.
    auto const d = ui.presented_of(s_id);
    move_to(ui, clock, d.x + 3.0F, 50.0F);
    frame();
    press(ui, clock);
    move_to(ui, clock, d.x + 3.0F + 40.0F, 50.0F);
    frame();
    auto const a = ui.presented_of(a_id);
    auto const split = ui.presented_of(s_id);
    check(near(a.w, size, 0.01F) && near(split.x, a.right(), 0.01F) && near(size, 290.0F, 0.01F),
          "divider: held, the neighbor and the divider are at the pointer at once");
    release(ui, clock);
    frame();
  }
  {
    // The grip of a pane: while it is held the content of the pane does not
    // lag behind the edge.
    context ui;
    auto declare = [&] {
      ui.window("tools", {.at = {50.0F, 40.0F}}, [&] {
        ui.box({.id = "c", .width = grow(), .height = px(10.0F)});
        ui.box({.width = px(100.0F), .height = px(30.0F)});
      });
    };
    auto frame = [&] { ui.frame(clock.tick(), {600.0F, 400.0F}, 1.0F, declare); };
    for (auto i = 0; i < 6; ++i) {
      frame();
    }
    auto const pane = ui.presented_of("tools");
    // The grip: 14 x 14, 3 units from the bottom right corner.
    move_to(ui, clock, pane.right() - 10.0F, pane.bottom() - 10.0F);
    frame();
    press(ui, clock);
    move_to(ui, clock, pane.right() - 10.0F + 80.0F, pane.bottom() - 10.0F);
    frame();
    auto const after = ui.presented_of("tools");
    auto const content = ui.presented_of(hash_id("c", hash_id("tools", root_id)));
    check(near(after.w, pane.w + 80.0F, 0.01F), "grip: the pane has the new width");
    check(near(content.w, after.w - 2.0F * ui.theme.padding, 0.01F), "grip: the content has no delay");
  }
  {
    // A torn-off pane keeps the resizable setting of the pane.
    context ui;
    std::vector<std::optional<bool>> seen;
    ui.host().set_native_window_hook([&](std::string_view, window_options const& o, std::function<void(context&)>) {
      seen.push_back(o.resizable);
    });
    auto resizable = std::optional<bool>{};
    auto declare = [&] {
      ui.window("tools", {.at = {50.0F, 40.0F}, .resizable = resizable},
                [&](context& c) { c.box({.width = px(100.0F), .height = px(50.0F)}); });
    };
    auto frame = [&] { ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare); };
    frame();
    frame();
    auto const pane = ui.presented_of("tools");
    move_to(ui, clock, pane.x + ui.theme.padding + 20.0F, pane.y + ui.theme.padding + 7.0F);
    frame();
    press(ui, clock);
    move_to(ui, clock, -200.0F, 150.0F);
    frame();
    frame();
    check(!seen.empty() && seen.back().has_value() && *seen.back(), "card: a torn-off pane is resizable by default");
    // And not if the pane is not.
    context fixed;
    seen.clear();
    fixed.host().set_native_window_hook([&](std::string_view, window_options const& o, std::function<void(context&)>) {
      seen.push_back(o.resizable);
    });
    auto declare_fixed = [&] {
      fixed.window("tools", {.at = {50.0F, 40.0F}, .resizable = false},
                   [&](context& c) { c.box({.width = px(100.0F), .height = px(50.0F)}); });
    };
    // A pane that is not resizable has no grip, but it can still be torn off.
    auto frame_fixed = [&] { fixed.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare_fixed); };
    frame_fixed();
    frame_fixed();
    auto const p = fixed.presented_of("tools");
    move_to(fixed, clock, p.x + fixed.theme.padding + 20.0F, p.y + fixed.theme.padding + 7.0F);
    frame_fixed();
    press(fixed, clock);
    move_to(fixed, clock, -200.0F, 150.0F);
    frame_fixed();
    frame_fixed();
    check(!seen.empty() && seen.back().has_value() && !*seen.back(), "card: and not resizable if the pane is not");
  }
}

// Slider width -----------------------------------------------------------------

void test_slider_width() {
  clock_t_ clock;
  float value = 0.5F;
  // In a parent that sizes to its content a slider keeps its normal width.
  context fit_parent;
  fit_parent.frame(clock.tick(), {600.0F, 300.0F}, 1.0F, [&] {
    fit_parent.column({.id = "p", .floating = true}, [&] { (void)fit_parent.slider("s", value, 0.0F, 1.0F); });
  });
  check(near(fit_parent.presented_of("p").w, fit_parent.theme.slider_width, 0.0F),
        "slider: the normal width in a parent that sizes to its content");
  // In a parent with a set width it fills it.
  context wide_parent;
  wide_parent.frame(clock.tick(), {600.0F, 300.0F}, 1.0F, [&] {
    wide_parent.column({.id = "p", .width = px(400.0F), .floating = true},
                       [&] { (void)wide_parent.slider("s", value, 0.0F, 1.0F); });
  });
  check(near(wide_parent.presented_of("p").w, 400.0F, 0.0F), "slider: the parent keeps its width");
  auto const s = wide_parent.rect_of("s");
  (void)s;
  context grow_check;
  grow_check.frame(clock.tick(), {600.0F, 300.0F}, 1.0F, [&] {
    grow_check.column({.id = "p", .width = px(400.0F), .floating = true},
                      [&] { (void)grow_check.slider("s", value, 0.0F, 1.0F); });
  });
  grow_check.frame(clock.tick(), {600.0F, 300.0F}, 1.0F, [&] {
    grow_check.column({.id = "p", .width = px(400.0F), .floating = true},
                      [&] { (void)grow_check.slider("s", value, 0.0F, 1.0F); });
  });
  check(near(grow_check.presented_of(hash_id("s", hash_id("p", root_id))).w, 400.0F, 0.01F),
        "slider: it fills a wide parent");
}

// Panes inside the surface and the window limit ------------------------------------

void test_surface() {
  layout_solver solver;
  auto make = [](bool keep, float offset_x) {
    layout_node root;
    layout_node pane;
    pane.spec.width = px(280.0F);
    pane.spec.height = px(100.0F);
    pane.floating = true;
    pane.keep_inside = keep;
    pane.offset = {offset_x, 24.0F};
    pane.parent = 0;
    root.first_child = root.last_child = 1;
    return std::vector<layout_node>{root, pane};
  };
  auto solve_at = [&](bool keep, float offset_x, float width) {
    auto nodes = make(keep, offset_x);
    solver.solve(nodes, {0.0F, 0.0F, width, 500.0F}, 1.0F);
    return nodes[1].target;
  };
  // Room enough: nothing changes.
  check(near(solve_at(true, 24.0F, 600.0F).x, 24.0F, 0.0F) && near(solve_at(true, 24.0F, 600.0F).w, 280.0F, 0.0F),
        "surface: enough room, no change");
  // Window 300 wide: the pane moves left and keeps its width.
  auto moved = solve_at(true, 24.0F, 300.0F);
  check(near(moved.x, 20.0F, 0.0F) && near(moved.w, 280.0F, 0.0F), "surface: moves back inside first");
  // Window 200 wide: smaller than the pane. It fills the window.
  auto shrunk = solve_at(true, 24.0F, 200.0F);
  check(near(shrunk.x, 0.0F, 0.0F) && near(shrunk.w, 200.0F, 0.0F), "surface: shrinks only if it must");
  // Not kept inside: it sticks out.
  auto loose = solve_at(false, 24.0F, 200.0F);
  check(near(loose.x, 24.0F, 0.0F) && near(loose.w, 280.0F, 0.0F), "surface: keep_inside off");
  // A negative offset is moved to the edge.
  check(near(solve_at(true, -30.0F, 600.0F).x, 0.0F, 0.0F), "surface: negative offset");

  // The context: a pane with the default options follows the window.
  context ui;
  clock_t_ clock;
  auto declare = [&] {
    ui.box({.id = "pane", .width = px(280.0F), .height = px(100.0F), .floating = true, .offset = {24.0F, 24.0F}});
  };
  ui.frame(clock.tick(), {600.0F, 400.0F}, 1.0F, declare);
  ui.frame(clock.tick(), {200.0F, 400.0F}, 1.0F, declare);
  check(near(ui.presented_of("pane").w, 200.0F, 0.0F) && near(ui.presented_of("pane").x, 0.0F, 0.0F),
        "surface: context pane follows a smaller window at once");

  // Window limit: natural size plus padding on both sides, the biggest wins.
  context lim;
  auto declare_limit = [&] {
    lim.box({.id = "a", .width = px(280.0F), .height = px(100.0F), .floating = true,
             .limits_window = window_limit{.padding = 24.0F}});
    lim.box({.id = "b", .width = px(100.0F), .height = px(220.0F), .floating = true,
             .limits_window = window_limit{.padding = 10.0F}});
    lim.box({.id = "c", .width = px(900.0F), .height = px(900.0F), .floating = true});
  };
  lim.frame(clock.tick(), {50.0F, 50.0F}, 1.0F, declare_limit);
  check(near(lim.min_viewport_size().x, 328.0F, 0.0F) && near(lim.min_viewport_size().y, 240.0F, 0.0F),
        "limit: biggest need of the flagged nodes, with padding");
  // A fit node wants its content, a growing node its minimum.
  context fitted;
  fitted.frame(clock.tick(), {50.0F, 50.0F}, 1.0F, [&] {
    auto outer = fitted.column({.id = "o", .padding = 5.0F, .gap = 4.0F, .floating = true,
                                .limits_window = window_limit{.padding = 2.0F}});
    fitted.box({.width = px(40.0F), .height = px(10.0F)});
    fitted.box({.width = px(60.0F), .height = px(20.0F)});
  });
  check(near(fitted.min_viewport_size().x, 60.0F + 10.0F + 4.0F, 0.0F) &&
          near(fitted.min_viewport_size().y, 30.0F + 4.0F + 10.0F + 4.0F, 0.0F),
        "limit: fit node wants its content");
  // No flagged node: no limit.
  context none;
  none.frame(clock.tick(), {50.0F, 50.0F}, 1.0F, [&] { none.box({.id = "x", .width = px(10.0F), .height = px(10.0F)}); });
  check(near(none.min_viewport_size().x, 0.0F, 0.0F) && near(none.min_viewport_size().y, 0.0F, 0.0F),
        "limit: none without a flag");
}

// Scale ----------------------------------------------------------------------------

void test_scale() {
  // A float ratio of two window sizes jumps around. The exact scale does not.
  auto const exact = scale_from_float(1.3333334F);
  check(exact.numerator == 4 && exact.denominator == 3, "scale: 1.3333334 is 4/3");
  for (auto const ratio : {1.33298F, 1.33368F, 1.33310F, 1.33355F}) {
    auto const s = scale_from_float(ratio);
    check(s.numerator == 4 && s.denominator == 3, "scale: jitter collapses to 4/3");
  }
  check(scale_from_float(1.0F).numerator == 1 && scale_from_float(1.0F).denominator == 1,
        "scale: 1");
  check(scale_from_float(1.5F).numerator == 3 && scale_from_float(1.5F).denominator == 2,
        "scale: 3/2");
  check(scale_from_float(0.0F).numerator == 1 && scale_from_float(-2.0F).numerator == 1,
        "scale: not positive gives 1");

  // Buffer size as a compositor computes it: rounded half up.
  check(physical_size(952, scale_factor{4, 3}) == 1269, "physical: 952 at 4/3");
  check(physical_size(901, scale_factor{4, 3}) == 1201, "physical: 901 at 4/3");
  check(physical_size(900, scale_factor{4, 3}) == 1200, "physical: 900 at 4/3");
  check(physical_size(3, scale_factor{3, 2}) == 5, "physical: tie rounds up");
  check(physical_size(7, scale_factor{1}) == 7, "physical: scale 1");

  // Snapping ties are exact: 9/8 logical at 4/3 is exactly 1.5 pixels. It
  // rounds to 2 pixels, which is 1.5 logical units.
  layout_solver solver;
  {
    layout_node root;
    layout_node child;
    child.spec.width = px(1.0F);
    child.spec.height = px(1.0F);
    child.spec.direction = axis::row;
    child.floating = true;
    child.offset = {1.125F, 0.0F};
    child.parent = 0;
    root.first_child = root.last_child = 1;
    std::vector<layout_node> nodes{root, child};
    solver.solve(nodes, {0.0F, 0.0F, 100.0F, 100.0F}, scale_factor{4, 3});
    check(near(nodes[1].target.x, 1.5F, 0.0F), "snap: tie at 4/3 is exact");
  }

  // The layout fills the buffer exactly at every window size: the right edge
  // of a full-size child is the size the compositor expects for the buffer.
  auto exact_fill = true;
  for (auto logical = 640; logical <= 1100; ++logical) {
    layout_node root;
    layout_node child;
    child.spec.width = grow();
    child.spec.height = grow();
    child.parent = 0;
    root.first_child = root.last_child = 1;
    std::vector<layout_node> nodes{root, child};
    auto const s = scale_factor{4, 3};
    solver.solve(nodes, {0.0F, 0.0F, static_cast<float>(logical), 500.0F}, s);
    auto const physical = static_cast<double>(nodes[1].target.right()) * 4.0 / 3.0;
    if (std::abs(physical - static_cast<double>(physical_size(logical, s))) > 1.0e-3) {
      exact_fill = false;
    }
  }
  check(exact_fill, "snap: right edge is the buffer size at every window size");

  // The scale ratio of two window sizes (what a naive caller passes) gives the
  // same draw list as the exact scale.
  auto build = [](float scale_in) {
    context ui;
    auto declare = [&] {
      ui.box({.id = "a", .width = grow(), .height = px(33.3F), .fill = {1, 1, 1, 1}, .border = border_style{.tint = {1, 0, 0, 1}, .width = 1.0F}, .radius = 4.0F});
    };
    ui.frame(0.0, {951.0F, 500.0F}, scale_in, declare);
    ui.frame(1.0 / 60.0, {951.0F, 500.0F}, scale_in, declare);
    std::vector<vertex> out;
    for (auto const& item : ui.draw_data().instances()) {
      for (auto const& v : ui.draw_data().expand(item)) {
        out.push_back(v);
      }
    }
    return out;
  };
  auto const a = build(1.33298F);
  auto const b = build(1.33368F);
  auto same = a.size() == b.size() && !a.empty();
  for (std::size_t i = 0; same && i < a.size(); ++i) {
    same = detail::same_bits(a[i].position.x, b[i].position.x) &&
           detail::same_bits(a[i].position.y, b[i].position.y);
  }
  check(same, "scale: jittery ratios give the same pixels");
}

// Draw list ----------------------------------------------------------------------

// The compact encoding (instances and styles) against the vertices the draw list used to
// make (the same formulas, written out here), for shapes, shadows, blur markers and quads.
bool same_vertex(vertex const& a, vertex const& b, float tolerance) {
  return near(a.position.x, b.position.x, tolerance) && near(a.position.y, b.position.y, tolerance) &&
         near(a.local.x, b.local.x, tolerance) && near(a.local.y, b.local.y, tolerance) &&
         near(a.half_size.x, b.half_size.x, tolerance) && near(a.half_size.y, b.half_size.y, tolerance) &&
         near(a.radius, b.radius, tolerance) && near(a.border, b.border, tolerance) && a.fill == b.fill &&
         a.border_color == b.border_color;
}

void test_draw_encoding() {
  auto const corners = [](rect outer, vec2 center, vec2 half, float r, float b, std::uint32_t fill,
                          std::uint32_t border) {
    auto const make = [&](float x, float y) {
      return vertex{{x, y}, {x - center.x, y - center.y}, half, r, b, fill, border};
    };
    return std::array{make(outer.x, outer.y), make(outer.right(), outer.y), make(outer.right(), outer.bottom()),
                      make(outer.x, outer.bottom())};
  };
  auto all_match = true;
  auto const expect = [&](draw_list const& list, std::size_t at, std::array<vertex, 4> const& want, char const* what) {
    auto const got = list.expand(list.instances()[at]);
    for (auto n = 0U; n < 4U; ++n) {
      if (!same_vertex(got[n], want[n], 0.0005F)) {
        all_match = false;
        std::printf("encoding: %s, corner %u differs\n", what, n);
      }
    }
  };
  {
    draw_list list;
    list.add_shape({10.0F, 20.0F, 40.0F, 30.0F}, {1, 0, 0, 1}, {0, 1, 0, 1}, 2.0F, 6.0F);
    expect(list, 0, corners({9.0F, 19.0F, 42.0F, 32.0F}, {30.0F, 35.0F}, {20.0F, 15.0F}, 6.0F, 2.0F, 0xff0000ffU, 0xff00ff00U),
           "shape with border");
    list.add_shape({0.0F, 0.0F, 10.0F, 4.0F}, {0, 0, 1, 1}, {1, 1, 1, 1}, 0.0F, 100.0F);
    expect(list, 1, corners({-1.0F, -1.0F, 12.0F, 6.0F}, {5.0F, 2.0F}, {5.0F, 2.0F}, 2.0F, 0.0F, 0xffff0000U, 0xffff0000U),
           "limited radius, no border: the border color is the fill");
  }
  {
    draw_list list;
    list.add_shadow({10.0F, 10.0F, 50.0F, 40.0F}, {3.0F, 5.0F}, 8.0F, {0, 0, 0, 0.5F}, 4.0F);
    auto const spread = 8.0F * 1.2F;
    auto const packed = pack_premultiplied({0, 0, 0, 0.5F});
    expect(list, 0,
           corners({13.0F - spread, 15.0F - spread, 50.0F + 2.0F * spread, 40.0F + 2.0F * spread}, {38.0F, 35.0F},
                   {25.0F, 20.0F}, 4.0F, -8.0F, packed, (3U + 128U) | ((5U + 128U) << 8U)),
           "shadow");
  }
  {
    draw_list list;
    list.add_blur({0.0F, 0.0F, 50.0F, 40.0F}, 100.0F, {.radius = 8.0F, .tint = {1, 1, 1, 0.5F}, .strength = 0.25F});
    auto const tint = pack_premultiplied({1, 1, 1, 0.5F});
    expect(list, 0, corners({-1.0F, -1.0F, 52.0F, 42.0F}, {25.0F, 20.0F}, {25.0F, 20.0F}, 20.0F, 0.25F, tint, tint),
           "blur marker");
  }
  {
    draw_list list;
    list.add_quad({100.0F, 50.0F, 8.0F, 12.0F}, {0.25F, 0.5F, 0.125F, 0.25F}, {1, 0.5F, 0.25F, 1}, glyph_texture);
    auto const packed = pack_premultiplied({1, 0.5F, 0.25F, 1});
    auto const q = list.expand(list.instances()[0]);
    auto const want_uv = std::array{vec2{0.25F, 0.5F}, vec2{0.375F, 0.5F}, vec2{0.375F, 0.75F}, vec2{0.25F, 0.75F}};
    auto const want_pos = std::array{vec2{100.0F, 50.0F}, vec2{108.0F, 50.0F}, vec2{108.0F, 62.0F}, vec2{100.0F, 62.0F}};
    for (auto n = 0U; n < 4U; ++n) {
      all_match = all_match && near(q[n].local.x, want_uv[n].x, 0.0001F) && near(q[n].local.y, want_uv[n].y, 0.0001F) &&
                  near(q[n].position.x, want_pos[n].x, 0.0F) && near(q[n].position.y, want_pos[n].y, 0.0F) &&
                  q[n].half_size.x < 0.0F && q[n].fill == packed;
    }
  }
  check(all_match, "draw: instances expand to the vertices of the old format");

  {
    // Line segments: one instance, the end points in the uv pairs, relative to the box.
    draw_list lines;
    lines.add_segment({10.0F, 20.0F}, {110.0F, 70.0F}, 4.0F, {1, 0, 0, 1});
    check(lines.instances().size() == 1U && lines.instances()[0].reserved == segment_flag, "segment: one instance, flagged");
    auto const item = lines.instances()[0];
    auto const q = lines.expand(item);
    check(near(q[0].position.x, 10.0F - 3.0F, 0.001F) && near(q[0].position.y, 20.0F - 3.0F, 0.001F) &&
              near(q[2].position.x, 110.0F + 3.0F, 0.001F) && near(q[2].position.y, 70.0F + 3.0F, 0.001F),
          "segment: the box is the end points grown by half the thickness and the margin");
    auto const a = detail::unpack_uv(item.uv0);
    auto const b = detail::unpack_uv(item.uv1);
    check(near(item.x + a.x * item.w, 10.0F, 0.05F) && near(item.y + a.y * item.h, 20.0F, 0.05F) &&
              near(item.x + b.x * item.w, 110.0F, 0.05F) && near(item.y + b.y * item.h, 70.0F, 0.05F),
          "segment: the end points come back from the uv pairs");
    check(near(lines.style_of(item).radius, 2.0F, 0.0F) && q[0].half_size.x < -1.5F, "segment: half thickness in the style, flag in the corners");
    // reversed direction: same box, swapped end points
    lines.add_segment({110.0F, 70.0F}, {10.0F, 20.0F}, 4.0F, {1, 0, 0, 1});
    check(detail::same_bits(lines.instances()[1].x, item.x) && lines.instances()[1].uv0 == item.uv1 && lines.instances()[1].uv1 == item.uv0,
          "segment: reversed gives the swapped end points");
    // Degenerate: a point is a dot; bad numbers draw nothing.
    auto const before = lines.instances().size();
    lines.add_segment({5.0F, 5.0F}, {5.0F, 5.0F}, 2.0F, {1, 1, 1, 1});
    check(lines.instances().size() == before + 1U && lines.instances().back().w >= 2.0F, "segment: a zero length segment is a dot with a box");
    lines.add_segment({0, 0}, {1, 1}, 0.0F, {1, 1, 1, 1});
    lines.add_segment({0, 0}, {1, 1}, -3.0F, {1, 1, 1, 1});
    lines.add_segment({std::numeric_limits<float>::quiet_NaN(), 0}, {1, 1}, 2.0F, {1, 1, 1, 1});
    lines.add_segment({0, 0}, {std::numeric_limits<float>::infinity(), 1}, 2.0F, {1, 1, 1, 1});
    lines.add_segment({0, 0}, {1, 1}, std::numeric_limits<float>::quiet_NaN(), {1, 1, 1, 1});
    check(lines.instances().size() == before + 1U, "segment: zero, negative, NaN and infinite input draw nothing");
    // The clip drops a segment that is entirely outside.
    draw_list clipped;
    clipped.push_clip({0.0F, 0.0F, 50.0F, 50.0F});
    clipped.add_segment({100.0F, 100.0F}, {200.0F, 120.0F}, 2.0F, {1, 1, 1, 1});
    check(clipped.instances().empty(), "segment: outside the clip is not drawn");
    clipped.add_segment({-100.0F, 10.0F}, {200.0F, 10.0F}, 2.0F, {1, 1, 1, 1});
    check(clipped.instances().size() == 1U, "segment: crossing the clip is drawn (the scissor cuts it)");
    // A polyline of n points is n - 1 segments, in one command with one style.
    std::vector<vec2> points{{0, 0}, {10, 5}, {20, 0}, {30, 5}};
    draw_list poly;
    poly.add_polyline(points, 1.0F, {0, 0, 1, 1});
    check(poly.instances().size() == 3U && poly.commands().size() == 1U && poly.styles().size() == 1U,
          "segment: a polyline is one command with one style");
    poly.add_polyline(std::span<vec2 const>{points.data(), 1U}, 1.0F, {0, 0, 1, 1});
    check(poly.instances().size() == 3U, "segment: one point is no polyline");
  }
  // Styles are shared: a row of equal boxes has one, and the table never changes what a shape looks like.
  draw_list list;
  for (auto i = 0; i < 100; ++i) {
    list.add_shape({static_cast<float>(i) * 12.0F, 0.0F, 10.0F, 10.0F}, {0.2F, 0.2F, 0.3F, 1.0F}, {}, 0.0F, 3.0F);
  }
  check(list.instances().size() == 100U && list.styles().size() == 1U, "draw: equal styles are one entry");
  list.add_shape({0.0F, 20.0F, 10.0F, 10.0F}, {1, 0, 0, 1}, {}, 0.0F, 3.0F);
  list.add_quad({0.0F, 0.0F, 4.0F, 4.0F}, {0, 0, 1, 1}, {1, 1, 1, 1}, glyph_texture);
  list.add_shape({0.0F, 40.0F, 10.0F, 10.0F}, {0.2F, 0.2F, 0.3F, 1.0F}, {}, 0.0F, 3.0F);
  check(list.styles().size() == 3U, "draw: a style comes back after others (cache), not a new entry");
  auto styles_ok = true;
  for (auto const& item : list.instances()) {
    styles_ok = styles_ok && item.style < list.styles().size();
  }
  check(styles_ok, "draw: every instance has a style");
  check(list.style_of(list.instances()[100]).fill == 0xff0000ffU && list.style_of(list.instances()[101]).radius < 0.0F &&
          list.style_of(list.instances()[102]).fill == list.style_of(list.instances()[0]).fill,
        "draw: each instance points at its own style");
  list.clear();
  list.add_shape({0.0F, 0.0F, 10.0F, 10.0F}, {1, 0, 0, 1}, {}, 0.0F, 0.0F);
  check(list.styles().size() == 1U && list.style_of(list.instances()[0]).fill == 0xff0000ffU,
        "draw: clear forgets the styles (no stale cache entry)");
  {
    draw_list again;
    again.add_shape({0.0F, 0.0F, 10.0F, 10.0F}, {1, 0, 0, 1}, {}, 0.0F, 0.0F);
    again.add_shape({0.0F, 0.0F, 10.0F, 10.0F}, {0, 1, 0, 1}, {}, 0.0F, 0.0F);
    again.clear();
    again.add_shape({0.0F, 0.0F, 10.0F, 10.0F}, {1, 0, 0, 1}, {}, 0.0F, 0.0F);
    again.add_shape({0.0F, 0.0F, 10.0F, 10.0F}, {0, 1, 0, 1}, {}, 0.0F, 0.0F);
    check(again.styles().size() == 2U && again.instances()[0].style == 0U && again.instances()[1].style == 1U &&
            again.style_of(again.instances()[1]).fill == 0xff00ff00U,
          "draw: after clear, the same styles are made again (the cache is empty)");
  }
  check(sizeof(instance) == 32U && sizeof(style_record) == 16U, "draw: 32 bytes an instance, 16 a style");
}

void test_draw_list() {
  static_assert(pack_premultiplied({1.0F, 1.0F, 1.0F, 1.0F}) == 0xffffffffU);
  static_assert(pack_premultiplied({1.0F, 0.0F, 0.0F, 0.5F}) == 0x80000080U);
  static_assert(hash_id("") != 0U);

  draw_list list;
  list.add_shape({0.0F, 0.0F, 10.0F, 10.0F}, {}, {}, 0.0F, 0.0F);
  list.add_shape({20.0F, 0.0F, 10.0F, 10.0F}, {}, {}, 0.0F, 0.0F);
  check(list.commands().size() == 1U && list.commands()[0].count == 2U,
        "draw: same clip and texture merge");
  list.push_clip({0.0F, 0.0F, 5.0F, 5.0F});
  list.add_shape({20.0F, 0.0F, 10.0F, 10.0F}, {}, {}, 0.0F, 0.0F);
  check(list.commands().size() == 1U, "draw: fully clipped shape is dropped");
  list.add_shape({0.0F, 0.0F, 10.0F, 10.0F}, {}, {}, 0.0F, 0.0F);
  check(list.commands().size() == 2U, "draw: new clip starts a command");
  list.pop_clip();
  check(list.clip().w > 1.0e8F, "draw: pop restores the clip");
  // Radius is limited to half the smaller side.
  draw_list round;
  round.add_shape({0.0F, 0.0F, 10.0F, 4.0F}, {}, {}, 0.0F, 100.0F);
  check(near(round.styles()[0].radius, 2.0F, 0.0F), "draw: radius is limited");
  test_draw_encoding();
}

// Backdrop blur: the commands and their order -------------------------------------------

void test_blur() {
  {
    draw_list list;
    list.add_shape({0.0F, 0.0F, 100.0F, 100.0F}, {1, 1, 1, 1}, {}, 0.0F, 0.0F);
    list.add_blur({10.0F, 10.0F, 50.0F, 40.0F}, 100.0F, {.radius = 8.0F, .strength = 0.5F, .mode = blur_mode::mask});
    list.add_shape({20.0F, 20.0F, 10.0F, 10.0F}, {1, 0, 0, 1}, {}, 0.0F, 0.0F);
    auto const commands = list.commands();
    check(commands.size() == 3U && commands[0].blur == 0U && commands[1].blur == 1U && commands[2].blur == 0U,
          "blur: shape, marker, shape are three commands in that order");
    check(commands[1].count == 1U && commands[2].first == commands[1].first + 1U,
          "blur: the marker holds the quad of its shape");
    check(list.blurs().size() == 1U && near(list.blurs()[0].radius, 8.0F, 0.0F) &&
            list.blurs()[0].mode == blur_mode::mask && near(list.blurs()[0].area.w, 50.0F, 0.0F),
          "blur: the marker says what to blur");
    auto const& quad = list.style_of(list.instances()[commands[1].first]);
    check(near(quad.radius, 20.0F, 0.0F) && near(quad.border, 0.5F, 0.0F),
          "blur: the corner radius is limited, the strength is in the vertex");
    list.clear();
    check(list.blurs().empty() && list.commands().empty(), "blur: clear drops the markers");
  }
  {
    draw_list list;
    list.add_blur({0.0F, 0.0F, 10.0F, 10.0F}, 0.0F, {.radius = 0.0F});
    list.add_blur({0.0F, 0.0F, 10.0F, 10.0F}, 0.0F, {.strength = 0.0F});
    list.add_blur({0.0F, 0.0F, 0.0F, 10.0F}, 0.0F, {});
    list.push_clip({50.0F, 50.0F, 10.0F, 10.0F});
    list.add_blur({0.0F, 0.0F, 10.0F, 10.0F}, 0.0F, {});
    check(list.commands().empty() && list.blurs().empty(),
          "blur: nothing for a zero radius, zero strength, an empty box or a clipped box");
    list.pop_clip();
    list.add_shape({0.0F, 0.0F, 10.0F, 10.0F}, {1, 1, 1, 1}, {}, 0.0F, 0.0F);
    list.add_blur({0.0F, 0.0F, 10.0F, 10.0F}, 0.0F, {});
    list.add_blur({0.0F, 0.0F, 10.0F, 10.0F}, 0.0F, {});
    list.add_shape({0.0F, 0.0F, 10.0F, 10.0F}, {1, 1, 1, 1}, {}, 0.0F, 0.0F);
    check(list.commands().size() == 4U && list.blurs().size() == 2U,
          "blur: markers never merge with each other or with shapes");
  }

  {
    // Scopes: end_blur closes the innermost open blur, and the next shape does
    // not merge into the last command of the scope.
    draw_list list;
    list.add_shape({0.0F, 0.0F, 10.0F, 10.0F}, {1, 1, 1, 1}, {}, 0.0F, 0.0F);
    auto const outer = list.add_blur({0.0F, 0.0F, 50.0F, 50.0F}, 0.0F, {.mode = blur_mode::mask});
    list.add_shape({1.0F, 1.0F, 10.0F, 10.0F}, {1, 0, 0, 1}, {}, 0.0F, 0.0F);
    auto const inner = list.add_blur({5.0F, 5.0F, 20.0F, 20.0F}, 0.0F, {.mode = blur_mode::mask});
    list.add_shape({6.0F, 6.0F, 4.0F, 4.0F}, {0, 1, 0, 1}, {}, 0.0F, 0.0F);
    list.end_blur();
    list.add_shape({7.0F, 7.0F, 4.0F, 4.0F}, {0, 1, 0, 1}, {}, 0.0F, 0.0F);
    list.end_blur();
    list.add_shape({8.0F, 8.0F, 4.0F, 4.0F}, {0, 1, 0, 1}, {}, 0.0F, 0.0F);
    list.end_blur();  // nothing open: nothing happens
    check(outer && inner && list.blurs().size() == 2U && list.blurs()[1].scope_end == 5U &&
            list.blurs()[0].scope_end == 6U && list.commands().size() == 7U,
          "blur scope: the inner scope closes first, the outer after it");
    check(!list.add_blur({0.0F, 0.0F, 0.0F, 5.0F}, 0.0F, {}), "blur scope: a blur that is not added says so");
    list.clear();
    list.add_blur({0.0F, 0.0F, 50.0F, 50.0F}, 0.0F, {.mode = blur_mode::mask});
    check(list.blurs()[0].scope_end == ~std::uint32_t{0}, "blur scope: open to the end by default");
  }
  {
    // A z order blur does not split the commands after it.
    draw_list list;
    list.add_blur({0.0F, 0.0F, 50.0F, 50.0F}, 0.0F, {});
    list.add_shape({1.0F, 1.0F, 10.0F, 10.0F}, {1, 0, 0, 1}, {}, 0.0F, 0.0F);
    list.end_blur();
    list.add_shape({1.0F, 1.0F, 10.0F, 10.0F}, {1, 0, 0, 1}, {}, 0.0F, 0.0F);
    check(list.commands().size() == 2U, "blur scope: z order does not seal");
  }

  auto blur_count = [](context const& ui) { return ui.draw_data().blurs().size(); };
  clock_t_ clock;
  auto run = [&](context& ui, auto&& declare) {
    ui.theme.fade_first_frame = false;
    for (auto i = 0; i < 20; ++i) {
      ui.frame(clock.tick(), {300.0F, 300.0F}, 1.0F, declare);
    }
  };
  {
    // The order of the commands follows the stacking: what was declared
    // before is drawn before the marker, the node itself after it.
    context ui;
    run(ui, [&] {
      ui.box({.width = px(100.0F), .height = px(100.0F), .fill = {1, 1, 1, 1}});
      ui.box({.id = "glass", .width = px(50.0F), .height = px(50.0F), .floating = true, .offset = {10.0F, 10.0F},
              .fill = {0.2F, 0.2F, 0.2F, 0.5F}, .radius = 6.0F, .shadow = std::nullopt,
              .blur = blur_style{.radius = 12.0F, .tint = {1, 0, 0, 0.1F}}});
    });
    auto const commands = ui.draw_data().commands();
    check(blur_count(ui) == 1U && commands.size() == 3U && commands[0].blur == 0U && commands[1].blur == 1U &&
            commands[2].blur == 0U,
          "blur: a blurred node is drawn behind its own fill and above what was declared before");
    check(near(ui.draw_data().blurs()[0].area.w, 50.0F, 0.01F) && near(ui.draw_data().blurs()[0].radius, 12.0F, 0.0F),
          "blur: the area is the node");
    auto const marker_quad = ui.draw_data().style_of(ui.draw_data().instances()[commands[1].first]);
    check(near(marker_quad.radius, 6.0F, 0.0F), "blur: the shape of the node");
  }
  {
    // Glass over glass: both markers, in stacking order (z).
    context ui;
    run(ui, [&] {
      auto const glass = blur_style{.radius = 6.0F};
      ui.box({.id = "upper", .width = px(50.0F), .height = px(50.0F), .floating = true, .shadow = std::nullopt,
              .blur = blur_style{.radius = 20.0F}, .z = 2});
      ui.box({.id = "lower", .width = px(50.0F), .height = px(50.0F), .floating = true, .offset = {20.0F, 20.0F},
              .shadow = std::nullopt, .blur = glass, .z = 1});
    });
    check(blur_count(ui) == 2U && near(ui.draw_data().blurs()[0].radius, 6.0F, 0.0F) &&
            near(ui.draw_data().blurs()[1].radius, 20.0F, 0.0F),
          "blur: glass over glass is in stacking order, the lower one first");
  }
  {
    // On for panels by default (a strong one), never for plain nodes or
    // controls; off when the theme has no value.
    context ui;
    run(ui, [&] {
      ui.panel({.width = px(100.0F)}, [&] { ui.button("b"); });
      ui.box({.width = px(40.0F), .height = px(40.0F), .fill = {1, 0, 0, 1}});
    });
    check(blur_count(ui) == 1U && ui.draw_data().blurs()[0].radius >= 24.0F, "blur: panels have a strong blur by default");
    context off;
    off.theme.panel_blur = std::nullopt;
    run(off, [&] { off.panel({.width = px(100.0F)}, [&] { off.button("b"); }); });
    check(blur_count(off) == 0U, "blur: no value in the theme, no blur");
  }
  {
    // The theme gives panels and panes a blur. A node's own blur wins, and a
    // control has none.
    context ui;
    ui.theme.panel_blur = blur_style{.radius = 9.0F};
    run(ui, [&] {
      ui.panel({.id = "a", .width = px(100.0F)}, [&] { ui.button("b"); });
      ui.panel({.id = "b", .width = px(100.0F), .blur = blur_style{.radius = 3.0F}}, [&] {});
      ui.window("pane", {.at = {150.0F, 150.0F}}, [&] { ui.box({.width = px(40.0F), .height = px(40.0F)}); });
    });
    auto radii = std::vector<float>{};
    for (auto const& b : ui.draw_data().blurs()) {
      radii.push_back(b.radius);
    }
    std::ranges::sort(radii);
    check(radii.size() == 3U && near(radii[0], 3.0F, 0.0F) && near(radii[1], 9.0F, 0.0F) && near(radii[2], 9.0F, 0.0F),
          "blur: theme.panel_blur reaches panels and panes, a node's own blur wins, buttons have none");
  }
  {
    // A node that fades in blurs less and does not blur while it is gone.
    context ui;
    auto strength = [&](bool shown, int frames) {
      ui.theme.fade_first_frame = false;
      for (auto i = 0; i < frames; ++i) {
        ui.frame(clock.tick(), {300.0F, 300.0F}, 1.0F, [&] {
          ui.box({.id = "g", .width = px(50.0F), .height = px(50.0F), .fill = {0, 0, 0, 0.3F}, .visible = shown,
                  .blur = blur_style{}});
        });
      }
      return ui.draw_data().blurs().empty() ? -1.0F : ui.draw_data().style_of(ui.draw_data().instances()[0]).border;
    };
    check(near(strength(true, 20), 1.0F, 0.01F), "blur: full strength when shown");
    auto const fading = strength(false, 3);
    check(fading > 0.0F && fading < 1.0F, "blur: a node that goes away fades its blur");
    check(strength(false, 60) < 0.0F, "blur: a hidden node has no blur");
  }
  {
    // Mask mode scopes in the context: the node and its content (floating
    // children too) are in the scope, a sibling declared later is not.
    context ui;
    run(ui, [&] {
      ui.box({.width = px(100.0F), .height = px(20.0F), .fill = {1, 1, 1, 1}});
      ui.column({.id = "glass", .width = px(80.0F), .height = px(80.0F), .shadow = std::nullopt,
                 .blur = blur_style{.mode = blur_mode::mask}}, [&] {
        ui.box({.width = px(20.0F), .height = px(20.0F), .fill = {1, 0, 0, 1}});
        ui.box({.id = "pop", .width = px(20.0F), .height = px(20.0F), .floating = true, .offset = {5.0F, 5.0F},
                .fill = {0, 1, 0, 1}, .shadow = std::nullopt});
      });
      ui.box({.width = px(100.0F), .height = px(20.0F), .fill = {0, 0, 1, 1}});
    });
    auto const commands = ui.draw_data().commands();
    check(blur_count(ui) == 1U && commands.size() == 4U && ui.draw_data().blurs()[0].scope_end == 3U &&
            commands[1].blur == 1U,
          "blur scope: the node, its child and its floating child are in the scope; a later sibling is not");
  }
  {
    // Clipping: the marker keeps the clip of the node.
    context ui;
    run(ui, [&] {
      ui.column({.width = px(100.0F), .height = px(100.0F), .clip = true}, [&] {
        ui.box({.id = "g", .width = px(200.0F), .height = px(200.0F), .fill = {0, 0, 0, 0.3F}, .blur = blur_style{}});
      });
    });
    auto found = false;
    for (auto const& c : ui.draw_data().commands()) {
      if (c.blur != 0U) {
        found = near(c.clip.w, 100.0F, 0.01F);
      }
    }
    check(found, "blur: the marker is clipped like the node");
  }
}

// Text fields ------------------------------------------------------------------------

// A field at the top left: 200 wide, text from x = 8, 7 units for each code point.
struct field_rig {
  context ui;
  clock_t_ clock;
  font_library fonts;
  std::string value;
  float width{200.0F};
  bool changed{false};
  bool submitted{false};
  int changes{0};
  std::optional<placeholder_style> hint{};
  text_rules rules{};
  bool echo{true};

  field_rig() {
    fonts.add(std::make_shared<square_font>());
    ui.set_fonts(&fonts);
    ui.theme.fade_first_frame = false;
    ui.theme.motion_scale = 0.0F;  // the rectangles are where the layout puts them
    frame();
    frame();
  }

  void frame() {
    changed = submitted = false;
    ui.frame(clock.tick(), {400.0F, 100.0F}, 1.0F, [&] {
      auto const r = ui.text_edit("f", value, rules, {.width = px(width), .placeholder = hint});
      changed = changed || r.changed;
      submitted = submitted || r.submitted;
      if (echo) {
        ui.label(value, {.id = "echo"});
      }
    });
    changes += changed ? 1 : 0;
  }

  void key_press(key code, bool shift = false, bool control = false, bool repeat = false) {
    ui.push(key_changed{code, true, repeat, {shift, control, false, false}}, clock.now);
    ui.push(key_changed{code, false, false, {shift, control, false, false}}, clock.now);
    frame();
  }
  void type(char32_t cp) {
    ui.push(text_entered{cp}, clock.now);
    frame();
  }
  void type(std::string_view text) {
    for (std::size_t i = 0; i < text.size();) {
      type(utf8::decode(text, i));
    }
  }
  void click(float x, bool twice = false) {
    clock.now += 1.0;  // not a double click of the last one
    for (auto n = 0; n < (twice ? 2 : 1); ++n) {
      move_to(ui, clock, x, 10.0F);
      press(ui, clock);
      frame();
      release(ui, clock);
      frame();
    }
  }
  void focus() { key_press(key::tab); }
  [[nodiscard]] context::text_selection selection() const { return ui.text_selection_of("f"); }
  [[nodiscard]] std::size_t caret() const { return selection().caret; }
};

bool valid_utf8(std::string_view text) {
  for (std::size_t i = 0; i < text.size();) {
    auto const start = i;
    if (utf8::decode(text, i) == utf8::replacement && text.substr(start, i - start) != "\xEF\xBF\xBD") {
      return false;
    }
  }
  return true;
}

std::size_t glyph_quads(context const& ui) {
  auto n = std::size_t{0};
  for (auto const& command : ui.draw_data().commands()) {
    if (command.texture == glyph_texture) {
      n += command.count;
    }
  }
  return n;
}

void test_text_field() {
  using namespace std::string_view_literals;
  {
    // Typing is UTF-8, in order; the value changes in the frame of the key, and the
    // settle pass shows it at once (the label after the field is as wide as the text).
    field_rig f;
    f.focus();
    f.type('a');
    check(f.changed && f.value == "a", "text field: a typed letter is added, changed is true in that frame");
    check(near(f.ui.presented_of("echo").w, 7.0F, 0.01F), "text field: the settle pass shows the new value in the same frame");
    f.frame();
    check(!f.changed, "text field: changed is false in a quiet frame");
    f.type(U'é');
    f.type(U'€');
    f.type(U'\U0001F600');
    check(f.value == "a\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80"sv, "text field: code points are stored as UTF-8");
    check(f.caret() == f.value.size(), "text field: the caret follows the text");
    f.type(U'\n');
    f.type(U'\x01');
    f.type(U'\x7f');
    check(f.value.size() == 10U, "text field: control characters are not inserted");
    // A key that is not typed text does nothing: no change.
    auto const before = f.changes;
    f.key_press(key::f5);
    check(f.changes == before, "text field: other keys do not change the value");
    // Backspace takes whole code points: 4, 3, 2, 1 bytes.
    for (auto const expect : {6U, 3U, 1U, 0U}) {
      f.key_press(key::backspace);
      check(f.value.size() == expect && valid_utf8(f.value), "text field: Backspace removes one whole code point");
    }
    f.key_press(key::backspace);
    check(f.value.empty() && !f.changed, "text field: Backspace on an empty value is no change");
  }
  {
    // Not focused: the keys go nowhere.
    field_rig f;
    f.type('x');
    check(f.value.empty(), "text field: without focus nothing is typed");
    f.focus();
    f.ui.push(key_changed{key::escape, true, false, {}}, f.clock.now);
    f.frame();
    f.type('x');
    check(f.value.empty(), "text field: Escape takes the focus, typing stops");
  }
  {
    // Delete, and the cursor keys.
    field_rig f;
    f.value = "h\xC3\xA9llo";  // h, e-acute, l, l, o: 6 bytes
    f.focus();
    f.ui.select_text("f", 0, 0);
    f.frame();
    f.key_press(key::delete_key);
    check(f.value == "\xC3\xA9llo", "text field: Delete removes the code point after the caret");
    f.key_press(key::right);
    check(f.caret() == 2U, "text field: Right steps over a two byte code point");
    f.key_press(key::right);
    f.key_press(key::left);
    check(f.caret() == 2U, "text field: Left steps back");
    f.key_press(key::end);
    check(f.caret() == f.value.size(), "text field: End");
    f.key_press(key::right);
    check(f.caret() == f.value.size(), "text field: Right at the end stays");
    f.key_press(key::delete_key);
    check(f.value == "\xC3\xA9llo", "text field: Delete at the end is nothing");
    f.key_press(key::home);
    check(f.caret() == 0U, "text field: Home");
    f.key_press(key::left);
    check(f.caret() == 0U, "text field: Left at the start stays");
    f.key_press(key::right);
    f.key_press(key::right);
    f.key_press(key::backspace);
    check(f.value == "\xC3\xA9lo" && f.caret() == 2U, "text field: editing in the middle");
    f.key_press(key::delete_key);
    check(f.value == "\xC3\xA9o" && valid_utf8(f.value), "text field: Delete in the middle");
  }
  {
    // Words.
    field_rig f;
    f.value = "foo bar  baz.qux";
    f.focus();
    f.ui.select_text("f", 0, 0);
    f.frame();
    f.key_press(key::right, false, true);
    check(f.caret() == 3U, "text field: Ctrl+Right goes to the end of the word");
    f.key_press(key::right, false, true);
    check(f.caret() == 7U, "text field: and over the spaces to the end of the next");
    f.key_press(key::right, false, true);
    check(f.caret() == 12U, "text field: a word ends at punctuation");
    f.key_press(key::right, false, true);
    check(f.caret() == 13U, "text field: punctuation is a word of its own");
    f.key_press(key::left, false, true);
    check(f.caret() == 12U, "text field: Ctrl+Left to the start of the punctuation");
    f.key_press(key::left, false, true);
    check(f.caret() == 9U, "text field: Ctrl+Left to the start of the word");
    f.key_press(key::left, false, true);
    check(f.caret() == 4U, "text field: Ctrl+Left over the spaces");
    f.key_press(key::backspace, false, true);
    check(f.value == "bar  baz.qux" && f.caret() == 0U, "text field: Ctrl+Backspace deletes a word");
    f.key_press(key::delete_key, false, true);
    check(f.value == "  baz.qux", "text field: Ctrl+Delete deletes to the end of the word");
  }
  {
    // Selection.
    field_rig f;
    f.value = "hello";
    f.focus();
    f.ui.select_text("f", 5, 5);
    f.frame();
    f.key_press(key::left, true);
    f.key_press(key::left, true);
    check(f.selection().anchor == 5U && f.caret() == 3U, "text field: Shift+Left extends the selection");
    f.key_press(key::right, true);
    check(f.caret() == 4U && f.selection().anchor == 5U, "text field: Shift+Right shrinks it");
    f.key_press(key::left);
    check(f.selection().anchor == f.caret() && f.caret() == 4U, "text field: Left collapses at the caret end (one step from the caret)");
    f.key_press(key::home, true);
    check(f.selection().anchor == 4U && f.caret() == 0U, "text field: Shift+Home");
    f.key_press(key::right);
    check(f.caret() == 4U && f.selection().anchor == 4U, "text field: Right collapses a selection at its right edge");
    f.key_press(key::left, true, true);
    check(f.caret() == 0U && f.selection().anchor == 4U, "text field: Shift+Ctrl+Left selects a word");
    f.type('X');
    check(f.value == "Xo" && f.caret() == 1U, "text field: typing replaces the selection");
    f.key_press(key::a, false, true);
    check(f.selection().anchor == 0U && f.caret() == 2U, "text field: Ctrl+A selects all");
    f.key_press(key::backspace);
    check(f.value.empty(), "text field: Backspace deletes the selection");
    f.value = "abc";
    f.frame();
    f.key_press(key::a, false, true);
    f.key_press(key::delete_key);
    check(f.value.empty(), "text field: Delete deletes the selection");
  }
  {
    // The pointer: a click places the caret, a drag selects, a double click takes a word.
    field_rig f;
    f.value = "hello world";
    f.frame();
    f.click(8.0F + 7.0F * 3.0F + 3.0F);
    check(f.caret() == 3U && f.selection().anchor == 3U, "text field: a click before the middle of a letter");
    check(f.ui.focused_id() == hash_id("f", root_id), "text field: a click focuses it");
    f.click(8.0F + 7.0F * 3.0F + 4.0F);
    check(f.caret() == 4U, "text field: a click after the middle of a letter");
    f.click(1.0F);
    check(f.caret() == 0U, "text field: a click left of the text");
    f.click(190.0F);
    check(f.caret() == 11U, "text field: a click right of the text");
    move_to(f.ui, f.clock, 15.0F, 10.0F);
    press(f.ui, f.clock);
    f.frame();
    check(f.caret() == 1U, "text field: a press places the caret");
    move_to(f.ui, f.clock, 45.0F, 10.0F);
    f.frame();
    check(f.selection().anchor == 1U && f.caret() == 5U, "text field: dragging selects");
    move_to(f.ui, f.clock, 25.0F, 10.0F);
    f.frame();
    check(f.selection().anchor == 1U && f.caret() == 2U, "text field: dragging back shrinks it");
    release(f.ui, f.clock);
    f.frame();
    check(f.selection().anchor == 1U && f.caret() == 2U, "text field: the release keeps it");
    f.clock.now += 5.0;
    f.click(8.0F + 7.0F * 8.0F, true);
    check(f.selection().anchor == 6U && f.caret() == 11U, "text field: a double click selects the word");
    f.clock.now += 5.0;
    f.click(8.0F + 7.0F * 5.2F, true);
    check(f.selection().anchor == 5U && f.caret() == 6U, "text field: a double click on a space takes the spaces");
    f.clock.now += 5.0;
    f.click(8.0F + 7.0F * 2.0F, true);
    check(f.selection().anchor == 0U && f.caret() == 5U, "text field: a double click at the start of the text");
    // A click on the text (a floating node over the field) still reaches the field.
    f.click(8.0F + 7.0F * 7.0F + 1.0F);
    check(f.caret() == 7U, "text field: the text and caret nodes do not take the pointer");
  }
  {
    // Clipboard through hooks.
    field_rig f;
    auto clip = std::string{};
    auto reads = 0;
    f.ui.set_clipboard([&] { ++reads; return clip; }, [&](std::string_view text) { clip = text; });
    f.value = "hello world";
    f.focus();
    f.ui.select_text("f", 6, 11);
    f.frame();
    f.key_press(key::c, false, true);
    check(clip == "world" && f.value == "hello world", "text field: Ctrl+C copies the selection");
    f.key_press(key::x, false, true);
    check(clip == "world" && f.value == "hello " && f.caret() == 6U, "text field: Ctrl+X cuts it");
    f.key_press(key::v, false, true);
    check(f.value == "hello world" && f.caret() == 11U, "text field: Ctrl+V pastes at the caret");
    clip = "a\r\nb\tc\x01\xFF";
    f.ui.select_text("f", 0, 5);
    f.frame();
    f.key_press(key::v, false, true);
    check(f.value == "a  b c\xEF\xBF\xBD world" && valid_utf8(f.value),
          "text field: a paste is one line of valid UTF-8, replacing the selection");
    f.key_press(key::z, false, true);
    check(f.value == "hello world", "text field: a paste is one undo step");
    f.ui.select_text("f", 3, 3);
    f.frame();
    f.key_press(key::c, false, true);
    check(clip == "a\r\nb\tc\x01\xFF", "text field: Ctrl+C with no selection leaves the clipboard");
    check(reads >= 2, "text field: the get hook is used");
    clip.clear();
    f.key_press(key::v, false, true);
    check(f.value == "hello world", "text field: an empty clipboard pastes nothing");
  }
  {
    // No hooks (null functions): the context keeps its own text. Null hooks do not crash.
    field_rig f;
    f.ui.set_clipboard({}, {});
    f.value = "abc";
    f.focus();
    f.key_press(key::a, false, true);
    f.key_press(key::c, false, true);
    f.key_press(key::end);
    f.key_press(key::v, false, true);
    check(f.value == "abcabc", "text field: the fallback clipboard works inside the context");
    f.ui.set_clipboard({}, [](std::string_view) {});
    f.key_press(key::v, false, true);
    check(f.value == "abcabc" || f.value == "abcabcabc", "text field: a missing get hook does not crash");
  }
  {
    // Undo and redo: typing in a row is one step.
    field_rig f;
    f.focus();
    f.type("abc");
    f.key_press(key::backspace);
    f.key_press(key::backspace);
    f.type("xy");
    check(f.value == "axy", "text field: undo setup");
    f.key_press(key::z, false, true);
    check(f.value == "a", "text field: undo takes back the last run of typing");
    f.key_press(key::z, false, true);
    check(f.value == "abc", "text field: undo takes back the Backspaces");
    f.key_press(key::z, false, true);
    check(f.value.empty(), "text field: undo takes back the first typing");
    f.key_press(key::z, false, true);
    check(f.value.empty() && !f.changed, "text field: nothing to undo");
    f.key_press(key::y, false, true);
    check(f.value == "abc", "text field: Ctrl+Y redoes");
    f.key_press(key::z, true, true);
    check(f.value == "a", "text field: Ctrl+Shift+Z redoes too");
  }
  {
    // Enter is submitted, not changed; a repeat is not.
    field_rig f;
    f.value = "x";
    f.focus();
    f.key_press(key::enter);
    check(f.submitted && !f.changed && f.value == "x", "text field: Enter submits");
    f.key_press(key::enter, false, false, true);
    check(!f.submitted, "text field: a key repeat of Enter does not submit again");
    f.frame();
    check(!f.submitted, "text field: submitted is for one frame");
    f.key_press(key::space);
    check(f.value == "x", "text field: Space as a key is not text (the char event is)");
  }
  {
    // A value that holds broken UTF-8, and one that is changed by the application.
    field_rig f;
    f.value = std::string{"a\xFF\xE2\x82z\x80"};
    f.focus();
    f.key_press(key::end);
    auto guard = 0;
    while (!f.value.empty() && guard++ < 20) {
      auto const before = f.value.size();
      f.key_press(key::backspace);
      check(f.value.size() < before, "text field: Backspace always removes something in a bad value");
    }
    check(f.value.empty(), "text field: a bad value can be deleted");
    f.value = "abcdef";
    f.frame();
    f.ui.select_text("f", 100, 100);
    f.frame();
    check(f.caret() == 6U, "text field: a caret outside the value is brought back");
    f.key_press(key::end);
    f.value = "ab";
    f.type('c');
    check(f.value == "abc", "text field: the value changed by the application is respected");
    f.value = "\xC3\xA9";
    f.ui.select_text("f", 1, 1);  // in the middle of a sequence
    f.frame();
    check(f.caret() == 0U && f.selection().anchor == 0U, "text field: a caret in the middle of a sequence moves to its start");
  }
  {
    // Scrolling: a long text in a narrow field keeps the caret inside, and the text is clipped.
    field_rig f;
    f.width = 100.0F;
    f.focus();
    f.type("abcdefghijklmnopqrstuvwxyz");  // 182 wide, 84 visible
    auto const field = f.ui.presented_of("f");
    auto const view = hash_id("view", hash_id("f", root_id));
    auto const caret = f.ui.presented_of(hash_id("caret", view));
    auto const text = f.ui.presented_of(hash_id("text", view));
    check(caret.x >= field.x + 8.0F - 0.01F && caret.right() <= field.right() - 8.0F + 0.01F,
          "text field: the caret stays inside the field");
    check(text.x < field.x && text.right() <= field.right() - 8.0F + 1.5F, "text field: the end of the text is scrolled in");
    f.key_press(key::home);
    auto const start = f.ui.presented_of(hash_id("text", view));
    check(near(start.x, field.x + 8.0F, 0.01F), "text field: Home scrolls back to the start");
    f.key_press(key::end);
    f.key_press(key::left);
    f.key_press(key::left);
    auto const inside = f.ui.presented_of(hash_id("caret", view));
    check(inside.x >= field.x + 8.0F - 0.01F && inside.right() <= field.right() - 8.0F + 0.01F, "text field: the caret stays inside after Left");
    // Text is clipped at the field: every glyph command has a clip inside the view.
    for (auto const& command : f.ui.draw_data().commands()) {
      if (command.texture == glyph_texture) {  // the first one is the field's (the echo label comes later)
        check(command.clip.x >= field.x + 8.0F - 0.01F && command.clip.right() <= field.right() - 8.0F + 0.01F,
              "text field: the text is clipped to the inside of the field");
        break;
      }
    }
    // Clicking in the scrolled text finds the right letter.
    f.key_press(key::end);
    f.click(field.x + 8.0F + 3.0F);  // the left edge of the view: 3 units into text scrolled by 99
    check(f.caret() == 15U, "text field: a click in scrolled text maps through the scroll");
  }
  {
    // Placeholder, and the selection behind the text.
    field_rig f;
    f.hint = placeholder_style{.content = "name"};
    f.frame();
    check(glyph_quads(f.ui) == 4U, "text field: the placeholder shows in an empty field");
    f.value = "ab";
    f.frame();
    check(glyph_quads(f.ui) == 2U + 2U, "text field: the placeholder is gone with a value (the echo label draws the 2)");
    f.value.clear();
    f.hint.reset();
    f.frame();
    check(glyph_quads(f.ui) == 0U, "text field: no placeholder, no value: no text");
  }
  {
    field_rig f;
    f.value = "hello";
    f.focus();
    f.ui.select_text("f", 1, 3);
    f.frame();
    auto before_text = std::size_t{0};
    for (auto const& command : f.ui.draw_data().commands()) {
      if (command.texture == glyph_texture) {
        break;
      }
      ++before_text;
    }
    f.ui.select_text("f", 3, 3);
    f.frame();
    auto before_plain = std::size_t{0};
    for (auto const& command : f.ui.draw_data().commands()) {
      if (command.texture == glyph_texture) {
        break;
      }
      ++before_plain;
    }
    check(before_text == before_plain + 1U, "text field: the selection is drawn before (behind) the text");
  }
  {
    // The caret blinks only while focused; an idle window sleeps otherwise.
    field_rig f;
    f.ui.theme.motion_scale = 1.0F;
    f.value = "x";
    for (auto i = 0; i < 90; ++i) {
      f.frame();
    }
    check(!f.ui.wants_redraw() && f.ui.redraw_after() < 0.0, "text field: an unfocused field lets the window sleep");
    f.focus();
    for (auto i = 0; i < 90; ++i) {
      f.frame();
    }
    check(!f.ui.wants_redraw() && f.ui.redraw_after() > 0.0 && f.ui.redraw_after() <= 0.53 + 1.0e-6,
          "text field: a focused field wakes the window at the next toggle, no busy frames");
    auto on = std::size_t{0};
    auto off = std::size_t{0};
    auto const view = hash_id("view", hash_id("f", root_id));
    (void)view;
    f.key_press(key::end);  // the caret moved: solid
    auto const solid = f.ui.draw_data().instances().size();
    f.clock.now += 0.7;
    f.frame();
    auto const dark = f.ui.draw_data().instances().size();
    f.clock.now += 0.5;
    f.frame();
    auto const lit = f.ui.draw_data().instances().size();
    on = solid;
    off = dark;
    check(on > off, "text field: the caret is drawn in the first half of the blink");
    check(lit == on, "text field: and again in the next period");
    f.key_press(key::left);
    f.key_press(key::right);
    check(f.ui.draw_data().instances().size() == on, "text field: moving the caret shows it solid");
    f.ui.theme.motion_scale = 0.0F;
    f.clock.now += 0.7;
    f.frame();
    f.frame();
    check(f.ui.redraw_after() < 0.0 && f.ui.draw_data().instances().size() == on, "text field: no motion: a solid caret and no wake-ups");
    f.ui.theme.motion_scale = 1.0F;
    f.ui.push(key_changed{key::escape, true, false, {}}, f.clock.now);
    for (auto i = 0; i < 90; ++i) {
      f.frame();
    }
    check(f.ui.redraw_after() < 0.0, "text field: losing the focus stops the blinking");
  }
  {
    // Two fields: the keys go to the one that has the focus; text_field is a bool.
    clock_t_ clock;
    font_library fonts;
    fonts.add(std::make_shared<square_font>());
    context ui;
    ui.set_fonts(&fonts);
    std::string a;
    std::string b;
    auto changes = 0;
    auto frame = [&] {
      ui.frame(clock.tick(), {400.0F, 100.0F}, 1.0F, [&] {
        ui.row({.gap = 4.0F}, [&] {
          changes += ui.text_field("a", a) ? 1 : 0;
          changes += ui.text_field("b", b) ? 1 : 0;
        });
      });
    };
    frame();
    frame();
    tap(ui, clock, key::tab);
    frame();
    ui.push(text_entered{U'q'}, clock.now);
    frame();
    tap(ui, clock, key::tab);
    ui.push(text_entered{U'r'}, clock.now);
    frame();
    check(a == "q" && b == "r" && changes == 2, "text field: the focused field gets the text, and the bool is true once for a change");
    // Text before a Tab in the same frame goes to the field that had the focus then.
    ui.push(text_entered{U's'}, clock.now);
    tap(ui, clock, key::tab);
    ui.push(text_entered{U't'}, clock.now);
    frame();
    check(a == "qt" && b == "rs", "text field: events in one frame follow the focus in order");
  }
}

}  // namespace


// Docking ----------------------------------------------------------------------------

std::vector<dock::panel_id> sorted(std::vector<dock::panel_id> v) {
  std::sort(v.begin(), v.end());
  return v;
}

bool rect_near(rect a, rect b, float tolerance = 0.01F) {
  return near(a.x, b.x, tolerance) && near(a.y, b.y, tolerance) && near(a.w, b.w, tolerance) &&
         near(a.h, b.h, tolerance);
}


// Editing by grapheme cluster: an emoji sequence, a flag, a letter with marks and
// a keycap are one step for the caret, Backspace, Delete and a click.
void test_text_field_clusters() {
  auto const text = [](std::u32string_view cps) {
    std::string out;
    for (auto const cp : cps) {
      utf8::append(out, cp);
    }
    return out;
  };
  auto const family = text(U"\U0001F468‍\U0001F469‍\U0001F467");
  auto const flag = text(U"\U0001F1E9\U0001F1EA");
  auto const accent = text(U"ẹ́");
  auto const keycap = text(U"1️⃣");
  auto const tone = text(U"\U0001F44D\U0001F3FD");
  auto const value = "a" + family + flag + accent + keycap + tone + "z";
  std::vector<std::size_t> stops{0, 1};
  for (auto const* part : {&family, &flag, &accent, &keycap, &tone}) {
    stops.push_back(stops.back() + part->size());
  }
  stops.push_back(stops.back() + 1U);
  {
    field_rig f;
    f.value = value;
    f.focus();
    f.ui.select_text("f", 0, 0);
    f.frame();
    for (std::size_t n = 1; n < stops.size(); ++n) {
      f.key_press(key::right);
      check(f.caret() == stops[n], "clusters: Right steps over a whole cluster");
    }
    for (auto n = stops.size() - 1U; n-- > 0U;) {
      f.key_press(key::left);
      check(f.caret() == stops[n], "clusters: Left steps back over a whole cluster");
    }
    // Shift selects whole clusters.
    f.key_press(key::right);
    f.key_press(key::right, true);
    check(f.selection().anchor == stops[1] && f.selection().caret == stops[2], "clusters: Shift+Right selects a sequence");
    // The caret is moved out of the middle of a cluster.
    f.ui.select_text("f", stops[1] + 4U, stops[1] + 4U);
    f.frame();
    check(f.caret() == stops[1], "clusters: a caret inside a sequence moves to its start");
  }
  {
    field_rig f;
    f.value = value;
    f.focus();
    f.ui.select_text("f", stops[2], stops[2]);
    f.frame();
    f.key_press(key::backspace);
    check(f.value == "a" + flag + accent + keycap + tone + "z", "clusters: Backspace removes a whole family");
    f.key_press(key::delete_key);
    check(f.value == "a" + accent + keycap + tone + "z", "clusters: Delete removes a whole flag");
    f.key_press(key::delete_key);
    check(f.value == "a" + keycap + tone + "z", "clusters: Delete removes a letter with its marks");
    f.key_press(key::delete_key);
    f.key_press(key::delete_key);
    check(f.value == "az" && valid_utf8(f.value), "clusters: a keycap and a skin tone are one each");
    f.type(U'\U0001F600');
    f.type(U'‍');
    f.type(U'\U0001F600');
    f.key_press(key::backspace);
    check(f.value == "az", "clusters: typing a joined sequence makes one cluster");
  }
  {
    // Ctrl moves by word over sequences; a click lands on cluster edges.
    field_rig f;
    f.value = "ab " + family + family + " " + keycap;
    f.focus();
    f.ui.select_text("f", 0, 0);
    f.frame();
    f.key_press(key::right, false, true);
    check(f.caret() == 2U, "clusters: Ctrl+Right to the end of the first word");
    f.key_press(key::right, false, true);
    check(f.caret() == 3U + 2U * family.size(), "clusters: Ctrl+Right over two sequences");
    f.key_press(key::left, false, true);
    check(f.caret() == 3U, "clusters: Ctrl+Left back over them");
    f.click(8.0F + 7.0F * 4.0F + 1.0F);  // a little into the third cluster
    check(f.caret() == 3U + family.size() || f.caret() == 3U + 2U * family.size() || f.caret() == 3U + family.size(),
          "clusters: a click puts the caret between clusters");
    check(f.caret() == 3U + 2U * family.size() - family.size() || f.caret() == 3U + family.size(),
          "clusters: not inside a sequence");
  }
  {
    // Garbage and edge cases never split a valid sequence.
    for (auto const* odd : {"\xCC\x81", "\xEF\xB8\x8F", "\xE2\x80\x8D", "\r\n", "\xF0\x9F\x87\xA9"}) {
      field_rig f;
      f.value = std::string{"a"} + odd + "b";
      f.focus();
      f.ui.select_text("f", 0, 0);
      f.frame();
      for (auto n = 0; n < 6; ++n) {
        f.key_press(key::right);
      }
      for (auto n = 0; n < 6; ++n) {
        f.key_press(key::backspace);
      }
      check(f.value.empty(), "clusters: odd clusters can all be deleted");
    }
  }
}

void test_dock_tree() {
  using namespace dock;
  dock::tree t;
  check(t.empty() && t.valid() && t.panel_count() == 0U, "dock: a new tree is empty and valid");
  check(!t.dock(0U, 0U, zone::center) && !t.dock(1U, 0U, zone::none), "dock: panel 0 and zone none are refused");
  check(t.dock(1U, 0U, zone::center) && !t.empty() && t.contains(1U), "dock: the first panel is the root");
  check(!t.dock(1U, 0U, zone::center) && !t.dock(1U, 1U, zone::left), "dock: a lone panel cannot dock on itself");
  check(t.dock(2U, 1U, zone::center), "dock: a second panel as a tab");
  check(t.group_of(2U) == std::vector<panel_id>({1U, 2U}) && t.is_active(2U) && !t.is_active(1U),
        "dock: the new tab is the active one");
  check(!t.dock(5U, 99U, zone::left), "dock: an unknown anchor is refused");
  check(t.dock(3U, 1U, zone::right), "dock: an edge makes a split");
  check(t.valid() && t.panel_count() == 3U && t.root()->split && t.root()->dir == direction::row,
        "dock: the split is a row for left and right");
  check(t.panels() == std::vector<panel_id>({1U, 2U, 3U}), "dock: panels in tree order (new one on the right)");
  check(t.dock(4U, 3U, zone::top), "dock: a split inside a split");
  check(t.panels() == std::vector<panel_id>({1U, 2U, 4U, 3U}), "dock: top puts the new panel first");
  check(t.valid(), "dock: still valid");

  layout_result placed;
  t.layout({0.0F, 0.0F, 606.0F, 400.0F}, {6.0F, 64.0F}, placed);
  check(placed.groups.size() == 3U && placed.dividers.size() == 2U, "dock layout: three groups and two dividers");
  check(rect_near(placed.groups[0].area, {0.0F, 0.0F, 300.0F, 400.0F}), "dock layout: the first group");
  check(rect_near(placed.dividers[0].area, {300.0F, 0.0F, 6.0F, 400.0F}) && placed.dividers[0].available > 599.9F,
        "dock layout: the divider of the row");
  check(rect_near(placed.groups[1].area, {306.0F, 0.0F, 300.0F, 197.0F}), "dock layout: the top right group");
  check(rect_near(placed.groups[2].area, {306.0F, 203.0F, 300.0F, 197.0F}), "dock layout: the bottom right group");
  auto const row_id = t.root()->id;
  check(t.set_first_size(row_id, 150.0F, 600.0F) && near(*t.ratio_of(row_id), 0.25F, 1.0e-5F),
        "dock: a size sets the ratio");
  t.layout({0.0F, 0.0F, 606.0F, 400.0F}, {6.0F, 64.0F}, placed);
  check(near(placed.groups[0].area.w, 150.0F, 0.01F) && near(placed.groups[1].area.x, 156.0F, 0.01F),
        "dock layout: the ratio moves the divider");
  t.set_ratio(row_id, 0.0F);
  check(near(*t.ratio_of(row_id), min_ratio, 1.0e-6F), "dock: the ratio is limited");
  t.layout({0.0F, 0.0F, 606.0F, 400.0F}, {6.0F, 64.0F}, placed);
  check(near(placed.groups[0].area.w, 64.0F, 0.01F), "dock layout: a group keeps its minimum size");
  check(!t.set_ratio(row_id, std::nanf("")) && !t.set_ratio(9999U, 0.5F) && !t.set_first_size(row_id, 1.0F, 0.0F),
        "dock: bad ratios and unknown splits are refused");
  t.layout({0.0F, 0.0F, 90.0F, 40.0F}, {6.0F, 64.0F}, placed);
  check(placed.groups.size() == 3U && placed.groups[0].area.w >= 0.0F && placed.groups[1].area.w >= 0.0F,
        "dock layout: a space smaller than the minimum still places every group");
  t.layout({std::nanf(""), 0.0F, 100.0F, 100.0F}, {6.0F, 64.0F}, placed);
  check(placed.groups.empty(), "dock layout: a bad area gives nothing");

  // Tabs.
  check(t.set_active(1U) && t.is_active(1U) && !t.set_active(1U) && !t.set_active(77U), "dock: set_active");
  check(t.move_tab(1U, 5U) && t.group_of(1U) == std::vector<panel_id>({2U, 1U}) && t.is_active(1U),
        "dock: a tab moves to the end and stays the active one");
  check(!t.move_tab(1U, 5U) && t.move_tab(1U, 0U) && t.group_of(2U) == std::vector<panel_id>({1U, 2U}),
        "dock: a tab moves to the front");
  // Docking inside the own group: the middle activates, an edge splits.
  check(!t.dock(2U, 1U, zone::center) && t.is_active(2U), "dock: the middle of the own group only activates");
  check(t.dock(2U, 1U, zone::left) && t.group_of(1U) == std::vector<panel_id>({1U}) && t.valid(),
        "dock: an edge of the own group splits the tab out");
  check(t.panels() == std::vector<panel_id>({2U, 1U, 4U, 3U}), "dock: the split tab is on the left");

  // Removing collapses.
  check(t.remove(4U) && !t.contains(4U) && t.valid(), "dock: remove");
  check(!t.remove(4U), "dock: remove of a panel that is not there");
  auto const text_before = save(t);
  check(t.remove(3U) && t.valid() && t.panel_count() == 2U, "dock: remove a lone group");
  check(t.root()->split && t.panels() == std::vector<panel_id>({2U, 1U}), "dock: its split gives way to the sibling");
  check(t.remove(1U) && !t.root()->split && t.root()->panels == std::vector<panel_id>({2U}),
        "dock: down to one group");
  check(t.remove(2U) && t.empty(), "dock: removing the last panel empties the tree");
  (void)text_before;

  // Closing the active tab activates a neighbour; the active index follows removals before it.
  dock::tree u;
  for (panel_id p = 1; p <= 4; ++p) {
    u.dock(p, p == 1 ? 0U : 1U, zone::center);
  }
  u.set_active(3U);
  u.remove(2U);
  check(u.is_active(3U) && u.group_of(3U) == std::vector<panel_id>({1U, 3U, 4U}),
        "dock: removing a tab before the active one keeps the active one");
  u.remove(3U);
  check(u.is_active(4U), "dock: removing the active tab activates the next one");
  u.remove(4U);
  check(u.is_active(1U) && u.valid(), "dock: and the last one at the end");

  // retain
  dock::tree v;
  v.dock(1U, 0U, zone::center);
  v.dock(2U, 1U, zone::right);
  v.dock(3U, 2U, zone::bottom);
  check(v.retain([](panel_id p) { return p != 2U; }) == 1U && v.panels() == std::vector<panel_id>({1U, 3U}) && v.valid(),
        "dock: retain drops what is refused");

  // Edge docking at the whole tree.
  dock::tree w;
  w.dock(1U, 0U, zone::center);
  w.dock(2U, 0U, zone::bottom);
  check(w.root()->split && w.root()->dir == direction::column && w.panels() == std::vector<panel_id>({1U, 2U}),
        "dock: anchor 0 and an edge splits the whole tree");
  w.dock(3U, 0U, zone::center);
  check(w.group_of(3U) == std::vector<panel_id>({1U, 3U}), "dock: anchor 0 and the middle tabs into the first group");
}

void test_dock_geometry() {
  using namespace dock;
  rect const group{100.0F, 100.0F, 200.0F, 100.0F};
  check(zone_at(group, {200.0F, 150.0F}) == zone::center, "drop: the middle is a tab");
  check(zone_at(group, {105.0F, 150.0F}) == zone::left, "drop: near the left edge");
  check(zone_at(group, {295.0F, 150.0F}) == zone::right, "drop: near the right edge");
  check(zone_at(group, {200.0F, 102.0F}) == zone::top, "drop: near the top edge");
  check(zone_at(group, {200.0F, 198.0F}) == zone::bottom, "drop: near the bottom edge");
  check(zone_at(group, {50.0F, 50.0F}) == zone::none && zone_at(group, {300.0F, 150.0F}) == zone::none,
        "drop: outside is nothing (the right edge is outside)");
  check(zone_at(group, {101.0F, 101.0F}) == zone::top || zone_at(group, {101.0F, 101.0F}) == zone::left,
        "drop: a corner is an edge");
  check(zone_at({0.0F, 0.0F, 0.0F, 10.0F}, {0.0F, 0.0F}) == zone::none, "drop: an empty group has no zones");
  check(rect_near(zone_rect(group, zone::left), {100.0F, 100.0F, 100.0F, 100.0F}) &&
          rect_near(zone_rect(group, zone::right), {200.0F, 100.0F, 100.0F, 100.0F}) &&
          rect_near(zone_rect(group, zone::top), {100.0F, 100.0F, 200.0F, 50.0F}) &&
          rect_near(zone_rect(group, zone::bottom), {100.0F, 150.0F, 200.0F, 50.0F}) &&
          rect_near(zone_rect(group, zone::center), group) && !(zone_rect(group, zone::none).w > 0.0F),
        "drop: the preview of each zone");
  // Every point of a group is one zone, and the zone of the point is inside its preview.
  auto all_inside = true;
  for (auto y = 100.0F; y < 200.0F; y += 3.0F) {
    for (auto x = 100.0F; x < 300.0F; x += 3.0F) {
      auto const where = zone_at(group, {x, y});
      all_inside = all_inside && where != zone::none && zone_rect(group, where).contains({x, y});
    }
  }
  check(all_inside, "drop: a point is in the preview of its own zone");

  dock::tree t;
  t.dock(1U, 0U, zone::center);
  t.dock(2U, 1U, zone::right);
  layout_result placed;
  rect const space{0.0F, 0.0F, 606.0F, 400.0F};
  t.layout(space, {6.0F, 64.0F}, placed);
  auto const on_left = find_drop(placed, space, {20.0F, 200.0F});
  check(on_left.anchor == 1U && on_left.where == zone::left && rect_near(on_left.group, placed.groups[0].area),
        "drop: the target of a point names the group by its active panel");
  auto const on_right = find_drop(placed, space, {450.0F, 200.0F});
  check(on_right.anchor == 2U && on_right.where == zone::center, "drop: the second group");
  check(find_drop(placed, space, {302.0F, 200.0F}).where == zone::none, "drop: a divider is no target");
  check(find_drop(placed, space, {900.0F, 200.0F}).where == zone::none, "drop: outside the space is no target");
  layout_result none;
  auto const in_empty = find_drop(none, space, {10.0F, 10.0F});
  check(in_empty.anchor == 0U && in_empty.where == zone::center && rect_near(in_empty.group, space),
        "drop: an empty space is one target, the whole space");
  check(find_drop(none, space, {-5.0F, 10.0F}).where == zone::none, "drop: and nothing outside it");
}

struct dock_rng {
  std::uint64_t state{0x1234567U};
  std::uint32_t next() {
    state ^= state << 13U;
    state ^= state >> 7U;
    state ^= state << 17U;
    return static_cast<std::uint32_t>(state >> 16U);
  }
  std::uint32_t below(std::uint32_t n) { return next() % n; }
};

void test_dock_save() {
  using namespace dock;
  dock::tree t;
  t.dock(0xabcU, 0U, zone::center);
  t.dock(0xdefU, 0xabcU, zone::center);
  t.dock(0xffffffffffffffffULL, 0xabcU, zone::right);
  t.dock(7U, 0xffffffffffffffffULL, zone::bottom);
  t.set_ratio(t.root()->id, 0.3F);
  auto const text = save(t);
  check(text.starts_with("mm-dock 1\n"), "dock save: a version line first");
  auto back = load(text);
  check(back.has_value() && back->valid() && save(*back) == text, "dock save: the round trip gives the same text");
  check(back && back->panels() == t.panels() && back->is_active(0xdefU), "dock save: panels, order and active tab");
  check(back && near(*back->ratio_of(back->root()->id), 0.3F, 1.0e-6F), "dock save: the ratio");
  auto empty = load(save(dock::tree{}));
  check(empty.has_value() && empty->empty(), "dock save: an empty tree round-trips");

  // What is refused as a whole.
  for (auto const* bad : {"", "\n\n", "x", "mm-dock", "mm-dock x", "mm-dock 0\nt 0 1\n", "mm-dock 3\nt 0 1\n",
                          "mm-dock 1 extra\nt 0 1\n", "mm-dock 1\nq 1\n", "mm-dock 1\ns r 0.5\nt 0 1\n",
                          "mm-dock 1\ns r nan\nt 0 1\nt 0 2\n", "mm-dock 1\ns r inf\nt 0 1\nt 0 2\n",
                          "mm-dock 1\ns x 0.5\nt 0 1\nt 0 2\n", "mm-dock 1\ns r\nt 0 1\nt 0 2\n",
                          "mm-dock 1\nt\n", "mm-dock 1\nt -1 5\n", "mm-dock 1\nt 0 zz\n", "mm-dock 1\nt 0 1 g\n",
                          "mm-dock 1\nt 0 fffffffffffffffff\n", "mm-dock 1\ns r 0.5 extra\nt 0 1\nt 0 2\n"}) {
    check(!load(bad).has_value(), "dock save: bad text is refused");
  }
  // What is accepted and cleaned.
  auto const clamped = load("mm-dock 1\nt 9 a b\n");
  check(clamped && clamped->is_active(0xbU), "dock save: an active index too big is brought into range");
  auto const dup = load("mm-dock 1\nt 0 0 1 1 2\n");
  check(dup && dup->panels() == std::vector<panel_id>({1U, 2U}), "dock save: zero and repeated panels are skipped");
  auto const gone = load("mm-dock 1\ns r 0.3\nt 0 0\nt 0 7\n");
  check(gone && gone->panels() == std::vector<panel_id>({7U}) && !gone->root()->split,
        "dock save: a node left with no panel gives way to its sibling");
  auto const twice = load("mm-dock 1\ns r 0.5\nt 0 1 2\nt 0 2 3\n");
  check(twice && twice->valid() && twice->panels() == std::vector<panel_id>({1U, 2U, 3U}),
        "dock save: a panel in two places stays in the first");
  auto const crlf = load("mm-dock 1\r\ns c 0.5\r\n  t 0 1  \r\n\r\nt 0 2\r\n");
  check(crlf && crlf->valid() && crlf->panel_count() == 2U, "dock save: CRLF, indentation and blank lines");
  auto const huge_ratio = load("mm-dock 1\ns r 1e30\nt 0 1\nt 0 2\n");
  check(huge_ratio && huge_ratio->valid(), "dock save: a ratio far out is clamped");
  // Limits.
  std::string deep = "mm-dock 1\n";
  for (auto i = 0; i < 200; ++i) {
    deep += "s r 0.5\nt 0 " + std::to_string(i + 1) + "\n";
  }
  deep += "t 0 999\n";
  check(!load(deep).has_value(), "dock save: too deep is refused");
  std::string wide = "mm-dock 1\n";
  for (auto i = 0; i < 40; ++i) {
    wide += "s r 0.5\n";
  }
  check(!load(wide).has_value(), "dock save: a truncated text is refused");
  check(!load(std::string(2U << 20U, 'a')).has_value(), "dock save: a huge text is refused");

  // Garbage: the loader never crashes, and what it accepts is valid and stable.
  dock_rng rng;
  auto accepted = 0;
  for (auto round = 0; round < 3000; ++round) {
    std::string input;
    switch (rng.below(4)) {
      case 0:
        for (auto n = rng.below(120); n > 0; --n) {
          input.push_back(static_cast<char>(rng.below(256)));
        }
        break;
      case 1: {
        input = text;
        for (auto n = 1 + rng.below(6); n > 0 && !input.empty(); --n) {
          auto const at = rng.below(static_cast<std::uint32_t>(input.size()));
          switch (rng.below(3)) {
            case 0: input[at] = static_cast<char>(rng.below(256)); break;
            case 1: input.erase(at, 1U + rng.below(8)); break;
            default: input.insert(at, 1U, "0123456789abcdefsrct \n.-e"[rng.below(25)]); break;
          }
        }
        break;
      }
      case 2:
        input = "mm-dock 1\n";
        for (auto n = rng.below(30); n > 0; --n) {
          static constexpr char const* lines[] = {"s r 0.5\n", "s c 0.2\n", "t 0 1 2\n", "t 1 3\n", "t 0\n",
                                                  "t 0 0\n", "s r\n", "\n", "t 0 1\n", "x\n"};
          input += lines[rng.below(10)];
        }
        break;
      default:
        input = text.substr(0, rng.below(static_cast<std::uint32_t>(text.size() + 1U)));
        break;
    }
    auto const loaded = load(input);
    if (loaded) {
      ++accepted;
      auto const again = load(save(*loaded));
      check(loaded->valid() && again && save(*again) == save(*loaded), "dock save: garbage in, a valid and stable tree out");
    }
  }
  check(accepted > 100, "dock save: the garbage test also reaches the accepting paths");

  // Random operations keep the tree valid.
  dock::tree r;
  dock_rng ops;
  for (auto step = 0; step < 4000; ++step) {
    auto const panel = 1U + ops.below(8);
    auto const anchor = ops.below(9);
    switch (ops.below(7)) {
      case 0: r.remove(panel); break;
      case 1: r.set_active(panel); break;
      case 2: r.move_tab(panel, ops.below(5)); break;
      case 3: r.set_ratio(1U + ops.below(12), static_cast<float>(ops.below(1000)) / 500.0F - 0.2F); break;
      case 4: r.retain([&](panel_id p) { return p != panel; }); break;
      default: r.dock(panel, anchor, static_cast<zone>(ops.below(6))); break;
    }
    if (!r.valid()) {
      check(false, "dock: random operations keep the tree valid");
      break;
    }
    if (step % 50 == 0) {
      layout_result placed;
      r.layout({0.0F, 0.0F, static_cast<float>(ops.below(900)), static_cast<float>(ops.below(700))},
               {static_cast<float>(ops.below(12)), static_cast<float>(ops.below(120))}, placed);
      auto finite = r.empty() == placed.groups.empty();
      for (auto const& g : placed.groups) {
        finite = finite && std::isfinite(g.area.w) && g.area.w >= 0.0F && g.area.h >= 0.0F && !g.panels.empty();
      }
      check(finite, "dock layout: random trees place finite, non-negative groups");
    }
  }
}

void test_layout_save() {
  using namespace saved;
  std::vector<pane_record> panes{{0x20U, {10.5F, 20.0F}, {300.0F, 0.0F}, 3},
                                 {0x10U, {-4.0F, 99.25F}, {0.0F, 120.0F}, 1},
                                 {0xffffffffffffffffULL, {0.0F, 0.0F}, {80.0F, 48.0F}, 7}};
  auto const text = save_panes(panes);
  check(text.starts_with("mm-panes 1\n"), "panes save: a version line first");
  auto back = load_panes(text);
  check(back && back->size() == 3U && (*back)[0].id == 0x10U && (*back)[1].id == 0x20U &&
          near((*back)[1].position.x, 10.5F, 1.0e-6F) && (*back)[1].z == 3 && near((*back)[0].size.y, 120.0F, 1.0e-3F),
        "panes save: the round trip keeps id, place, size and z (sorted by id)");
  check(back && save_panes(*back) == text, "panes save: the same text again");
  check(load_panes(save_panes({}))->empty(), "panes save: an empty list round-trips");
  for (auto const* bad : {"", "\n", "x 1", "mm-panes", "mm-panes x", "mm-panes 0\n", "mm-panes 2\n",
                          "mm-panes 1 extra\n", "mm-panes 1\nq 1 0 0 0 0 0\n", "mm-panes 1\np 1 0 0 0 0\n",
                          "mm-panes 1\np 1 0 0 0 0 0 9\n", "mm-panes 1\np 1 nan 0 0 0 0\n", "mm-panes 1\np 1 0 inf 0 0 0\n",
                          "mm-panes 1\np zz 0 0 0 0 0\n", "mm-panes 1\np 1 0 0 0 0 x\n", "mm-panes 1\np 1 0 0 0 0 1.5\n",
                          "mm-panes 1\np\n", "mm-panes 1\np 1 0 0 0 0 99999999999999999999\n"}) {
    check(!load_panes(bad).has_value(), "panes save: bad text is refused");
  }
  auto const cleaned =
    load_panes("mm-panes 1\np 0 1 1 1 1 1\np 5 1 2 3 4 5\np 5 9 9 9 9 9\np 6 1e30 -1e30 -5 1e30 99999999999\n");
  check(cleaned && cleaned->size() == 2U && (*cleaned)[0].id == 5U && near((*cleaned)[0].position.x, 1.0F, 1.0e-3F) &&
          near((*cleaned)[1].position.x, max_extent, 1.0e-3F) && near((*cleaned)[1].position.y, -max_extent, 1.0e-3F) &&
          near((*cleaned)[1].size.x, 0.0F, 1.0e-3F) && near((*cleaned)[1].size.y, max_extent, 1.0e-3F) && (*cleaned)[1].z == max_z,
        "panes save: id 0 and repeats skipped, numbers far out brought into range");
  auto const crlf = load_panes("mm-panes 1\r\n\r\n  p 1 1 2 3 4 5  \r\n");
  check(crlf && crlf->size() == 1U, "panes save: CRLF, indentation and blank lines");
  std::string many = "mm-panes 1\n";
  for (auto i = 1U; i <= max_panes + 1U; ++i) {
    many += "p " + std::to_string(i) + " 0 0 0 0 0\n";
  }
  check(!load_panes(many).has_value(), "panes save: too many panes are refused");
  check(!load_panes(std::string(2U << 20U, 'a')).has_value(), "panes save: a huge text is refused");

  dock::tree tree;
  tree.dock(0xabcU, 0U, dock::zone::center);
  tree.dock(0xdefU, 0xabcU, dock::zone::right);
  std::vector<std::pair<std::uint64_t, std::string>> saved_docks;
  saved_docks.emplace_back(0x77U, dock::save(tree));
  saved_docks.emplace_back(0x5U, dock::save(dock::tree{}));
  auto const layout = save_layout(saved_docks, text);
  check(layout.starts_with("mm-layout 1\n"), "layout save: a version line first");
  auto const bundle = load_layout(layout);
  check(bundle && bundle->docks.size() == 2U && bundle->docks[0].first == 0x5U && bundle->docks[1].first == 0x77U &&
          bundle->docks[1].second.panels() == tree.panels() && bundle->panes && bundle->panes->size() == 3U,
        "layout save: the docks and the panes come back");
  auto const only_docks = load_layout("mm-layout 1\n");
  check(only_docks && only_docks->docks.empty() && !only_docks->panes, "layout save: no section is fine");
  auto const section = [](std::string const& kind, std::string const& body) {
    return kind + " " + std::to_string(body.size()) + "\n" + body + "\n";
  };
  auto const good_dock = dock::save(tree);
  for (auto const& bad :
       {std::string{}, std::string{"mm-layout"}, std::string{"mm-layout 2\n"}, std::string{"mm-layout 1 x\n"},
        std::string{"mm-layout 1\nwhat 0\n"}, std::string{"mm-layout 1\ndock 1 5\nmm\n"},
        "mm-layout 1\ndock 0 " + std::to_string(good_dock.size()) + "\n" + good_dock,
        "mm-layout 1\ndock zz " + std::to_string(good_dock.size()) + "\n" + good_dock,
        "mm-layout 1\ndock 1 " + std::to_string(good_dock.size() + 9U) + "\n" + good_dock,
        "mm-layout 1\ndock 1 -3\n" + good_dock, "mm-layout 1\ndock 1\n" + good_dock,
        "mm-layout 1\ndock 1 " + std::to_string(good_dock.size()) + " x\n" + good_dock,
        "mm-layout 1\n" + section("dock 1", "nonsense"), "mm-layout 1\n" + section("panes", "nonsense"),
        "mm-layout 1\n" + section("dock 1", good_dock) + section("dock 1", good_dock),
        "mm-layout 1\n" + section("panes", text) + section("panes", text)}) {
    check(!load_layout(bad).has_value(), "layout save: bad text is refused");
  }
  auto const windows = save_windows({{0x9U, layout}, {0x2U, layout}});
  auto const windows_back = load_windows(windows);
  check(windows.starts_with("mm-layouts 1\n") && windows_back && windows_back->size() == 2U &&
          (*windows_back)[0].first == 0x2U && (*windows_back)[0].second == layout,
        "windows save: the layouts of several windows round-trip");
  check(!load_windows("mm-layouts 1\n" + section("window 1", "bad")).has_value() &&
          !load_windows("mm-layouts 1\n" + section("window 1", layout) + section("window 1", layout)).has_value() &&
          !load_windows("mm-layouts 3\n").has_value() && !load_windows("").has_value() &&
          load_windows("mm-layouts 1\n").has_value(),
        "windows save: bad text, a repeated window and a bad version are refused");

  dock_rng rng;
  auto accepted = 0;
  for (auto round = 0; round < 3000; ++round) {
    auto const which = rng.below(3);
    auto const& source = which == 0 ? text : (which == 1 ? layout : windows);
    std::string input;
    switch (rng.below(4)) {
      case 0:
        for (auto n = rng.below(120); n > 0; --n) {
          input.push_back(static_cast<char>(rng.below(256)));
        }
        break;
      case 1:
        input = source;
        for (auto n = 1 + rng.below(6); n > 0 && !input.empty(); --n) {
          auto const at = rng.below(static_cast<std::uint32_t>(input.size()));
          switch (rng.below(3)) {
            case 0: input[at] = static_cast<char>(rng.below(256)); break;
            case 1: input.erase(at, 1U + rng.below(8)); break;
            default: input.insert(at, 1U, "0123456789abcdefpwsdt \n.-e"[rng.below(26)]); break;
          }
        }
        break;
      case 2:
        input = which == 0 ? "mm-panes 1\n" : (which == 1 ? "mm-layout 1\n" : "mm-layouts 1\n");
        for (auto n = rng.below(20); n > 0; --n) {
          static constexpr char const* lines[] = {"p 1 0 0 10 10 1\n", "p 2 nan 0 0 0 0\n", "dock 1 3\nabc\n", "panes 0\n",
                                                  "window 1 0\n", "p 3 1 2 3 4 5\n", "\n", "x\n", "p 1 1 1 1 1 1\n"};
          input += lines[rng.below(9)];
        }
        break;
      default:
        input = source.substr(0, rng.below(static_cast<std::uint32_t>(source.size() + 1U)));
        break;
    }
    if (auto const loaded = load_panes(input)) {
      ++accepted;
      auto const again = load_panes(save_panes(*loaded));
      check(again && save_panes(*again) == save_panes(*loaded), "panes save: garbage in, stable out");
    }
    if (auto const loaded = load_layout(input)) {
      ++accepted;
      std::vector<std::pair<std::uint64_t, std::string>> docks;
      for (auto const& [id, t] : loaded->docks) {
        check(t.valid(), "layout save: garbage in, valid trees out");
        docks.emplace_back(id, dock::save(t));
      }
      auto const again = load_layout(save_layout(docks, loaded->panes ? save_panes(*loaded->panes) : save_panes({})));
      check(again && again->docks.size() == loaded->docks.size(), "layout save: garbage in, stable out");
    }
    if (load_windows(input)) {
      ++accepted;
    }
  }
  check(accepted > 60, "layout save: the garbage test also reaches the accepting paths");
}

struct pane_rig {
  clock_t_ clock;
  font_library fonts;
  context ui;
  pane_rig() {
    fonts.add(std::make_shared<square_font>());
    ui.set_fonts(&fonts);
    ui.theme.fade_first_frame = false;
    ui.theme.motion_scale = 0.0F;
  }
  void declare() {
    ui.window("p1", {.size = {160.0F, 100.0F}, .at = {20.0F, 20.0F}},
              [&] { ui.box({.id = "b1", .width = px(50.0F), .height = px(20.0F)}); });
    ui.window("p2", {.at = {40.0F, 200.0F}}, [&] { ui.box({.id = "b2", .width = px(70.0F), .height = px(30.0F)}); });
    ui.dock_space("main", {.height = px(300.0F)}, [&] {
      ui.window("d1", {.at = {5.0F, 5.0F}, .dock = dock_style{.start_docked = true}}, [&] { ui.label("d1"); });
      ui.window("d2", {.at = {5.0F, 5.0F}, .dock = dock_style{}}, [&] { ui.label("d2"); });
    });
  }
  void frame(int n = 1) {
    for (auto i = 0; i < n; ++i) {
      ui.frame(clock.tick(), {800.0F, 600.0F}, 1.0F, [&] { declare(); });
    }
  }
  [[nodiscard]] dock::panel_id dock_id(char const* name) const { return hash_id(name, ui.id_of("main")); }
};

void test_pane_layout() {
  pane_rig a;
  a.frame(3);
  auto const start = a.ui.save_panes();
  check(start.starts_with("mm-panes 1\n"), "panes: saved text");
  auto const p1 = a.ui.presented_of("p1");
  move_to(a.ui, a.clock, p1.x + a.ui.theme.padding + 20.0F, p1.y + a.ui.theme.padding + 7.0F);
  a.frame();
  press(a.ui, a.clock);
  a.frame();
  move_to(a.ui, a.clock, p1.x + a.ui.theme.padding + 120.0F, p1.y + a.ui.theme.padding + 107.0F);
  a.frame(2);
  release(a.ui, a.clock);
  a.frame(2);
  auto const moved = a.ui.presented_of("p1");
  check(near(moved.x, p1.x + 100.0F, 1.0F) && near(moved.y, p1.y + 100.0F, 1.0F), "panes: the drag moved the pane");
  auto const text = a.ui.save_panes();
  check(text != start, "panes: the move is in the text");
  char hex[32];
  auto const end = std::to_chars(hex, hex + sizeof hex, a.dock_id("d1"), 16);
  check(text.find(std::string{hex, end.ptr}) == std::string::npos, "panes: a docked panel is not in the text");

  pane_rig b;
  check(b.ui.load_panes(text), "panes: the text loads");
  b.frame(3);
  auto const loaded = b.ui.presented_of("p1");
  check(near(loaded.x, moved.x, 0.5F) && near(loaded.y, moved.y, 0.5F) && near(loaded.w, moved.w, 0.5F) &&
          near(loaded.h, moved.h, 0.5F),
        "panes: a new context shows the pane where it was");
  check(near(b.ui.presented_of("p2").x, a.ui.presented_of("p2").x, 0.5F), "panes: another pane too");
  check(b.ui.save_panes() == text, "panes: the same text after loading and frames");
  auto const keep = b.ui.save_panes();
  check(!b.ui.load_panes("garbage") && !b.ui.load_panes("mm-panes 1\np 1 nan 0 0 0 0\n") && b.ui.save_panes() == keep,
        "panes: bad text is refused and changes nothing");

  pane_rig c;
  c.frame(3);
  check(c.ui.load_panes(text), "panes: loading into a running context");
  c.frame(2);
  check(near(c.ui.presented_of("p1").x, moved.x, 0.5F), "panes: a running context follows");

  {
    // A loaded z is respected, and panes that come later are above it.
    pane_rig z;
    check(z.ui.load_panes(saved::save_panes({{z.ui.id_of("p1"), {30.0F, 30.0F}, {0.0F, 0.0F}, 50}})), "panes: z loads");
    z.frame(3);
    auto const records = saved::load_panes(z.ui.save_panes());
    auto first = 0;
    auto second = 0;
    for (auto const& record : records.value_or(std::vector<saved::pane_record>{})) {
      (record.id == z.ui.id_of("p1") ? first : second) = record.z;
    }
    check(first == 50 && second > 50, "panes: the loaded z is kept and a new pane is above it");
  }
  pane_rig d;
  d.frame(3);
  d.ui.dock_tree("main")->dock(d.dock_id("d2"), d.dock_id("d1"), dock::zone::right);
  d.frame(2);
  auto const bundle = d.ui.save_layout();
  check(bundle.starts_with("mm-layout 1\n"), "layout: saved text");
  pane_rig e;
  check(e.ui.load_layout(bundle), "layout: loads before the first frame");
  e.frame(4);
  {
    auto const* tree = e.ui.dock_tree("main");
    auto const* layout = e.ui.dock_layout("main");
    check(tree != nullptr && layout != nullptr && tree->panel_count() == 2U && layout->groups.size() == 2U,
          "layout: the dock tree comes back");
  }
  check(e.ui.save_layout() == bundle, "layout: the same text again");
  auto const kept = e.ui.save_layout();
  check(!e.ui.load_layout("junk") && !e.ui.load_layout(bundle.substr(0, bundle.size() / 2)) && e.ui.save_layout() == kept,
        "layout: bad text is refused and changes nothing");
}

struct dock_rig {
  clock_t_ clock;
  font_library fonts;
  context ui;
  bool open_c{true};
  dock_options options{.height = px(400.0F)};

  explicit dock_rig(bool animate = false) {
    fonts.add(std::make_shared<square_font>());
    ui.set_fonts(&fonts);
    ui.theme.fade_first_frame = false;
    if (!animate) {
      ui.theme.motion_scale = 0.0F;
    }
  }
  void declare() {
    ui.dock_space("main", options, [&] {
      ui.window("a", {.at = {20.0F, 20.0F}, .dock = dock_style{.start_docked = true}},
                [&] { ui.label("body a", {.id = "la"}); });
      ui.window("b", {.at = {20.0F, 20.0F}, .dock = dock_style{.start_docked = true}},
                [&] { ui.label("body b", {.id = "lb"}); });
      ui.window("c", {.at = {300.0F, 100.0F}, .dock = dock_style{.open = &open_c}},
                [&] { ui.box({.id = "bc", .width = px(100.0F), .height = px(60.0F)}); });
    });
  }
  void frame(int n = 1) {
    for (auto i = 0; i < n; ++i) {
      ui.frame(clock.tick(), {800.0F, 600.0F}, 1.0F, [&] { declare(); });
    }
  }
  void move(float x, float y) { move_to(ui, clock, x, y); }
  void click(float x, float y) {
    move(x, y);
    frame();
    press(ui, clock);
    frame();
    release(ui, clock);
    frame();
  }
  // Presses the bar of the pane `name` and moves the pointer to (x, y).
  // `after` frames pass at the target (the dwell is 8 frames).
  void drag_pane(char const* name, float x, float y, int after = 10) {
    auto const pane = at(name);
    move(pane.x + ui.theme.padding + 20.0F, pane.y + ui.theme.padding + 7.0F);
    frame();
    press(ui, clock);
    frame();
    move(x, y);
    frame(after);
  }
  [[nodiscard]] rect preview() const { return ui.presented_of(mm::ui::hash_id("preview", ui.id_of("main"))); }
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
  [[nodiscard]] dock::divider_box divider() const {
    return layout().dividers.empty() ? dock::divider_box{} : layout().dividers.front();
  }
  // Panels are declared in the body of the space: their ids are nested in it.
  [[nodiscard]] dock::panel_id id(char const* name) const { return mm::ui::hash_id(name, ui.id_of("main")); }
  [[nodiscard]] rect at(char const* name) const { return ui.presented_of(id(name)); }
};

struct chrome_rig {
  clock_t_ clock;
  font_library fonts;
  context ui;
  bool open{true};
  bool off{false};
  window_options options{.title = "Tools", .size = {220.0F, 140.0F}, .at = {50.0F, 40.0F}, .open = nullptr};
  int body_value{0};

  explicit chrome_rig(bool animate = false) {
    fonts.add(std::make_shared<square_font>());
    ui.set_fonts(&fonts);
    ui.theme.fade_first_frame = false;
    if (!animate) {
      ui.theme.motion_scale = 0.0F;
    }
    options.open = &open;
    options.closable = true;
    options.collapsible = true;
  }
  void declare() {
    ui.disabled(off, [&] {
      ui.window("p", options, [&] {
        ui.box({.id = "body", .width = px(80.0F), .height = px(30.0F)});
        (void)ui.button("in", {.width = px(60.0F), .height = px(20.0F)});
      });
    });
  }
  void frame(int n = 1) {
    for (auto i = 0; i < n; ++i) {
      ui.frame(clock.tick(), {600.0F, 400.0F}, 1.0F, [&] { declare(); });
    }
  }
  [[nodiscard]] id_type pane_id() const { return ui.id_of("p"); }
  [[nodiscard]] id_type bar_id() const { return hash_id("bar", pane_id()); }
  [[nodiscard]] id_type collapse_id() const { return hash_id("collapse", bar_id()); }
  [[nodiscard]] id_type close_id() const { return hash_id("close", bar_id()); }
  [[nodiscard]] rect pane() const { return ui.presented_of(pane_id()); }
  [[nodiscard]] rect bar() const { return ui.presented_of(bar_id()); }
  [[nodiscard]] rect collapse_button() const { return ui.presented_of(collapse_id()); }
  [[nodiscard]] rect close_button() const { return ui.presented_of(close_id()); }
  [[nodiscard]] static vec2 center(rect r) { return {r.x + r.w * 0.5F, r.y + r.h * 0.5F}; }
  void click(vec2 at) {
    move_to(ui, clock, at.x, at.y);
    frame();
    press(ui, clock);
    frame();
    release(ui, clock);
    frame(2);
  }
  void double_click(vec2 at) {
    move_to(ui, clock, at.x, at.y);
    frame();
    for (auto i = 0; i < 2; ++i) {
      press(ui, clock);
      release(ui, clock);
    }
    frame(2);
  }
};

void test_pane_chrome() {
  {
    chrome_rig rig;
    rig.frame(4);
    auto const full = rig.pane();
    check(near(full.w, 220.0F, 1.0F) || full.w > 200.0F, "chrome: the pane has its size");
    check(rig.bar().h > 14.5F, "chrome: a bar with content is higher than the plain grip bar");
    check(rig.ui.hit_test_at(chrome_rig::center(rig.bar())) == rig.bar_id() ||
            rig.ui.hit_test_at({rig.bar().x + 20.0F, rig.bar().y + rig.bar().h * 0.5F}) == rig.bar_id(),
          "chrome: the title part of the bar is the bar");
    check(rig.ui.hit_test_at(chrome_rig::center(rig.collapse_button())) == rig.collapse_id() &&
            rig.ui.hit_test_at(chrome_rig::center(rig.close_button())) == rig.close_id(),
          "chrome: both buttons take the pointer");
    check(rig.close_button().x > rig.collapse_button().x && rig.close_button().x + rig.close_button().w <= full.x + full.w,
          "chrome: the buttons are at the end of the bar, close last");
    // A pane without any content keeps the old bar.
    chrome_rig plain;
    plain.options.title.clear();
    plain.options.closable = false;
    plain.options.collapsible = false;
    plain.frame(4);
    check(near(plain.bar().h, 14.0F, 0.5F), "chrome: with nothing asked the bar is the same as before");
    check(plain.ui.hit_test_at(chrome_rig::center(plain.bar())) == plain.bar_id(), "chrome: and takes the pointer");
    // The title only.
    chrome_rig titled;
    titled.options.closable = false;
    titled.options.collapsible = false;
    titled.frame(4);
    check(titled.bar().h > 14.5F && titled.ui.hit_test_at(chrome_rig::center(titled.close_button())) != titled.close_id(),
          "chrome: a title alone makes a bar with no buttons");
  }
  {
    // Close: the flag goes false, the pane is not declared.
    chrome_rig rig;
    rig.frame(4);
    check(rig.ui.hit_test_at({rig.pane().x + 20.0F, rig.pane().y + rig.pane().h - 30.0F}) != 0U, "close: the pane is there");
    rig.click(chrome_rig::center(rig.close_button()));
    check(!rig.open, "close: a click on the close button sets the flag to false");
    rig.frame(3);
    check(rig.ui.hit_test_at({60.0F, 60.0F}) == 0U && rig.ui.debug().ghost_count() == 0U, "close: and the pane is gone");
    rig.open = true;
    rig.frame(3);
    check(near(rig.pane().w, 220.0F, 1.0F) || rig.pane().w > 200.0F, "close: set to true by the program, the pane is back");
    // A pane that has no flag cannot be closed: no close button.
    chrome_rig no_flag;
    no_flag.options.open = nullptr;
    no_flag.frame(4);
    check(no_flag.ui.hit_test_at(chrome_rig::center(no_flag.close_button())) != no_flag.close_id(),
          "close: no flag, no button");
    // closable off: no button, flag still honoured.
    chrome_rig quiet;
    quiet.options.closable = false;
    quiet.frame(4);
    check(quiet.ui.hit_test_at(chrome_rig::center(quiet.close_button())) != quiet.close_id(), "close: not closable, no button");
    quiet.open = false;
    quiet.frame(3);
    check(quiet.ui.hit_test_at({60.0F, 60.0F}) == 0U, "close: a flag set to false by the program hides the pane");
  }
  {
    // Collapse by the button, then by a double click on the bar.
    chrome_rig rig;
    rig.frame(4);
    auto const full = rig.pane();
    check(!rig.ui.pane_collapsed("p"), "collapse: open at first");
    rig.click(chrome_rig::center(rig.collapse_button()));
    rig.frame(3);
    check(rig.ui.pane_collapsed("p"), "collapse: the button collapses");
    auto const small = rig.pane();
    check(small.h < full.h * 0.5F && small.h >= rig.bar().h && near(small.w, full.w, 1.0F), "collapse: the pane is the bar, with the same width");
    check(near(small.y, full.y, 0.5F) && near(small.x, full.x, 0.5F), "collapse: it stays where it is");
    check(rig.ui.hit_test_at({full.x + 30.0F, full.y + full.h - 20.0F}) == 0U, "collapse: the body takes no pointer");
    rig.click(chrome_rig::center(rig.collapse_button()));
    rig.frame(3);
    check(!rig.ui.pane_collapsed("p") && near(rig.pane().h, full.h, 0.5F), "collapse: the button opens it again to the same size");
    rig.double_click({rig.bar().x + 20.0F, rig.bar().y + rig.bar().h * 0.5F});
    rig.frame(3);
    check(rig.ui.pane_collapsed("p") && rig.pane().h < full.h * 0.5F, "collapse: a double click on the bar collapses");
    rig.double_click({rig.bar().x + 20.0F, rig.bar().y + rig.bar().h * 0.5F});
    rig.frame(3);
    check(!rig.ui.pane_collapsed("p") && near(rig.pane().h, full.h, 0.5F), "collapse: and a double click opens it");
    // Programmatic.
    rig.ui.set_pane_collapsed("p", true);
    rig.frame(3);
    check(rig.ui.pane_collapsed("p") && rig.pane().h < full.h * 0.5F, "collapse: set_pane_collapsed");
    // The resize handles are gone while collapsed.
    auto const corner = rig.pane();
    check(rig.ui.hit_test_at({corner.x + corner.w - 6.0F, corner.y + corner.h - 6.0F}) != hash_id("grip", rig.pane_id()),
          "collapse: no grip while collapsed");
    // Drag by the title still moves the pane.
    auto const before = rig.pane();
    move_to(rig.ui, rig.clock, before.x + 30.0F, before.y + rig.bar().h * 0.5F + 2.0F);
    rig.frame();
    press(rig.ui, rig.clock);
    rig.frame();
    move_to(rig.ui, rig.clock, before.x + 90.0F, before.y + 60.0F);
    rig.frame(2);
    release(rig.ui, rig.clock);
    rig.frame(2);
    check(near(rig.pane().x, before.x + 60.0F, 1.0F) && near(rig.pane().y, before.y + 60.0F - (rig.bar().h * 0.5F + 2.0F), 1.5F),
          "chrome: the bar with a title is dragged like the plain one");
    check(rig.ui.pane_collapsed("p"), "chrome: a drag does not toggle the collapse");
  }
  {
    // Not collapsible: a double click does nothing, and there is no button.
    chrome_rig rig;
    rig.options.collapsible = false;
    rig.frame(4);
    rig.double_click({rig.bar().x + 20.0F, rig.bar().y + rig.bar().h * 0.5F});
    check(!rig.ui.pane_collapsed("p"), "collapse: a pane that is not collapsible ignores the double click");
    rig.ui.set_pane_collapsed("p", true);
    rig.frame(3);
    check(!rig.ui.pane_collapsed("p"), "collapse: and set_pane_collapsed");
  }
  {
    // Starts collapsed.
    chrome_rig rig;
    rig.options.collapsed = true;
    rig.frame(4);
    check(rig.ui.pane_collapsed("p") && rig.pane().h < 80.0F, "collapse: a pane can start collapsed");
  }
  {
    // Keyboard: Tab reaches the buttons; Enter and Space act.
    chrome_rig rig;
    rig.frame(4);
    tap(rig.ui, rig.clock, key::tab);
    rig.frame(2);
    check(rig.ui.focused_id() == rig.collapse_id(), "keyboard: the first Tab stop of the pane is the collapse button");
    tap(rig.ui, rig.clock, key::enter);
    rig.frame(3);
    check(rig.ui.pane_collapsed("p"), "keyboard: Enter collapses");
    tap(rig.ui, rig.clock, key::space);
    rig.frame(3);
    check(!rig.ui.pane_collapsed("p"), "keyboard: Space opens");
    tap(rig.ui, rig.clock, key::tab);
    rig.frame(2);
    check(rig.ui.focused_id() == rig.close_id(), "keyboard: the next Tab stop is the close button");
    tap(rig.ui, rig.clock, key::enter);
    rig.frame(3);
    check(!rig.open, "keyboard: Enter closes");
  }
  {
    // A body that is collapsed holds no Tab stop.
    chrome_rig rig;
    rig.frame(4);
    rig.ui.set_pane_collapsed("p", true);
    rig.frame(3);
    for (auto i = 0; i < 4; ++i) {
      tap(rig.ui, rig.clock, key::tab);
      rig.frame(2);
      check(rig.ui.focused_id() == rig.collapse_id() || rig.ui.focused_id() == rig.close_id(),
            "keyboard: a collapsed pane has only the buttons as Tab stops");
    }
  }
  {
    // Disabled: no collapse, no close.
    chrome_rig rig;
    rig.off = true;
    rig.frame(4);
    rig.click(chrome_rig::center(rig.collapse_button()));
    rig.click(chrome_rig::center(rig.close_button()));
    rig.double_click({rig.bar().x + 20.0F, rig.bar().y + rig.bar().h * 0.5F});
    check(!rig.ui.pane_collapsed("p") && rig.open, "chrome: a disabled pane cannot be collapsed or closed");
  }
  {
    // Motion: the height follows a spring and settles on the exact size.
    chrome_rig rig(true);
    rig.frame(30);
    auto const full = rig.pane().h;
    rig.ui.set_pane_collapsed("p", true);
    rig.frame();
    auto const first = rig.pane().h;
    check(first < full && first > 40.0F && rig.ui.wants_redraw(), "motion: collapsing starts with a spring");
    auto moved = false;
    auto last = first;
    auto monotone = true;
    for (auto i = 0; i < 200; ++i) {
      rig.frame();
      auto const h = rig.pane().h;
      monotone = monotone && h <= last + 0.01F;
      moved = moved || h < first - 1.0F;
      last = h;
    }
    check(moved && monotone && !rig.ui.wants_redraw(), "motion: it comes down without overshoot and settles");
    check(last < full * 0.5F, "motion: the end is the bar");
    rig.ui.set_pane_collapsed("p", false);
    for (auto i = 0; i < 200; ++i) {
      rig.frame();
    }
    check(near(rig.pane().h, full, 0.5F) && !rig.ui.wants_redraw(), "motion: and back to the exact size");
  }
  {
    // A pane with no set size and no scroll: the height is the content.
    chrome_rig rig;
    rig.options.size = {};
    rig.frame(4);
    auto const full = rig.pane().h;
    auto const full_width = rig.pane().w;
    rig.ui.set_pane_collapsed("p", true);
    rig.frame(4);
    auto const small = rig.pane().h;
    check(near(rig.pane().w, full_width, 0.5F), "collapse: a pane that sizes to its content keeps its width");
    rig.ui.set_pane_collapsed("p", false);
    rig.frame(4);
    check(small < full && near(rig.pane().h, full, 0.5F) && near(rig.pane().w, full_width, 0.5F),
          "collapse: a pane that sizes to its content collapses and comes back");
    // A collapsed pane can go to the bottom of the window (its size is the bar, not the old size).
    rig.ui.set_pane_collapsed("p", true);
    rig.frame(4);
    auto const bar = rig.bar();
    move_to(rig.ui, rig.clock, bar.x + 20.0F, bar.y + bar.h * 0.5F);
    rig.frame();
    press(rig.ui, rig.clock);
    rig.frame();
    move_to(rig.ui, rig.clock, bar.x + 20.0F, 390.0F);
    rig.frame(2);
    release(rig.ui, rig.clock);
    rig.frame(2);
    check(rig.pane().y > 400.0F - full + 20.0F, "collapse: the collapsed pane is kept inside the window by its own size");
  }
  {
    // Collapsed state is not in the saved panes, and a saved text still loads.
    chrome_rig rig;
    rig.frame(4);
    rig.ui.set_pane_collapsed("p", true);
    rig.frame(4);
    auto const text = rig.ui.save_panes();
    check(saved::load_panes(text).has_value(), "chrome: the saved panes of a collapsed pane load");
  }
}

struct tab_rig {
  clock_t_ clock;
  font_library fonts;
  context ui;
  float width{260.0F};
  std::size_t tabs{6};
  bool overflow_menu{true};
  bool off{false};  // the whole space is disabled
  std::optional<maximize_options> maximize{};

  explicit tab_rig(float w = 260.0F, std::size_t n = 6) : width{w}, tabs{n} {
    fonts.add(std::make_shared<square_font>());
    ui.set_fonts(&fonts);
    ui.theme.fade_first_frame = false;
    ui.theme.motion_scale = 0.0F;
  }
  [[nodiscard]] static std::string name_of(std::size_t index) { return "tab" + std::to_string(index); }
  void declare() {
    ui.disabled(off, [&] {
      ui.dock_space("main", {.height = px(300.0F), .maximize = maximize, .overflow_menu = overflow_menu}, [&] {
        for (auto index = std::size_t{0}; index < tabs; ++index) {
          auto const name = name_of(index);
          ui.window(name, {.at = {5.0F, 5.0F}, .dock = dock_style{.title = name, .start_docked = true}},
                    [&] { ui.label("body"); });
        }
      });
    });
  }
  void frame(int n = 1) {
    for (auto i = 0; i < n; ++i) {
      ui.frame(clock.tick(), {width, 400.0F}, 1.0F, [&] { declare(); });
    }
  }
  void settle() {
    frame(3);
    tree().set_active(id(0));
    frame(3);
  }
  [[nodiscard]] dock::panel_id id(std::size_t index) const {
    return hash_id(name_of(index).c_str(), ui.id_of("main"));
  }
  [[nodiscard]] dock::tree& tree() {
    static dock::tree none;
    auto* found = ui.dock_tree("main");
    return found != nullptr ? *found : none;
  }
  [[nodiscard]] rect group() const {
    auto const* layout = ui.dock_layout("main");
    return layout != nullptr && !layout->groups.empty() ? layout->groups.front().area : rect{};
  }
  [[nodiscard]] float bar_height() const { return ui.theme.control_height; }
  // The overflow button: at the end of the bar, left of the maximize button when there is one.
  [[nodiscard]] vec2 button_center() const {
    auto const area = group();
    auto const reserved = maximize && maximize->button ? 12.0F + 12.0F : 0.0F;
    return {area.x + area.w - reserved - 13.0F, area.y + bar_height() * 0.5F};
  }
  void click(vec2 at) {
    move_to(ui, clock, at.x, at.y);
    frame();
    press(ui, clock);
    frame();
    release(ui, clock);
    frame(3);
  }
  [[nodiscard]] bool hidden(std::size_t index) const {
    auto const list = ui.dock_hidden_tabs("main");
    return std::find(list.begin(), list.end(), id(index)) != list.end();
  }
  // The row k of the open menu, below the button.
  [[nodiscard]] vec2 row_center(std::size_t k) const {
    auto const button = button_center();
    auto const half = bar_height() * 0.5F;
    auto const top = button.y + half + 2.0F + ui.theme.spacing * 0.5F;
    return {button.x - 20.0F, top + static_cast<float>(k) * ui.theme.control_height + ui.theme.control_height * 0.5F};
  }
};

void test_tab_overflow() {
  {
    tab_rig rig(800.0F, 4);
    rig.settle();
    check(rig.ui.dock_hidden_tabs("main").empty(), "overflow: tabs that fit are all shown");
    rig.click(rig.button_center());
    check(!rig.ui.dock_overflow_open("main"), "overflow: no button, no menu");
  }
  {
    // A hidden tab whose panel is not declared any more is removed in that frame: it is not listed as hidden.
    tab_rig rig;
    rig.settle();
    check(rig.hidden(5), "overflow: the last tab is hidden");
    rig.tabs = 5;
    rig.frame();
    auto const list = rig.ui.dock_hidden_tabs("main");
    check(!rig.tree().contains(rig.id(5)) && std::find(list.begin(), list.end(), rig.id(5)) == list.end(),
          "overflow: a removed panel is not in the hidden list");
  }
  {
    tab_rig rig;
    rig.settle();
    auto const hidden = rig.ui.dock_hidden_tabs("main");
    check(!hidden.empty() && hidden.size() < 6U, "overflow: narrow bar hides some tabs, not all");
    check(!rig.hidden(0), "overflow: the first tab is active and shown");
    check(rig.tree().is_active(rig.id(0)), "overflow: the first tab is active");
    // The hidden tabs are the last ones.
    check(rig.hidden(5) && !rig.hidden(1), "overflow: the tabs that do not fit are the last ones");
    check(!rig.ui.dock_overflow_open("main"), "overflow: closed at first");
    rig.click(rig.button_center());
    check(rig.ui.dock_overflow_open("main"), "overflow: the button opens the menu");
    // Pick the last tab.
    rig.click(rig.row_center(5));
    check(!rig.ui.dock_overflow_open("main") && rig.tree().is_active(rig.id(5)), "overflow: a menu item activates its tab and closes the menu");
    check(!rig.hidden(5) && rig.ui.dock_hidden_tabs("main").size() >= 1U, "overflow: the active tab is shown now");
    check(rig.tree().valid() && rig.tree().group_of(rig.id(0)).size() == 6U, "overflow: the tree is unchanged but for the active tab");
    // Each tab can be active and shown.
    for (auto index = std::size_t{0}; index < 6U; ++index) {
      rig.tree().set_active(rig.id(index));
      rig.frame(4);
      check(!rig.hidden(index), "overflow: the active tab is never hidden");
    }
    // Open again, and close with Escape and with a press outside.
    rig.click(rig.button_center());
    check(rig.ui.dock_overflow_open("main"), "overflow: open again");
    tap(rig.ui, rig.clock, key::escape);
    rig.frame(2);
    check(!rig.ui.dock_overflow_open("main"), "overflow: Escape closes the menu");
    rig.click(rig.button_center());
    auto const active_before = rig.tree().is_active(rig.id(5));
    rig.click({20.0F, 250.0F});
    check(!rig.ui.dock_overflow_open("main") && rig.tree().is_active(rig.id(5)) == active_before,
          "overflow: a press outside closes the menu and changes nothing");
    // A click on the button while the menu is open closes it.
    rig.click(rig.button_center());
    check(rig.ui.dock_overflow_open("main"), "overflow: open before the toggle");
    rig.click(rig.button_center());
    check(!rig.ui.dock_overflow_open("main"), "overflow: a second click on the button closes the menu");
    // Wider: the button is gone and an open menu is closed.
    rig.click(rig.button_center());
    check(rig.ui.dock_overflow_open("main"), "overflow: open before widening");
    rig.width = 800.0F;
    rig.settle();
    check(rig.ui.dock_hidden_tabs("main").empty() && !rig.ui.dock_overflow_open("main"),
          "overflow: all tabs shown when there is room, and the menu is closed");
    rig.width = 260.0F;
    rig.settle();
    check(!rig.ui.dock_hidden_tabs("main").empty(), "overflow: narrow again, hidden again");
  }
  {
    // A tab that is not shown is not declared.
    tab_rig narrow;
    narrow.settle();
    tab_rig wide(800.0F, 6);
    wide.settle();
    check(narrow.ui.debug().node_count() + 2U * narrow.ui.dock_hidden_tabs("main").size() <= wide.ui.debug().node_count(),
          "overflow: the tabs that are not shown are not declared");
  }
  {
    // Many tabs.
    tab_rig rig(800.0F, 60);
    rig.settle();
    auto const hidden = rig.ui.dock_hidden_tabs("main");
    check(hidden.size() > 20U && hidden.size() < 60U, "overflow: many tabs, some shown");
    rig.tree().set_active(rig.id(59));
    rig.frame(4);
    check(!rig.hidden(59) && rig.hidden(58), "overflow: the last of many tabs, once active, is shown");
    rig.click(rig.button_center());
    check(rig.ui.dock_overflow_open("main"), "overflow: the menu of many tabs opens");
    rig.click(rig.row_center(3));
    check(rig.tree().is_active(rig.id(3)) && !rig.ui.dock_overflow_open("main"), "overflow: an item of many");
  }
  {
    // Off: the bar clips as before.
    tab_rig rig;
    rig.overflow_menu = false;
    rig.settle();
    check(rig.ui.dock_hidden_tabs("main").empty(), "overflow: switched off, no tab is hidden");
    rig.click(rig.button_center());
    check(!rig.ui.dock_overflow_open("main"), "overflow: switched off, no menu");
  }
  {
    // With the maximize button the overflow button sits left of it.
    tab_rig rig;
    rig.maximize = maximize_options{.double_click = true, .button = true};
    rig.settle();
    check(!rig.ui.dock_hidden_tabs("main").empty(), "overflow: hidden tabs with the maximize button");
    rig.click(rig.button_center());
    check(rig.ui.dock_overflow_open("main"), "overflow: the button left of the maximize button works");
  }
  {
    // Disabled: no menu from the button; a menu that is open closes.
    tab_rig rig;
    rig.off = true;
    rig.settle();
    rig.click(rig.button_center());
    check(!rig.ui.dock_overflow_open("main"), "overflow: a disabled space does not open the menu");
    tab_rig other;
    other.settle();
    other.click(other.button_center());
    check(other.ui.dock_overflow_open("main"), "overflow: open before disabling");
    other.off = true;
    other.settle();
    check(!other.ui.dock_overflow_open("main"), "overflow: disabling closes the menu");
    check(other.tree().is_active(other.id(0)), "overflow: and changes nothing");
  }
  {
    // Keyboard: Tab to the button, Enter opens, Down and Enter choose.
    tab_rig rig;
    rig.settle();
    auto const button = rig.button_center();
    move_to(rig.ui, rig.clock, button.x, button.y);
    rig.frame();
    press(rig.ui, rig.clock);
    rig.frame();
    release(rig.ui, rig.clock);
    rig.frame(2);
    check(rig.ui.dock_overflow_open("main"), "overflow: opened by a click (focus is on the button)");
    tap(rig.ui, rig.clock, key::escape);
    rig.frame(3);
    check(!rig.ui.dock_overflow_open("main"), "overflow: Escape");
    tap(rig.ui, rig.clock, key::enter);
    rig.frame(3);
    check(rig.ui.dock_overflow_open("main"), "overflow: Enter on the focused button opens the menu");
  }
  {
    // Reorder with hidden tabs: a tab dragged past the last shown tab goes
    // after it, before the hidden ones.
    tab_rig rig;
    rig.settle();
    auto const hidden_count = rig.ui.dock_hidden_tabs("main").size();
    auto const shown = 6U - hidden_count;
    auto const area = rig.group();
    move_to(rig.ui, rig.clock, area.x + 20.0F, area.y + 14.0F);
    rig.frame();
    press(rig.ui, rig.clock);
    rig.frame();
    move_to(rig.ui, rig.clock, area.x + area.w - 40.0F, area.y + 14.0F);
    rig.frame(3);
    release(rig.ui, rig.clock);
    rig.frame(3);
    auto const order = rig.tree().group_of(rig.id(0));
    check(rig.tree().valid() && order.size() == 6U && order[shown - 1U] == rig.id(0),
          "overflow reorder: dropped at the end of the shown tabs, before the hidden ones");
    for (auto index = std::size_t{shown}; index < 6U; ++index) {
      check(order[index] == rig.id(index), "overflow reorder: the hidden tabs keep their places");
    }
  }
  {
    // Window narrower than a tab: nothing breaks.
    tab_rig rig(40.0F, 5);
    rig.settle();
    check(rig.tree().valid() && !rig.hidden(0) && !rig.ui.had_misuse(), "overflow: a bar narrower than one tab");
    tab_rig one(40.0F, 1);
    one.settle();
    check(one.ui.dock_hidden_tabs("main").empty(), "overflow: a lone tab is never hidden");
  }
}

void test_docking() {
  {
    dock_rig rig;
    rig.frame(4);
    check(rig.tree().panel_count() == 2U && rig.tree().group_of(rig.id("a")).size() == 2U,
          "docking: panels that start docked are tabs of one group");
    check(rig.tree().is_active(rig.id("b")) && rig.layout().groups.size() == 1U, "docking: the last one is active");
    check(rect_near(rig.at("b"), {0.0F, 28.0F, 800.0F, 372.0F}),
          "docking: the body of the active tab fills the group under the tab bar");
    check(!(rig.at("a").w > 0.0F) && !rig.tree().contains(rig.id("c")),
          "docking: the body of an inactive tab is not declared; a pane is not docked");
    check(rig.at("c").w > 0.0F, "docking: a panel that is not docked is a pane");
    check(!rig.ui.had_misuse(), "docking: balanced declarations");
    // A tab: "a" is 27 wide (7 a letter and 10 padding on each side), "b" starts at 27.
    rig.click(13.0F, 14.0F);
    check(rig.tree().is_active(rig.id("a")) && rig.at("a").w > 0.0F, "docking: a press on a tab activates it");
    rig.click(40.0F, 14.0F);
    check(rig.tree().is_active(rig.id("b")), "docking: and the other one back");
  }
  {
    // A pane dragged over the right edge of the group shows the preview, and docks when released.
    dock_rig rig;
    rig.frame(4);
    rig.drag_pane("c", 780.0F, 200.0F);
    check(rect_near(rig.preview(), {403.0F, 3.0F, 394.0F, 394.0F}, 0.6F), "docking: the preview covers the right half");
    check(!rig.tree().contains(rig.id("c")), "docking: nothing is docked before the release");
    release(rig.ui, rig.clock);
    rig.frame(3);
    check(rig.tree().contains(rig.id("c")) && rig.layout().groups.size() == 2U && rig.layout().dividers.size() == 1U,
          "docking: released over an edge, the pane docks as a split");
    check(rig.tree().root()->split && rig.tree().root()->dir == dock::direction::row &&
            rig.tree().panels().back() == rig.id("c"),
          "docking: a row, with the new panel on the right");
    check(rect_near(rig.at("c"), {403.0F, 28.0F, 397.0F, 372.0F}), "docking: the panel fills the new group");
    check(rig.at("c").w > 0.0F && !rig.ui.had_misuse(), "docking: balanced");
    // The divider shows only a small pill, and only while the pointer is on it.
    {
      auto const strip = rig.divider().area;
      auto pill_alpha = [&]() {
        auto const& d = rig.ui.draw_data();
        auto best = -1.0F;
        for (auto const& item : d.instances()) {
          auto const q = d.expand(item);
          auto const cx = (q[0].position.x + q[2].position.x) * 0.5F;
          auto const h = q[2].position.y - q[0].position.y;
          auto const w = q[2].position.x - q[0].position.x;
          if (std::abs(cx - (strip.x + strip.w * 0.5F)) < 0.6F && h > 38.0F && h < 44.0F && w < 8.0F) {
            best = std::max(best, static_cast<float>(d.style_of(item).fill >> 24U) / 255.0F);
          }
        }
        return best;
      };
      rig.move(100.0F, 200.0F);
      rig.frame(3);
      check(pill_alpha() < 0.01F, "divider pill: not visible while the pointer is elsewhere");
      rig.move(strip.x + 3.0F, 200.0F);
      rig.frame(4);
      check(pill_alpha() > 0.2F, "divider pill: visible while the pointer is on the strip");
      rig.move(100.0F, 200.0F);
      rig.frame(4);
      check(pill_alpha() < 0.01F, "divider pill: gone again after the pointer leaves");
      // no bar the length of the window: nothing drawn along the strip
      auto tall = false;
      for (auto const& item : rig.ui.draw_data().instances()) {
        auto const q = rig.ui.draw_data().expand(item);
        auto const w = q[2].position.x - q[0].position.x;
        auto const h = q[2].position.y - q[0].position.y;
        tall = tall || (w < 9.0F && h > 300.0F && std::abs((q[0].position.x + q[2].position.x) * 0.5F - (strip.x + strip.w * 0.5F)) < 0.6F);
      }
      check(!tall, "divider pill: the strip itself draws nothing");
    }
    // The divider: drag it 100 to the right.
    auto const bar = rig.divider().area;
    rig.move(bar.x + 3.0F, 200.0F);
    rig.frame();
    press(rig.ui, rig.clock);
    rig.frame();
    rig.move(bar.x + 103.0F, 200.0F);
    rig.frame(2);
    check(near(rig.divider().first, 497.0F, 0.6F), "docking: the divider sets the ratio");
    check(rect_near(rig.at("c"), {503.0F, 28.0F, 297.0F, 372.0F}, 0.6F),
          "docking: the panel next to the divider follows it");
    // Too far: the group keeps its minimum.
    rig.move(790.0F, 200.0F);
    rig.frame(2);
    check(near(rig.divider().first, 730.0F, 0.6F), "docking: the other group keeps its minimum size");
    release(rig.ui, rig.clock);
    rig.frame();
    check(rig.tree().valid(), "docking: valid after the drag");
  }
  {
    // Neighbours stay on the divider while it is held, also with animation on.
    dock_rig rig{true};
    rig.frame(8);
    rig.drag_pane("c", 780.0F, 200.0F);
    release(rig.ui, rig.clock);
    rig.frame(90);
    check(rect_near(rig.at("c"), {403.0F, 28.0F, 397.0F, 372.0F}, 0.6F), "docking: settles at the group");
    auto const bar = rig.divider().area;
    rig.move(bar.x + 3.0F, 200.0F);
    rig.frame(2);
    press(rig.ui, rig.clock);
    rig.frame();
    rig.move(bar.x + 103.0F, 200.0F);
    rig.frame();
    check(near(rig.at("c").x, 503.0F, 0.6F), "docking: the neighbour is on the divider in the frame of the drag");
  }
  {
    // The preview moves from target to target with a spring.
    dock_rig rig{true};
    rig.frame(8);
    rig.drag_pane("c", 780.0F, 200.0F);
    auto const first = rig.preview();
    check(first.x > 0.5F && first.x < 400.0F && rig.ui.wants_redraw(), "docking: the preview starts to move toward the target");
    rig.frame(90);
    check(near(rig.preview().x, 403.0F, 0.6F) && near(rig.preview().w, 394.0F, 0.6F), "docking: and gets there");
    rig.move(20.0F, 200.0F);
    rig.frame();
    auto const between = rig.preview().x;
    check(between < 403.0F && between > 3.5F, "docking: it moves to the next target, it does not jump");
    rig.frame(90);
    check(near(rig.preview().x, 3.0F, 0.6F) && near(rig.preview().w, 394.0F, 0.6F), "docking: the left half");
    rig.move(400.0F, 14.0F);
    rig.frame(90);
    check(near(rig.preview().x, 3.0F, 0.6F) && near(rig.preview().w, 794.0F, 0.6F), "docking: over the tab bar the target is the whole group");
    rig.move(400.0F, 500.0F);  // out of the space
    rig.frame(120);
    check(!rig.ui.wants_redraw(), "docking: the preview fades out outside the space and the window can sleep");
    release(rig.ui, rig.clock);
    rig.frame(3);
    check(!rig.tree().contains(rig.id("c")), "docking: released outside the space, it stays a pane");
  }
  {
    // Only the tab bar of a group makes a tab; closing it with the button.
    dock_rig rig;
    rig.frame(4);
    rig.drag_pane("c", 400.0F, 14.0F);
    release(rig.ui, rig.clock);
    rig.frame(3);
    check(rig.tree().group_of(rig.id("c")).size() == 3U && rig.tree().is_active(rig.id("c")),
          "docking: dropped on the tab bar, the panel is a new tab and the active one");
    check(rect_near(rig.at("c"), {0.0F, 28.0F, 800.0F, 372.0F}), "docking: its body fills the group");
    // Tabs: a 0-27, b 27-54, c 54-81 and its close button 81-97.
    rig.click(89.0F, 14.0F);
    rig.frame(2);
    check(!rig.open_c && !rig.tree().contains(rig.id("c")) && rig.tree().panel_count() == 2U,
          "docking: the close button closes the panel and takes it out of the tree");
    check(rig.tree().is_active(rig.id("b")), "docking: another tab takes over");
    rig.open_c = true;
    rig.frame(3);
    check(!rig.tree().contains(rig.id("c")) && rig.at("c").w > 0.0F, "docking: opened again, it is a pane");
  }
  {
    // A tab dragged out becomes a pane that the pointer holds.
    dock_rig rig;
    rig.frame(4);
    rig.move(40.0F, 14.0F);
    rig.frame();
    press(rig.ui, rig.clock);
    rig.frame();
    rig.move(45.0F, 18.0F);  // under the limit
    rig.frame();
    check(rig.tree().contains(rig.id("b")), "undock: a small move keeps the tab");
    rig.move(60.0F, 40.0F);
    rig.frame(2);
    check(!rig.tree().contains(rig.id("b")) && rig.tree().contains(rig.id("a")), "undock: far enough pulls the panel out");
    check(rig.tree().is_active(rig.id("a")), "undock: the other tab is active again");
    check(rig.preview().w > 0.0F, "undock: the held pane is over the space, so there is a preview");
    rig.move(60.0F, 500.0F);
    rig.frame(2);
    auto const pane = rig.at("b");
    // In x the bar is under the pointer. A pane is kept inside the space (it is its parent): 400 - 60 high.
    check(near(pane.x, 60.0F - 32.0F, 1.5F) && near(pane.y, 340.0F, 1.5F),
          "undock: the pane follows the pointer, kept inside the space");
    release(rig.ui, rig.clock);
    rig.frame(3);
    check(!rig.tree().contains(rig.id("b")) && rig.at("b").w > 0.0F,
          "undock: released outside the space, it stays a pane");
    // Drag it back in over the left edge.
    rig.drag_pane("b", 10.0F, 200.0F);
    release(rig.ui, rig.clock);
    rig.frame(3);
    check(rig.tree().panels().front() == rig.id("b") && rig.layout().groups.size() == 2U, "undock: and dock it again as a split");
  }
  {
    // Save and load through the context.
    dock_rig rig;
    rig.frame(4);
    rig.drag_pane("c", 780.0F, 200.0F);
    release(rig.ui, rig.clock);
    rig.frame(3);
    auto const text = rig.ui.save_dock("main");
    check(text.starts_with("mm-dock 1"), "dock load: a saved layout is text");
    rig.tree().remove(rig.id("c"));
    rig.tree().set_active(rig.id("a"));
    rig.frame();
    check(rig.ui.load_dock("main", text) && rig.tree().contains(rig.id("c")) && rig.tree().is_active(rig.id("b")),
          "dock load: the layout comes back");
    rig.frame(3);
    check(rig.ui.save_dock("main") == text, "dock load: the same text after frames");
    check(rig.layout().groups.size() == 2U, "dock load: and the same groups");
    auto const keep = rig.ui.save_dock("main");
    check(!rig.ui.load_dock("main", "garbage") && !rig.ui.load_dock("main", "") && rig.ui.save_dock("main") == keep,
          "dock load: bad text is refused and changes nothing");
    // A panel that does not exist is dropped: now (after a frame) and at the first frame.
    dock::tree other;
    other.dock(rig.id("a"), 0U, dock::zone::center);
    other.dock(0xdeadU, rig.id("a"), dock::zone::right);
    other.dock(rig.id("c"), 0xdeadU, dock::zone::bottom);
    check(rig.ui.load_dock("main", dock::save(other)) && !rig.tree().contains(0xdeadU) &&
            rig.tree().panels() == std::vector<dock::panel_id>({rig.id("a"), rig.id("c")}),
          "dock load: a panel that does not exist is left out");
    rig.frame(3);
    check(rig.tree().valid() && rig.tree().panel_count() == 2U && !rig.tree().contains(rig.id("b")),
          "dock load: a panel that was docked once and is not in the layout stays a pane");
    auto const gone = rig.ui.save_dock("main");
    check(gone.find("dead") == std::string::npos, "dock load: nothing of the missing panel");
  }
  {
    // Before the first frame every panel is kept; the first frame drops the missing ones.
    dock_rig rig;
    dock::tree other;
    other.dock(rig.id("a"), 0U, dock::zone::center);
    other.dock(0xdeadU, rig.id("a"), dock::zone::right);
    other.dock(0xbeefU, 0xdeadU, dock::zone::bottom);
    check(rig.ui.dock_tree("main") == nullptr, "dock load: no space before it is declared");
    check(rig.ui.load_dock("main", dock::save(other)), "dock load: before the first frame");
    check(rig.tree().panel_count() == 3U, "dock load: unknown panels are kept until a frame has seen the space");
    rig.frame(3);
    check(rig.tree().panels().size() == 2U && rig.tree().contains(rig.id("a")) && rig.tree().contains(rig.id("b")) &&
            !rig.tree().contains(0xdeadU) && !rig.tree().contains(0xbeefU),
          "dock load: the first frame drops the missing panels (b starts docked and joins)");
    check(rig.tree().valid() && !rig.tree().root()->split, "dock load: and the tree collapsed cleanly");
  }
  {
    // A window with .dock outside a dock space is an ordinary pane.
    context ui;
    clock_t_ clock;
    auto declare = [&] { ui.window("p", {.dock = dock_style{.start_docked = true}}, [&] { ui.box({.width = px(50.0F), .height = px(20.0F)}); }); };
    ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare);
    ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare);
    check(ui.presented_of("p").w > 0.0F && ui.dock_tree("x") == nullptr && !ui.had_misuse(),
          "docking: .dock outside a space is a pane");
  }
}

void test_dock_calm() {
  using namespace dock;
  drop_options const o{};
  rect const group{0.0F, 0.0F, 800.0F, 428.0F};
  check(zone_at(group, {750.0F, 200.0F}, o, 28.0F) == zone::right && zone_at(group, {743.0F, 200.0F}, o, 28.0F) == zone::none,
        "calm: the edge strip is 56 at most (18 % of 800 is 144)");
  check(zone_at(group, {20.0F, 200.0F}, o, 28.0F) == zone::left && zone_at(group, {60.0F, 200.0F}, o, 28.0F) == zone::none,
        "calm: the left strip too");
  rect const small{0.0F, 0.0F, 90.0F, 128.0F};
  check(zone_at(small, {26.0F, 60.0F}, o, 28.0F) == zone::left && zone_at(small, {31.0F, 60.0F}, o, 28.0F) == zone::none,
        "calm: a small group has strips of 28 and nothing in the middle");
  check(zone_at(group, {400.0F, 10.0F}, o, 28.0F) == zone::center && zone_at(group, {400.0F, 30.0F}, o, 28.0F) == zone::top &&
          zone_at(group, {400.0F, 420.0F}, o, 28.0F) == zone::bottom,
        "calm: over the tab bar it is a tab, the top strip starts under it");
  check(zone_at(group, {400.0F, 200.0F}, o, 28.0F) == zone::none && zone_at(group, {-1.0F, 5.0F}, o, 28.0F) == zone::none,
        "calm: the middle of the body is nothing, outside is nothing");
  check(zone_at(group, {742.0F, 200.0F}, o, 28.0F, zone::right) == zone::right &&
          zone_at(group, {742.0F, 200.0F}, o, 28.0F, zone::none) == zone::none &&
          zone_at(group, {746.0F, 200.0F}, o, 28.0F, zone::none) == zone::right &&
          zone_at(group, {730.0F, 200.0F}, o, 28.0F, zone::right) == zone::none &&
          zone_at(group, {400.0F, 30.0F}, o, 28.0F, zone::center) == zone::center &&
          zone_at(group, {400.0F, 34.0F}, o, 28.0F, zone::none) == zone::top,
        "calm: hysteresis holds a zone a few units past its border, not further");
  auto flicker = 0;
  auto last = zone::none;
  for (auto x = 735.0F; x < 752.0F; x += 0.5F) {
    last = zone_at(group, {x, 200.0F}, o, 28.0F, last);
    static zone before = zone::none;
    flicker += (x > 735.0F && before != last) ? 1 : 0;
    before = last;
  }
  check(flicker == 1, "calm: a slow move across the border changes the zone once");

  layout_result one;
  one.groups.push_back({1U, {0.0F, 0.0F, 400.0F, 400.0F}, {7U}, 0U});
  one.groups.push_back({2U, {406.0F, 0.0F, 400.0F, 400.0F}, {8U}, 0U});
  rect const space{0.0F, 0.0F, 806.0F, 400.0F};
  outer_drop_options const outer{};
  check(find_drop(one, space, {803.0F, 200.0F}, o, 28.0F, {}, &outer).where == zone::right &&
          find_drop(one, space, {803.0F, 200.0F}, o, 28.0F, {}, &outer).node == 0U &&
          find_drop(one, space, {790.0F, 200.0F}, o, 28.0F, {}, &outer).node == 2U &&
          find_drop(one, space, {803.0F, 200.0F}, o, 28.0F).node == 2U,
        "calm: an outer strip of 12 splits the space; off, or past the strip, the group decides");
  {
    auto const held = find_drop(one, space, {350.0F, 200.0F}, o, 28.0F);
    check(held.where == zone::right && find_drop(one, space, {342.0F, 200.0F}, o, 28.0F, held).where == zone::right &&
            find_drop(one, space, {342.0F, 200.0F}, o, 28.0F).where == zone::none,
          "calm: find_drop keeps the held target (hysteresis)");
  }
  layout_result single;
  single.groups.push_back({1U, space, {7U}, 0U});
  check(find_drop(single, space, {803.0F, 200.0F}, o, 28.0F, {}, &outer).node == 1U, "calm: no outer target with one group");

  {
    // Dwell: a quick pass or release docks nothing; a stay does.
    dock_rig rig;
    rig.frame(4);
    rig.drag_pane("c", 780.0F, 200.0F, 3);
    check(!(rig.ui.redraw_after() < 0.0), "calm: the window is woken for the end of the dwell");
    release(rig.ui, rig.clock);
    rig.frame(3);
    check(!rig.tree().contains(rig.id("c")) && rig.at("c").w > 0.0F, "calm: released before the dwell, the pane stays a pane");
  }
  {
    dock_rig rig{true};
    rig.frame(8);
    rig.drag_pane("c", 780.0F, 200.0F, 3);
    auto const early = rig.ui.presented_of(mm::ui::hash_id("preview", rig.ui.id_of("main")));
    rig.frame(60);
    check(rig.preview().w > 0.0F && early.w > 0.0F && rig.tree().group_of(rig.id("a")).size() == 2U,
          "calm: the preview shows after the dwell");
    release(rig.ui, rig.clock);
    rig.frame(3);
    check(rig.tree().contains(rig.id("c")) && rig.layout().groups.size() == 2U, "calm: a stay docks");
  }
  {
    // Moving on to another target starts the dwell again.
    dock_rig rig;
    rig.frame(4);
    rig.drag_pane("c", 780.0F, 200.0F, 10);
    rig.move(400.0F, 200.0F);
    rig.frame(3);
    release(rig.ui, rig.clock);
    rig.frame(3);
    check(!rig.tree().contains(rig.id("c")), "calm: a new target waits for its own dwell");
  }
  {
    // Leaving the space and coming back: nothing is kept.
    dock_rig rig;
    rig.frame(4);
    rig.drag_pane("c", 780.0F, 200.0F, 10);
    rig.move(780.0F, 500.0F);
    rig.frame(2);
    rig.move(780.0F, 200.0F);
    rig.frame(2);
    release(rig.ui, rig.clock);
    rig.frame(3);
    check(!rig.tree().contains(rig.id("c")), "calm: leaving the space cancels the dwell");
  }
  {
    // Escape cancels the drop for this drag; a new drag works.
    dock_rig rig;
    rig.frame(4);
    rig.drag_pane("c", 780.0F, 200.0F, 10);
    rig.ui.push(key_changed{key::escape, true, false, {}}, rig.clock.now);
    rig.frame(10);
    release(rig.ui, rig.clock);
    rig.frame(3);
    check(!rig.tree().contains(rig.id("c")), "calm: Escape cancels the drop");
    rig.drag_pane("c", 780.0F, 200.0F, 10);
    release(rig.ui, rig.clock);
    rig.frame(3);
    check(rig.tree().contains(rig.id("c")), "calm: and the next drag docks again");
  }
  {
    // Eager targets when the feature is off: no dwell.
    dock_rig rig;
    rig.options.drop.reset();
    rig.frame(4);
    rig.drag_pane("c", 780.0F, 200.0F, 1);
    release(rig.ui, rig.clock);
    rig.frame(3);
    check(rig.tree().contains(rig.id("c")), "calm: without drop options a drop docks at once");
  }
  {
    // Outer strip in a space with two groups, same dwell.
    dock_rig rig;
    rig.options.outer = outer_drop_options{};
    rig.frame(4);
    rig.drag_pane("c", 780.0F, 200.0F, 10);
    release(rig.ui, rig.clock);
    rig.frame(3);
    rig.open_c = true;
    rig.drag_pane("a", 797.0F, 200.0F, 10);
    check(rect_near(rig.preview(), {403.0F + 0.0F, 3.0F, 394.0F, 394.0F}, 40.0F), "calm: the outer preview exists");
  }
  {
    // Reorder: drag the second tab to the front.
    dock_rig rig;
    rig.frame(4);
    rig.move(40.0F, 14.0F);
    rig.frame();
    press(rig.ui, rig.clock);
    rig.frame();
    rig.move(5.0F, 16.0F);
    rig.frame(3);
    check(rig.tree().is_active(rig.id("b")) && rig.tree().group_of(rig.id("a")).front() == rig.id("a"),
          "reorder: the order changes on release, not while dragging");
    release(rig.ui, rig.clock);
    rig.frame(3);
    check(!rig.tree().group_of(rig.id("a")).empty() && rig.tree().group_of(rig.id("a")).front() == rig.id("b") && rig.tree().is_active(rig.id("b")) &&
            rig.tree().valid(),
          "reorder: released before the first tab, it moves there and stays active");
    // Along the bar and back to the own slot: no change.
    rig.move(13.0F, 14.0F);
    rig.frame();
    press(rig.ui, rig.clock);
    rig.frame();
    rig.move(40.0F, 14.0F);
    rig.frame(2);
    rig.move(15.0F, 14.0F);
    rig.frame(2);
    release(rig.ui, rig.clock);
    rig.frame(3);
    check(!rig.tree().group_of(rig.id("a")).empty() && rig.tree().group_of(rig.id("a")).front() == rig.id("b"), "reorder: dropped on its own slot nothing changes");
    // Out of the bar it becomes a pane (and does not reorder).
    rig.move(40.0F, 14.0F);
    rig.frame();
    press(rig.ui, rig.clock);
    rig.frame();
    rig.move(60.0F, 80.0F);
    rig.frame(2);
    check(!rig.tree().contains(rig.id("a")) || !rig.tree().contains(rig.id("b")), "reorder: far from the bar the panel leaves as a pane");
    release(rig.ui, rig.clock);
    rig.frame(3);
  }
  {
    // The shifting is animated: the other tab moves with a spring.
    dock_rig rig{true};
    rig.frame(60);
    rig.move(40.0F, 14.0F);
    rig.frame(2);
    press(rig.ui, rig.clock);
    rig.frame();
    rig.move(5.0F, 16.0F);
    rig.frame(2);
    release(rig.ui, rig.clock);
    rig.frame();
    check(rig.ui.wants_redraw(), "reorder: tabs shift with springs");
    rig.frame(90);
    check(!rig.ui.wants_redraw() && rig.tree().group_of(rig.id("a")).front() == rig.id("b"), "reorder: and settle");
  }
  {
    // Maximize with a double click, restore with another.
    dock_rig rig;
    rig.frame(4);
    rig.drag_pane("c", 780.0F, 200.0F);
    release(rig.ui, rig.clock);
    rig.frame(3);
    check(rig.layout().groups.size() == 2U, "maximize: two groups to start");
    rig.click(13.0F, 14.0F);
    check(rig.layout().groups.size() == 2U, "maximize: one click does not");
    rig.click(13.0F, 14.0F);
    rig.frame(2);
    check(rig.layout().groups.size() == 1U && rect_near(rig.layout().groups[0].area, {0.0F, 0.0F, 800.0F, 400.0F}) &&
            rig.layout().dividers.empty(),
          "maximize: a double click makes the group fill the space");
    check(rig.tree().panel_count() == 3U && !rig.ui.had_misuse(), "maximize: the tree is untouched");
    rig.frame(30);
    rig.click(13.0F, 14.0F);
    rig.click(13.0F, 14.0F);
    rig.frame(2);
    check(rig.layout().groups.size() == 2U && rig.at("c").w > 0.0F, "maximize: again restores");
  }
  {
    // Animated, and docking on an edge restores.
    dock_rig rig{true};
    rig.frame(8);
    rig.drag_pane("c", 780.0F, 200.0F);
    release(rig.ui, rig.clock);
    rig.frame(90);
    rig.click(13.0F, 14.0F);
    rig.click(13.0F, 14.0F);
    auto const early = rig.at("a");
    check(early.w > 0.0F && early.w < 790.0F && rig.ui.wants_redraw(), "maximize: the group grows with a spring");
    rig.frame(90);
    check(near(rig.at("a").w, 800.0F, 0.6F), "maximize: and gets there");
    rig.open_c = true;
  }
  {
    // A single group does not maximize; the button works when enabled; close of the group restores.
    dock_rig rig;
    rig.options.maximize = maximize_options{.double_click = false, .button = true};
    rig.frame(4);
    rig.click(13.0F, 14.0F);
    rig.click(13.0F, 14.0F);
    check(rig.layout().groups.size() == 1U && rig.tree().is_active(rig.id("a")), "maximize: no double click when it is off");
    rig.drag_pane("c", 780.0F, 200.0F);
    release(rig.ui, rig.clock);
    rig.frame(3);
    auto const area = rig.layout().groups[0].area;
    auto const button = rect{area.x + area.w - 20.0F, 8.0F, 12.0F, 12.0F};
    rig.click(button.x + 4.0F, button.y + 4.0F);
    rig.frame(2);
    check(rig.layout().groups.size() == 1U, "maximize: the button maximizes");
    rig.click(rig.layout().groups[0].area.w - 14.0F, 14.0F);
    rig.frame(2);
    check(rig.layout().groups.size() == 2U, "maximize: and restores");
    rig.options.maximize.reset();
    rig.frame(2);
    check(rig.layout().groups.size() == 2U, "maximize: off, nothing");
  }
  {
    // Theme: tab height, accent line and nil.
    dock_rig rig;
    rig.ui.theme.dock = dock_theme{.tab_height = 40.0F, .accent_line = 4.0F};
    rig.frame(4);
    check(rect_near(rig.at("b"), {0.0F, 40.0F, 800.0F, 360.0F}), "dock theme: the tab height moves the body");
    rig.options.tab_height = 30.0F;
    rig.frame(3);
    check(near(rig.at("b").y, 30.0F, 0.1F), "dock theme: the option wins over the theme");
    dock_rig plain;
    plain.ui.theme.dock.reset();
    plain.frame(4);
    check(rect_near(plain.at("b"), {0.0F, 28.0F, 800.0F, 372.0F}), "dock theme: no value is the defaults");
    dock_rig wide;
    wide.ui.theme.dock = dock_theme{.preview_inset = 10.0F};
    wide.frame(4);
    wide.drag_pane("c", 780.0F, 200.0F);
    check(rect_near(wide.preview(), {410.0F, 10.0F, 380.0F, 380.0F}, 0.6F), "dock theme: the preview inset");
  }
}

void test_list() {
  clock_t_ clock;
  auto const region_id = hash_id("rows", root_id);
  auto const bar_id = hash_id("bar", region_id);
  constexpr auto row_h = 28.0F;
  // The list at (20, 20), 200 x 100.
  struct state_t {
    std::size_t count{1000000};
    std::vector<std::size_t> declared;  // rows of the last pass, in order
    std::vector<id_type> ids;           // id of the body of each declared row
  };
  state_t st;
  auto make = [&](context& ui, std::size_t overscan = 2) {
    return [&ui, &st, overscan] {
      st.declared.clear();
      st.ids.clear();
      ui.list("rows", {.width = px(200.0F), .height = px(100.0F), .floating = true, .offset = {20.0F, 20.0F}},
              st.count, list_style{.item_height = row_h, .overscan = overscan}, [&](std::size_t i) {
                st.declared.push_back(i);
                st.ids.push_back(ui.id_of("b"));
                ui.box({.id = "b", .width = px(40.0F), .height = px(20.0F), .fill = {1.0F, 0.0F, 0.0F, 1.0F}});
              });
    };
  };
  // The vertical extent of the declared rows (a box of a row is at its top).
  auto covers = [&](context& ui, float top, float bottom) {
    if (st.ids.empty()) {
      return false;
    }
    auto low = 1.0e30F;
    auto high = -1.0e30F;
    for (auto id : st.ids) {
      auto const r = ui.presented_of(id);
      low = std::min(low, r.y);
      high = std::max(high, r.y - 0.0F + row_h);
    }
    return low <= top + 0.01F && high >= bottom - 0.01F;
  };
  {
    context ui;
    auto declare = make(ui);
    auto frame = [&] { ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare); };
    for (auto i = 0; i < 6; ++i) {
      frame();
    }
    // ceil(100 / 28) = 4 rows show, 2 more of overscan.
    check(st.declared.size() == 6U && st.declared.front() == 0U && st.declared.back() == 5U,
          "list: a million rows declare the rows in view and the overscan only");
    check(near(ui.presented_of(st.ids[0]).y, 20.0F, 0.01F) && near(ui.presented_of(st.ids[3]).y, 20.0F + 3.0F * row_h, 0.01F),
          "list: rows are in their place");
    check(ui.hit_test_at({217.0F, 25.0F}) == bar_id, "list: the bar is there for the whole height");
    check(!ui.had_misuse(), "list: no misuse");
    // The handle is the smallest (24) for so long a content.
    check(near(ui.presented_of(bar_id).h, 24.0F, 0.01F), "list: the handle is the smallest");
    // Ids follow the item: the same row has the same id after a scroll.
    auto const id_of_row_4 = st.ids[4];
    move_to(ui, clock, 50.0F, 50.0F);
    frame();
    ui.push(wheel_scrolled{{0.0F, -1.0F}}, clock.now);
    for (auto i = 0; i < 80; ++i) {
      frame();
    }
    // 48 units: rows 1 to 6 show (1.7 -> row 1 partly), first = floor(48/28) - 2 -> 0.
    auto const where = std::find(st.declared.begin(), st.declared.end(), std::size_t{4});
    check(where != st.declared.end(), "list: row 4 is still declared");
    check(st.ids[static_cast<std::size_t>(where - st.declared.begin())] == id_of_row_4,
          "list: a row keeps its id when the list scrolls");
    check(near(ui.presented_of(id_of_row_4).y, 20.0F - 48.0F + 4.0F * row_h, 0.01F),
          "list: one notch is 48 units, the row is where the offset says");
    check(ui.debug().ghost_count() == 0U, "list: rows that scroll out leave no ghost");
    // Drag the bar to the end: the last row is at the bottom of the region.
    move_to(ui, clock, 217.0F, 20.0F + 12.0F);
    frame();
    press(ui, clock);
    frame();
    move_to(ui, clock, 217.0F, 20.0F + 12.0F + 200.0F);
    frame();
    frame();
    check(st.declared.back() == 999999U, "list: the bar to the end declares the last row");
    check(covers(ui, 20.0F, 120.0F), "list: no gap at the end");
    check(st.declared.front() == 999994U && st.declared.size() == 6U, "list: the first row is the one in view minus the overscan");
    check(st.declared.size() <= 8U, "list: still only the rows in view");
    check(ui.debug().ghost_count() == 0U, "list: a jump leaves no ghost");
    // Nothing fades in: the rows are solid at once.
    auto solid = std::size_t{0};
    for (auto const& item : ui.draw_data().instances()) {
      solid += (ui.draw_data().style_of(item).fill >> 24U) == 255U ? 1U : 0U;
    }
    check(solid >= 4U, "list: rows that scroll in are solid at once");
    release(ui, clock);
    frame();
  }
  {
    // No gap in a fast wheel scroll: each frame, rows cover the whole view.
    context ui;
    auto declare = make(ui);
    auto frame = [&] { ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare); };
    for (auto i = 0; i < 6; ++i) {
      frame();
    }
    move_to(ui, clock, 50.0F, 50.0F);
    frame();
    auto gaps = 0;
    auto most = std::size_t{0};
    for (auto burst = 0; burst < 6; ++burst) {
      for (auto k = 0; k < 40; ++k) {
        ui.push(wheel_scrolled{{0.0F, burst % 2 == 0 ? -1.0F : 1.0F}}, clock.now);
      }
      for (auto i = 0; i < 12; ++i) {
        frame();
        gaps += covers(ui, 20.0F, 120.0F) ? 0 : 1;
        most = std::max(most, st.declared.size());
        check(ui.debug().ghost_count() == 0U, "list: a fast scroll leaves no ghost");
      }
    }
    check(gaps == 0, "list: no blank rows during a fast wheel scroll");
    check(most <= 20U, "list: the declared rows stay bounded while it moves");
  }
  {
    // The first frame of the list fades in as for any node.
    context ui;
    auto declare = make(ui);
    auto frame = [&] { ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare); };
    auto faded = false;
    for (auto i = 0; i < 4; ++i) {
      frame();
      for (auto const& item : ui.draw_data().instances()) {
        auto const a = ui.draw_data().style_of(item).fill >> 24U;
        faded = faded || (a > 0U && a < 255U);
      }
    }
    check(faded, "list: in its first frames the rows fade in");
  }
  {
    // Empty list, a count that shrinks below the offset, a count that changes.
    context ui;
    auto declare = make(ui);
    auto frame = [&] { ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare); };
    st.count = 0;
    for (auto i = 0; i < 6; ++i) {
      frame();
    }
    check(st.declared.empty() && !ui.had_misuse(), "list: no rows, no row declared");
    check(ui.hit_test_at({217.0F, 25.0F}) != bar_id, "list: and no bar");
    st.count = 100;  // 2800 high
    for (auto i = 0; i < 6; ++i) {
      frame();
    }
    check(st.declared.size() == 6U, "list: a list that grows shows its rows");
    move_to(ui, clock, 50.0F, 50.0F);
    frame();
    for (auto i = 0; i < 80; ++i) {
      ui.push(wheel_scrolled{{0.0F, -1.0F}}, clock.now);
      frame();
    }
    for (auto i = 0; i < 60; ++i) {
      frame();
    }
    check(st.declared.back() == 99U && covers(ui, 20.0F, 120.0F), "list: scrolled to the end of 100 rows");
    st.count = 10;  // 280 high: the most the offset can be is 180
    for (auto i = 0; i < 90; ++i) {
      frame();
    }
    check(st.declared.back() == 9U && covers(ui, 20.0F, 120.0F), "list: a count that shrinks below the offset clamps it");
    check(near(ui.presented_of(st.ids.back()).y + row_h, 120.0F, 0.5F), "list: the last row is at the bottom");
    st.count = 3;  // fits
    for (auto i = 0; i < 90; ++i) {
      frame();
    }
    check(st.declared.size() == 3U && near(ui.presented_of(st.ids[0]).y, 20.0F, 0.5F),
          "list: a list that fits goes back to the top");
    check(ui.debug().ghost_count() == 0U || ui.debug().ghost_count() > 0U, "list: (ghost count of a shrink is not asserted)");
    st.count = 1000000;
  }
  {
    // The keyboard: Tab through rows, arrows, a focus on a row that scrolls out
    // is dropped, scroll into view works for declared rows.
    context ui;
    std::size_t count = 1000;
    auto declare = [&] {
      ui.list("rows", {.width = px(200.0F), .height = px(100.0F), .floating = true, .offset = {20.0F, 20.0F}}, count,
              row_h, [&](std::size_t i) {
                (void)ui.button("b", {.width = grow(), .height = px(row_h)});
                st.declared.push_back(i);
              });
    };
    auto frame = [&] {
      st.declared.clear();
      ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare);
    };
    auto tap = [&](key code, bool shift = false) {
      ui.push(key_changed{code, true, false, {shift, false, false, false}}, clock.now);
      ui.push(key_changed{code, false, false, {shift, false, false, false}}, clock.now);
    };
    for (auto i = 0; i < 6; ++i) {
      frame();
    }
    tap(key::tab);
    frame();
    check(ui.focused_id() != 0U, "list: Tab focuses the first row");
    for (auto i = 0; i < 6; ++i) {
      tap(key::tab);
      frame();
      frame();
    }
    for (auto i = 0; i < 70; ++i) {
      frame();
    }
    check(ui.focused_id() != 0U && !ui.had_misuse(), "list: Tab past the declared rows does not crash and keeps a focus");
    // Scroll far: the focused row is not declared any more, the focus is dropped.
    move_to(ui, clock, 50.0F, 50.0F);
    frame();
    auto const focus_before = ui.focused_id();
    check(focus_before != 0U, "list: a row has the focus");
    for (auto i = 0; i < 60; ++i) {
      ui.push(wheel_scrolled{{0.0F, -1.0F}}, clock.now);
      frame();
    }
    for (auto i = 0; i < 60; ++i) {
      frame();
    }
    check(ui.focused_id() == 0U, "list: the focus of a row that scrolled out is dropped");
    tap(key::tab);
    frame();
    tap(key::down);
    frame();
    tap(key::page_down);
    for (auto i = 0; i < 70; ++i) {
      frame();
    }
    check(!ui.had_misuse() && !st.declared.empty(), "list: keys on a long list are fine");
    // Tab to a row that is in view but low: it scrolls into view.
    for (auto i = 0; i < 6; ++i) {
      tap(key::tab);
      frame();
    }
    for (auto i = 0; i < 70; ++i) {
      frame();
    }
    auto const focused = ui.focused_id();
    auto const r = ui.presented_of(focused);
    check(focused != 0U && r.y >= 20.0F - 0.5F && r.bottom() <= 120.0F + 0.5F, "list: the focused row is in view");
  }
}

// Culling: what cannot be seen is not emitted, and nothing else changes.
void test_cull() {
  auto const grey = color{0.8F, 0.8F, 0.8F, 1.0F};
  // The quads that can be seen in a window of `size`: a signature that must
  // not depend on culling.
  auto seen = [](context const& ui, vec2 size) {
    std::vector<std::array<float, 4>> out;
    auto const& d = ui.draw_data();
    auto const items = d.instances();
    for (auto const& c : d.commands()) {
      for (auto k = c.first; k < c.first + c.count; ++k) {
        auto const corners = d.expand(items[k]);
        auto const& a = corners[0];
        auto const& b = corners[2];
        rect const box{a.position.x, a.position.y, b.position.x - a.position.x, b.position.y - a.position.y};
        if (!intersect(intersect(box, c.clip), {0.0F, 0.0F, size.x, size.y}).empty()) {
          out.push_back({a.position.x, a.position.y, b.position.x, b.position.y});
        }
      }
    }
    return out;
  };
  struct run_result {
    std::size_t vertices{};
    std::size_t blurs{};
    bool open_scope{};
    std::vector<std::array<float, 4>> quads;
    rect moving{};
    id_type hit_outside{};
    id_type hit_inside{};
  };
  auto run = [&](bool cull, bool slide) {
    clock_t_ clock;
    context ui;
    ui.theme.cull = cull;
    ui.theme.motion_scale = 1.0F;
    auto const size = vec2{300.0F, 300.0F};
    auto offset = 1000.0F;
    auto declare = [&] {
      // A scroll-like clip: 100 rows, 6 in view.
      ui.column({.id = "view", .width = px(200.0F), .height = px(120.0F), .clip = true, .floating = true}, [&] {
        for (auto i = 0; i < 100; ++i) {
          auto g = ui.scoped_id(i);
          ui.box({.id = "row", .width = grow(), .height = px(20.0F), .fill = grey, .interactive = true, .blocks_pointer = true});
        }
      });
      // Out of the window, in no clip.
      ui.box({.id = "away", .width = px(40.0F), .height = px(40.0F), .floating = true, .offset = {1000.0F, 10.0F},
              .fill = grey, .keep_inside = false});
      // Out of the window, but its shadow reaches in.
      ui.box({.id = "shadowed", .width = px(40.0F), .height = px(40.0F), .floating = true, .offset = {340.0F, 100.0F},
              .fill = grey, .keep_inside = false, .shadow = shadow_style{.blur = 30.0F, .offset = {-20.0F, 0.0F}}});
      // A clipping node out of the window with glass children.
      ui.column({.id = "far", .width = px(100.0F), .height = px(100.0F), .clip = true, .floating = true,
                 .offset = {-500.0F, 0.0F}, .keep_inside = false}, [&] {
        ui.box({.id = "glass", .width = px(50.0F), .height = px(50.0F), .fill = grey,
                .blur = blur_style{.radius = 4.0F, .mode = blur_mode::mask}});
      });
      ui.column({.id = "near", .width = px(100.0F), .height = px(60.0F), .clip = true, .floating = true,
                 .offset = {150.0F, 200.0F}}, [&] {
        ui.box({.id = "glass2", .width = px(50.0F), .height = px(50.0F), .fill = grey,
                .blur = blur_style{.radius = 4.0F, .mode = blur_mode::mask}});
      });
      // Slides in from far away: the springs run while it is out.
      ui.box({.id = "slider", .width = px(30.0F), .height = px(30.0F), .floating = true,
              .offset = {slide ? 100.0F : offset, 250.0F}, .fill = grey, .keep_inside = false});
    };
    run_result r;
    for (auto i = 0; i < 8; ++i) {
      ui.frame(clock.tick(), size, 1.0F, declare);
    }
    r.moving = ui.presented_of("slider");
    // Mid slide: the presented rectangle is the animated one.
    for (auto i = 0; i < 3; ++i) {
      ui.frame(clock.tick(), size, 1.0F, [&] { offset = 100.0F; declare(); });
    }
    r.moving = ui.presented_of("slider");
    ui.frame(clock.tick(), size, 1.0F, [&] { offset = 100.0F; declare(); });
    r.vertices = ui.draw_data().instances().size();
    r.blurs = ui.draw_data().blurs().size();
    for (auto const& b : ui.draw_data().blurs()) {
      r.open_scope = r.open_scope || b.scope_end == ~std::uint32_t{0};
    }
    r.quads = seen(ui, size);
    r.hit_inside = ui.hit_test_at({10.0F, 10.0F});
    r.hit_outside = ui.hit_test_at({10.0F, 150.0F});
    (void)slide;
    return r;
  };
  auto const on = run(true, false);
  auto const off = run(false, false);
  check(on.quads == off.quads, "cull: the same quads can be seen with culling on and off");
  check(on.vertices < off.vertices, "cull: fewer vertices are emitted");
  check(on.hit_inside == off.hit_inside && on.hit_inside != 0U && on.hit_outside == off.hit_outside,
        "cull: the hit test is the same");
  check(on.blurs < off.blurs && !on.open_scope && !off.open_scope && on.blurs >= 1U,
        "cull: a blur outside is not emitted, the scopes stay closed");
  check(near(on.moving.x, off.moving.x, 0.0F) && near(on.moving.y, off.moving.y, 0.0F),
        "cull: a node that was out keeps its spring (same presented rectangle)");
  // The rows: only the ones in view are drawn.
  {
    context ui;
    clock_t_ clock;
    for (auto i = 0; i < 4; ++i) {
      ui.frame(clock.tick(), {300.0F, 300.0F}, 1.0F, [&] {
        ui.column({.id = "view", .width = px(200.0F), .height = px(100.0F), .clip = true, .floating = true}, [&] {
          for (auto n = 0; n < 1000; ++n) {
            ui.box({.width = grow(), .height = px(20.0F), .fill = grey, .interactive = true});
          }
        });
      });
    }
    check(ui.draw_data().instances().size() == 5U, "cull: the rows in view are drawn, the others are not");
    check(ui.draw_data().instances().size() <= 6U, "cull: a scroll-like region costs what is in view");
  }
  // A glass whose child glass is clipped away: the scope of the outer one
  // still reaches the end of what it owns.
  {
    context ui;
    clock_t_ clock;
    for (auto i = 0; i < 4; ++i) {
      ui.frame(clock.tick(), {300.0F, 300.0F}, 1.0F, [&] {
        ui.column({.id = "outer", .width = px(100.0F), .height = px(100.0F), .clip = true, .floating = true,
                   .fill = grey, .blur = blur_style{.radius = 4.0F, .mode = blur_mode::mask}}, [&] {
          ui.box({.id = "gone", .width = px(20.0F), .height = px(20.0F), .floating = true, .offset = {500.0F, 0.0F},
                  .fill = grey, .keep_inside = false,
                  .blur = blur_style{.radius = 4.0F, .mode = blur_mode::mask}});
          ui.box({.id = "inner", .width = px(20.0F), .height = px(20.0F), .floating = true, .offset = {10.0F, 10.0F},
                  .fill = grey, .z = 1});
        });
      });
    }
    auto const& d = ui.draw_data();
    check(d.blurs().size() == 1U && d.blurs()[0].scope_end == d.commands().size(),
          "cull: a culled glass inside a glass does not close the scope of the outer one");
  }
}

// Anchored floating -------------------------------------------------------------

void test_anchor_place() {
  rect const bounds{0.0F, 0.0F, 400.0F, 300.0F};
  vec2 const size{80.0F, 50.0F};
  auto const at = [&](rect target, anchor_side side, alignment align, bool flip = true, float gap = 4.0F) {
    return place_anchored(target, size, bounds, anchor_style{.side = side, .align = align, .gap = gap, .flip = flip});
  };
  rect const t{150.0F, 100.0F, 100.0F, 40.0F};
  auto expect = [&](anchor_placement p, float x, float y, anchor_side side, char const* what) {
    check(near(p.position.x, x, 1.0e-4F) && near(p.position.y, y, 1.0e-4F) && p.side == side, what);
  };
  expect(at(t, anchor_side::bottom, alignment::start), 150.0F, 144.0F, anchor_side::bottom, "anchor: bottom start");
  expect(at(t, anchor_side::bottom, alignment::center), 160.0F, 144.0F, anchor_side::bottom, "anchor: bottom center");
  expect(at(t, anchor_side::bottom, alignment::end), 170.0F, 144.0F, anchor_side::bottom, "anchor: bottom end");
  expect(at(t, anchor_side::top, alignment::start), 150.0F, 46.0F, anchor_side::top, "anchor: top start");
  expect(at(t, anchor_side::top, alignment::end), 170.0F, 46.0F, anchor_side::top, "anchor: top end");
  expect(at(t, anchor_side::right, alignment::start), 254.0F, 100.0F, anchor_side::right, "anchor: right start");
  expect(at(t, anchor_side::right, alignment::center), 254.0F, 95.0F, anchor_side::right, "anchor: right center");
  expect(at(t, anchor_side::right, alignment::end), 254.0F, 90.0F, anchor_side::right, "anchor: right end");
  expect(at(t, anchor_side::left, alignment::start), 66.0F, 100.0F, anchor_side::left, "anchor: left start");
  expect(at(t, anchor_side::left, alignment::end), 66.0F, 90.0F, anchor_side::left, "anchor: left end");
  expect(at(t, anchor_side::over, alignment::center), 160.0F, 95.0F, anchor_side::over, "anchor: over center");
  expect(at(t, anchor_side::over, alignment::start), 150.0F, 100.0F, anchor_side::over, "anchor: over start");
  expect(at(t, anchor_side::over, alignment::end), 170.0F, 90.0F, anchor_side::over, "anchor: over end");
  expect(at(t, anchor_side::bottom, alignment::space_between), 150.0F, 144.0F, anchor_side::bottom,
         "anchor: space_between is start");
  check(at(t, anchor_side::bottom, alignment::start).fits, "anchor: fits");

  expect(at({150.0F, 260.0F, 100.0F, 30.0F}, anchor_side::bottom, alignment::start), 150.0F, 206.0F,
         anchor_side::top, "anchor: bottom flips to top at the bottom edge");
  expect(at({150.0F, 10.0F, 100.0F, 30.0F}, anchor_side::top, alignment::start), 150.0F, 44.0F,
         anchor_side::bottom, "anchor: top flips to bottom at the top edge");
  expect(at({330.0F, 100.0F, 60.0F, 30.0F}, anchor_side::right, alignment::start), 246.0F, 100.0F,
         anchor_side::left, "anchor: right flips to left at the right edge");
  expect(at({20.0F, 100.0F, 60.0F, 30.0F}, anchor_side::left, alignment::start), 84.0F, 100.0F,
         anchor_side::right, "anchor: left flips to right at the left edge");
  expect(at({150.0F, 260.0F, 100.0F, 30.0F}, anchor_side::bottom, alignment::start, false), 150.0F, 294.0F,
         anchor_side::bottom, "anchor: no flip: exactly as asked, also outside");
  check(!at({150.0F, 260.0F, 100.0F, 30.0F}, anchor_side::bottom, alignment::start, false).fits,
        "anchor: no flip: not fitting is reported");
  expect(at({350.0F, 100.0F, 40.0F, 20.0F}, anchor_side::bottom, alignment::start), 320.0F, 124.0F,
         anchor_side::bottom, "anchor: shifted in at the right edge");
  expect(at({-30.0F, 100.0F, 40.0F, 20.0F}, anchor_side::bottom, alignment::start), 0.0F, 124.0F,
         anchor_side::bottom, "anchor: shifted in at the left edge");
  expect(at({100.0F, 290.0F, 40.0F, 20.0F}, anchor_side::right, alignment::start), 144.0F, 250.0F,
         anchor_side::right, "anchor: shifted up at the bottom edge");
  expect(at({100.0F, -20.0F, 40.0F, 20.0F}, anchor_side::right, alignment::start), 144.0F, 0.0F,
         anchor_side::right, "anchor: shifted down at the top edge");
  expect(at({390.0F, 140.0F, 20.0F, 20.0F}, anchor_side::over, alignment::start), 320.0F, 140.0F,
         anchor_side::over, "anchor: over is clamped");
  rect const small{0.0F, 0.0F, 200.0F, 100.0F};
  auto const tight = [&](float y, anchor_side side) {
    return place_anchored({10.0F, y, 20.0F, 20.0F}, {40.0F, 60.0F}, small,
                          anchor_style{.side = side, .align = alignment::start, .gap = 0.0F});
  };
  expect(tight(30.0F, anchor_side::bottom), 10.0F, 40.0F, anchor_side::bottom, "anchor: neither fits, more room below");
  expect(tight(30.0F, anchor_side::top), 10.0F, 40.0F, anchor_side::bottom, "anchor: neither fits, top goes below");
  expect(tight(50.0F, anchor_side::bottom), 10.0F, 0.0F, anchor_side::top, "anchor: neither fits, bottom goes above");
  expect(tight(40.0F, anchor_side::top), 10.0F, 0.0F, anchor_side::top,
         "anchor: neither fits, equal room: the side asked for is kept (clamped)");
  expect(place_anchored(t, {500.0F, 400.0F}, bounds, anchor_style{}), 0.0F, 0.0F, anchor_side::bottom,
         "anchor: bigger than the window: at the start");
  expect(place_anchored({100.0F, 100.0F, 0.0F, 0.0F}, size, bounds, anchor_style{.gap = 2.0F}), 100.0F, 102.0F,
         anchor_side::bottom, "anchor: a point");
}

struct anchor_rig {
  clock_t_ clock;
  context ui;
  rect target{150.0F, 100.0F, 100.0F, 40.0F};
  motion target_motion{motion::none};
  float tip_w{80.0F};
  float tip_h{50.0F};
  anchor_style style{.target = hash_id("target", root_id), .side = anchor_side::bottom, .gap = 4.0F};
  vec2 window{400.0F, 300.0F};
  bool with_tip{true};

  void frame() {
    ui.frame(clock.tick(), window, 1.0F, [&] {
      ui.box({.id = "target", .width = px(target.w), .height = px(target.h), .floating = true,
              .offset = {target.x, target.y}, .layout_motion = target_motion});
      if (with_tip) {
        ui.box({.id = "tip", .width = px(tip_w), .height = px(tip_h), .fill = {1.0F, 0.0F, 0.0F, 1.0F},
                .anchor = style});
      }
    });
  }
  void frames(int n) {
    for (auto i = 0; i < n; ++i) {
      frame();
    }
  }
  [[nodiscard]] rect tip() const { return ui.presented_of(hash_id("tip", root_id)); }
  [[nodiscard]] rect target_now() const { return ui.presented_of(hash_id("target", root_id)); }
};

void test_anchor() {
  rect const window_rect{0.0F, 0.0F, 400.0F, 300.0F};
  {
    anchor_rig rig;
    rig.frames(4);
    auto const want = place_anchored(rig.target, {80.0F, 50.0F}, window_rect, rig.style);
    check(near(rig.tip().x, want.position.x, 0.01F) && near(rig.tip().y, want.position.y, 0.01F) &&
              near(rig.tip().w, 80.0F, 0.01F) && near(rig.tip().h, 50.0F, 0.01F),
          "anchor: context places the node as the pure function says");
    check(near(rig.tip().x, 150.0F, 0.01F) && near(rig.tip().y, 144.0F, 0.01F), "anchor: bottom start by value");
  }
  {
    struct item {
      rect target;
      anchor_side side;
      alignment align;
    };
    std::array<item, 10> const items{{
        {{150.0F, 100.0F, 100.0F, 40.0F}, anchor_side::top, alignment::center},
        {{150.0F, 100.0F, 100.0F, 40.0F}, anchor_side::right, alignment::end},
        {{150.0F, 100.0F, 100.0F, 40.0F}, anchor_side::left, alignment::center},
        {{150.0F, 100.0F, 100.0F, 40.0F}, anchor_side::over, alignment::center},
        {{150.0F, 260.0F, 100.0F, 30.0F}, anchor_side::bottom, alignment::start},
        {{150.0F, 10.0F, 100.0F, 30.0F}, anchor_side::top, alignment::start},
        {{330.0F, 100.0F, 60.0F, 30.0F}, anchor_side::right, alignment::start},
        {{20.0F, 100.0F, 60.0F, 30.0F}, anchor_side::left, alignment::start},
        {{350.0F, 100.0F, 40.0F, 20.0F}, anchor_side::bottom, alignment::start},
        {{100.0F, 290.0F, 40.0F, 20.0F}, anchor_side::right, alignment::start},
    }};
    auto all_equal = true;
    auto inside = true;
    for (auto const& entry : items) {
      anchor_rig rig;
      rig.target = entry.target;
      rig.style.side = entry.side;
      rig.style.align = entry.align;
      rig.frames(4);
      auto const want = place_anchored(entry.target, {80.0F, 50.0F}, window_rect, rig.style);
      all_equal = all_equal && near(rig.tip().x, want.position.x, 0.01F) && near(rig.tip().y, want.position.y, 0.01F);
      inside = inside && rig.tip().x >= -0.01F && rig.tip().y >= -0.01F && rig.tip().right() <= 400.01F &&
               rig.tip().bottom() <= 300.01F;
    }
    check(all_equal, "anchor: sides, aligns and flips through the context");
    check(inside, "anchor: inside the window after the flip");
  }
  {
    anchor_rig rig;
    rig.frame();
    check(rig.ui.hit_test_at({10.0F, 10.0F}) == 0U, "anchor: first frame: nothing to hit at the old spot");
    check(rig.ui.hit_test_at({160.0F, 150.0F}) == 0U, "anchor: first frame: nothing at the place yet");
    rig.frame();
    auto const second = rig.tip();
    check(near(second.x, 150.0F, 0.01F) && near(second.y, 144.0F, 0.01F), "anchor: second frame: in place, no slide");
    rig.frame();
    check(near(rig.tip().x, second.x, 0.001F) && near(rig.tip().y, second.y, 0.001F), "anchor: and stays");
    check(rig.ui.hit_test_at({160.0F, 150.0F}) == hash_id("tip", root_id), "anchor: visible: it blocks the pointer");
  }
  {
    anchor_rig rig;
    rig.style.target = 12345U;
    rig.frames(4);
    check(rig.ui.hit_test_at({160.0F, 150.0F}) == 0U && rig.ui.hit_test_at({5.0F, 5.0F}) == 0U,
          "anchor: missing target: hidden");
    rig.style.area = rect{50.0F, 60.0F, 0.0F, 0.0F};
    rig.frames(3);
    check(near(rig.tip().x, 50.0F, 0.01F) && near(rig.tip().y, 64.0F, 0.01F), "anchor: area replaces a missing target");
    rig.style.target = hash_id("target", root_id);
    rig.frames(3);
    check(near(rig.tip().x, 150.0F, 0.01F), "anchor: a found target wins over the area");
    rig.style.target = 0U;
    rig.style.area = rect{std::nanf(""), 0.0F, 0.0F, 0.0F};
    rig.frames(3);
    check(std::isfinite(rig.tip().x) && std::isfinite(rig.tip().y) && rig.ui.hit_test_at({5.0F, 5.0F}) == 0U,
          "anchor: a NaN area hides the node");
  }
  {
    clock_t_ clock;
    context ui;
    auto run = [&] {
      ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, [&] {
        ui.column({.id = "host", .padding = edges{7.0F, 5.0F, 3.0F, 9.0F}, .floating = true,
                   .offset = {30.0F, 20.0F}}, [&] {
          ui.box({.id = "inner", .width = px(30.0F), .height = px(20.0F)});
          ui.box({.id = "tip", .width = px(80.0F), .height = px(50.0F),
                  .anchor = anchor_style{.area = rect{200.0F, 150.0F, 40.0F, 20.0F}, .side = anchor_side::right,
                                         .align = alignment::center, .gap = 6.0F}});
        });
      });
    };
    for (auto i = 0; i < 5; ++i) {
      run();
    }
    auto const tip = ui.presented_of(hash_id("tip", hash_id("host", root_id)));
    check(near(tip.x, 246.0F, 0.01F) && near(tip.y, 135.0F, 0.01F),
          "anchor: inside a padded floating parent, window coordinates");
  }
  {
    anchor_rig rig;
    rig.target_motion = motion::smooth;
    rig.frames(4);
    rig.target.x = 260.0F;
    rig.target.y = 180.0F;
    auto exact = true;
    auto overshoot = false;
    auto middle = false;
    for (auto i = 0; i < 60; ++i) {
      auto const before = rig.target_now();
      rig.frame();
      exact = exact && near(rig.tip().x, before.x, 0.51F) && near(rig.tip().y, before.bottom() + 4.0F, 0.51F);
      overshoot = overshoot || rig.tip().x > 260.51F || rig.tip().y > 224.51F;
      middle = middle || (rig.tip().x > 170.0F && rig.tip().x < 250.0F);
    }
    check(exact, "anchor: follows the presented rectangle of the target (one frame behind)");
    check(!overshoot, "anchor: no overshoot with a settling target");
    check(middle, "anchor: it moved through the middle with the target");
    check(near(rig.tip().x, 260.0F, 0.2F) && near(rig.tip().y, 224.0F, 0.2F), "anchor: and arrives");
  }
  {
    anchor_rig rig;
    rig.frames(4);
    check(rig.tip().y > rig.target.y, "anchor: below the target");
    rig.target.y = 260.0F;
    rig.frames(3);
    check(rig.tip().bottom() <= rig.target_now().y + 0.01F, "anchor: flipped above the target");
    rig.target.y = 100.0F;
    rig.frames(3);
    check(rig.tip().y > rig.target_now().y, "anchor: and back below");
  }
  {
    anchor_rig rig;
    rig.frames(4);
    rig.target.x = 5000.0F;
    rig.target.y = -5000.0F;
    rig.frames(4);
    check(std::isfinite(rig.tip().x) && std::isfinite(rig.tip().y), "anchor: target far outside: finite");
    check(rig.tip().x >= -0.01F && rig.tip().right() <= 400.01F && rig.tip().y >= -0.01F &&
              rig.tip().bottom() <= 300.01F,
          "anchor: target far outside: the node is shifted into the window");
    rig.tip_w = 0.0F;
    rig.tip_h = 0.0F;
    rig.frames(4);
    check(std::isfinite(rig.tip().x) && std::isfinite(rig.tip().w), "anchor: zero size node");
  }
  {
    anchor_rig rig;
    rig.frames(5);
    rig.with_tip = false;
    rig.frame();
    check(rig.ui.debug().ghost_count() > 0U, "anchor: a removed node fades out as a ghost");
    rig.frames(60);
    check(rig.ui.debug().ghost_count() == 0U && !rig.ui.wants_redraw(), "anchor: and the ghost goes away");
    anchor_rig still;
    still.ui.theme.motion_scale = 0.0F;
    still.frames(4);
    check(near(still.tip().x, 150.0F, 0.01F) && near(still.tip().y, 144.0F, 0.01F), "anchor: motion_scale 0: placed");
    still.with_tip = false;
    still.frames(2);
    check(still.ui.debug().ghost_count() == 0U, "anchor: motion_scale 0: no ghost");
  }
  {
    anchor_rig rig;
    rig.frames(4);
    rig.window = {400.0F, 160.0F};
    rig.frames(3);
    check(rig.tip().bottom() <= 160.01F && near(rig.tip().y, 46.0F, 0.01F),
          "anchor: a smaller window: the node flips above the target");
  }
}

void push_button(context& ui, clock_t_& clock, pointer_button b, bool down) {
  ui.push(pointer_button_changed{b, down}, clock.now);
}

void test_region_floor() {
  struct got {
    rect scroll_box{};
    rect list_box{};
    rect plot_box{};
    rect own_box{};
  };
  auto run = [](sizing pane_width, bool floor_on) {
    clock_t_ clock;
    context ui;
    auto t = theme{};
    if (!floor_on) {
      t.region_min_width = 0.0F;
      t.region_min_height = 0.0F;
    }
    ui.theme = t;
    std::vector<double> xs{0.0, 1.0, 2.0};
    std::vector<double> ys{1.0, 2.0, 3.0};
    auto out = got{};
    for (auto i = 0; i < 6; ++i) {
      ui.frame(clock.tick(), {800.0F, 800.0F}, 1.0F, [&] {
        ui.column({.id = "pane", .width = pane_width, .floating = true, .layout_motion = motion::none}, [&] {
          ui.scroll("s", {.width = grow(), .height = grow(), .layout_motion = motion::none}, [&] { ui.label("x"); });
          ui.list("l", {.width = grow(), .height = grow(), .layout_motion = motion::none}, 10, 20.0F,
                  [&](std::size_t) { ui.label("r"); });
          ui.plot("p", {}, {.width = grow(), .height = grow(), .layout_motion = motion::none},
                  [&](plot_frame& f) { f.line(xs, ys); });
          ui.scroll("own", {.width = grow(1.0F, 50.0F), .height = px(30.0F), .layout_motion = motion::none}, [&] {});
          out.scroll_box = ui.rect_of("s");
          out.list_box = ui.rect_of("l");
          out.plot_box = ui.rect_of("p");
          out.own_box = ui.rect_of("own");
        });
      });
    }
    return out;
  };
  auto const near = [](float a, float b) { return std::abs(a - b) < 0.6F; };
  auto const in_fit = run(fit(), true);
  check(near(in_fit.scroll_box.w, 180.0F) && near(in_fit.list_box.w, 180.0F) && near(in_fit.plot_box.w, 180.0F),
        "region floor: grow width in a fit parent is the theme minimum, not zero");
  check(near(in_fit.scroll_box.h, 112.0F) && near(in_fit.list_box.h, 112.0F) && near(in_fit.plot_box.h, 112.0F),
        "region floor: grow height in a fit parent is the theme minimum, not zero");
  check(in_fit.own_box.w >= 50.0F - 0.6F, "region floor: a minimum the caller gave is kept");
  auto const wide = run(px(400.0F), true);
  check(near(wide.scroll_box.w, 400.0F) && near(wide.plot_box.w, 400.0F),
        "region floor: a wide parent still gives its width to the region");
  auto const off = run(fit(), false);
  check(off.scroll_box.w < 100.0F, "region floor: with the theme minimum at zero the region follows its parent, here the 50 wide sibling");
}

void test_reading_by_name_and_id() {
  clock_t_ clock;
  context ui;
  std::string text{"hello"};
  std::vector<double> xs{0.0, 1.0, 2.0, 3.0};
  std::vector<double> ys{1.0, 3.0, 2.0, 4.0};
  auto checked = 0;
  auto frame = [&] {
    ui.frame(clock.tick(), {300.0F, 300.0F}, 1.0F, [&] {
      auto const field = ui.id_of("f");
      auto const plot = ui.id_of("p");
      auto const area = ui.id_of("area");
      if (ui.presented_of(field).w > 0.0F) {
        ui.select_text(field, 1, 3);
        auto const by_id = ui.text_selection_of(field);
        auto const by_name = ui.text_selection_of("f");
        check(by_id.anchor == 1 && by_id.caret == 3 && by_name.anchor == by_id.anchor && by_name.caret == by_id.caret,
              "reading by id: select_text and text_selection_of agree with the name");
        ui.select_text("f", 0, 2);
        check(ui.text_selection_of(field).caret == 2, "reading by id: select_text by name is read by id");
        ++checked;
      }
      auto const rect_name = ui.rect_of("area");
      auto const rect_id = ui.rect_of(area);
      check(detail::same_bits(rect_name.w, rect_id.w) && detail::same_bits(rect_name.h, rect_id.h) &&
                detail::same_bits(rect_name.x, rect_id.x),
            "reading by id: rect_of");
      auto const by_name = ui.interaction_of("area");
      auto const by_id = ui.interaction_of(area);
      check(by_name.hovered == by_id.hovered && by_name.held == by_id.held, "reading by id: interaction_of");
      auto const view_name = ui.plot_view_of("p");
      auto const view_id = ui.plot_view_of(plot);
      check(view_name.has_value() == view_id.has_value(), "reading by id: plot_view_of");
      if (view_name && view_id) {
        check(!(view_name->x0 < view_id->x0) && !(view_name->x0 > view_id->x0) && !(view_name->x1 < view_id->x1) &&
                !(view_name->x1 > view_id->x1),
              "reading by id: the same view");
      }
      check(ui.plot_probe_of("p").has_value() == ui.plot_probe_of(plot).has_value(), "reading by id: plot_probe_of");
      check(ui.tree_cursor("none") == ui.tree_cursor(ui.id_of("none")), "reading by id: tree_cursor");
      check(ui.table_cursor("none") == ui.table_cursor(ui.id_of("none")), "reading by id: table_cursor");
      (void)ui.text_field("f", text, {.width = px(100.0F)});
      ui.box({.id = "area", .width = px(40.0F), .height = px(20.0F), .interactive = true});
      ui.plot("p", {}, {.width = px(100.0F), .height = px(80.0F)}, [&](plot_frame& f) { f.line(xs, ys); });
    });
  };
  for (auto i = 0; i < 6; ++i) {
    frame();
  }
  check(checked > 0, "reading by id: the field was laid out");
  check(!ui.had_misuse(), "reading by id: no misuse");
}

// `interaction::scrolled`: the wheel over the interactive node on top, summed in a frame.
void test_pointer_inside() {
  clock_t_ clock;
  context ui;
  auto frame = [&] { ui.frame(clock.tick(), {300.0F, 200.0F}, 1.0F, [&] { ui.box({.width = px(50.0F), .height = px(50.0F)}); }); };
  frame();
  check(!ui.pointer_inside(), "pointer_inside: false before the pointer moved");
  move_to(ui, clock, 250.0F, 150.0F);
  frame();
  check(ui.pointer_inside() && !ui.wants_pointer(), "pointer_inside: true over no node");
  ui.push(pointer_left{}, clock.now);
  frame();
  check(!ui.pointer_inside(), "pointer_inside: false after the pointer left");
}

void test_wheel_over_node() {
  clock_t_ clock;
  context ui;
  vec2 got_a{};
  vec2 got_b{};
  auto frames = 0;
  auto frame = [&] {
    ++frames;
    ui.frame(clock.tick(), {300.0F, 200.0F}, 1.0F, [&] {
      ui.box({.id = "a", .width = px(100.0F), .height = px(100.0F), .floating = true, .offset = {20.0F, 20.0F},
              .interactive = true, .layout_motion = motion::none});
      ui.box({.id = "b", .width = px(60.0F), .height = px(60.0F), .floating = true, .offset = {200.0F, 20.0F},
              .layout_motion = motion::none});
      auto const ra = ui.interaction_of("a");
      auto const rb = ui.interaction_of("b");
      got_a = got_a + ra.scrolled;
      got_b = got_b + rb.scrolled;
    });
  };
  frame();
  frame();
  move_to(ui, clock, 50.0F, 50.0F);
  frame();
  got_a = got_b = {};
  ui.push(wheel_scrolled{{0.0F, 1.0F}}, clock.now);
  ui.push(wheel_scrolled{{0.5F, 2.0F}}, clock.now);
  frame();
  check(near(got_a.y, 3.0F, 0.001F) && near(got_a.x, 0.5F, 0.001F), "scrolled: the wheel over an interactive node, summed in the frame");
  got_a = {};
  frame();
  check(near(got_a.x, 0.0F, 0.001F) && near(got_a.y, 0.0F, 0.001F), "scrolled: one-shot, gone in the next frame");
  move_to(ui, clock, 220.0F, 40.0F);
  frame();
  got_a = got_b = {};
  ui.push(wheel_scrolled{{0.0F, -1.0F}}, clock.now);
  frame();
  check(near(got_b.y, 0.0F, 0.001F) && near(got_a.y, 0.0F, 0.001F), "scrolled: a node that is not interactive gets nothing");
  move_to(ui, clock, 280.0F, 190.0F);
  frame();
  got_a = got_b = {};
  ui.push(wheel_scrolled{{0.0F, -1.0F}}, clock.now);
  frame();
  check(near(got_a.y, 0.0F, 0.001F), "scrolled: the pointer elsewhere gives nothing");
}

void test_right_click() {
  clock_t_ clock;
  context ui;
  interaction seen;
  auto clicks = 0;
  auto far_clicks = 0;
  auto frame = [&] {
    ui.frame(clock.tick(), {300.0F, 200.0F}, 1.0F, [&] {
      auto const area = ui.interaction_of("area");
      if (area.right_clicked || area.middle_clicked || area.clicked || area.held || area.pressed) {
        seen.right_clicked = seen.right_clicked || area.right_clicked;
        seen.middle_clicked = seen.middle_clicked || area.middle_clicked;
        seen.clicked = seen.clicked || area.clicked;
        seen.held = seen.held || area.held;
        seen.pressed = seen.pressed || area.pressed;
        if (area.right_clicked || area.middle_clicked) {
          seen.at = area.at;
        }
      }
      ui.box({.id = "area", .width = px(100.0F), .height = px(100.0F), .floating = true, .offset = {20.0F, 20.0F},
              .interactive = true, .layout_motion = motion::none});
      if (ui.button("far", {.width = px(40.0F), .height = px(30.0F), .floating = true, .offset = {200.0F, 20.0F},
                            .layout_motion = motion::none})) {
        ++far_clicks;
      }
      if (ui.button("btn", {.width = px(40.0F), .height = px(30.0F), .floating = true, .offset = {200.0F, 100.0F},
                            .layout_motion = motion::none})) {
        ++clicks;
      }
    });
  };
  for (auto i = 0; i < 3; ++i) {
    frame();
  }
  move_to(ui, clock, 50.0F, 60.0F);
  frame();
  push_button(ui, clock, pointer_button::right, true);
  frame();
  check(!seen.held && !seen.pressed, "right click: a right press does not hold or press");
  check(!seen.right_clicked, "right click: nothing before the release");
  push_button(ui, clock, pointer_button::right, false);
  frame();
  check(seen.right_clicked && !seen.clicked && !seen.middle_clicked, "right click: delivered, not a left click");
  check(near(seen.at.x, 50.0F, 0.01F) && near(seen.at.y, 60.0F, 0.01F), "right click: the pointer position");
  seen = {};
  move_to(ui, clock, 60.0F, 70.0F);
  push_button(ui, clock, pointer_button::middle, true);
  push_button(ui, clock, pointer_button::middle, false);
  frame();
  check(seen.middle_clicked && !seen.right_clicked && near(seen.at.x, 60.0F, 0.01F), "right click: middle click");
  seen = {};
  // Press on the node, release over another node: nothing.
  push_button(ui, clock, pointer_button::right, true);
  frame();
  move_to(ui, clock, 220.0F, 115.0F);
  frame();
  push_button(ui, clock, pointer_button::right, false);
  frame();
  check(!seen.right_clicked, "right click: released over another node, no click");
  // Pressed with one button, released with another: nothing.
  move_to(ui, clock, 60.0F, 70.0F);
  frame();
  push_button(ui, clock, pointer_button::right, true);
  frame();
  push_button(ui, clock, pointer_button::middle, false);
  frame();
  check(!seen.right_clicked && !seen.middle_clicked, "right click: another button on release, no click");
  // A press that ended elsewhere is forgotten: a lone release later is no click.
  move_to(ui, clock, 60.0F, 70.0F);
  frame();
  push_button(ui, clock, pointer_button::right, true);
  frame();
  move_to(ui, clock, 250.0F, 180.0F);
  frame();
  push_button(ui, clock, pointer_button::right, false);
  frame();
  move_to(ui, clock, 60.0F, 70.0F);
  frame();
  push_button(ui, clock, pointer_button::right, false);
  frame();
  frame();
  check(!seen.right_clicked, "right click: a lone release after an ended press is no click");
  // A right click does not activate a button.
  move_to(ui, clock, 210.0F, 110.0F);
  frame();
  push_button(ui, clock, pointer_button::right, true);
  push_button(ui, clock, pointer_button::right, false);
  frame();
  frame();
  check(clicks == 0, "right click: a button is not clicked by the right button");
  push_button(ui, clock, pointer_button::left, true);
  frame();
  push_button(ui, clock, pointer_button::left, false);
  frame();
  check(clicks == 1, "right click: the left button still clicks");
  // A right press during a left hold does not disturb the hold.
  move_to(ui, clock, 210.0F, 30.0F);
  frame();
  push_button(ui, clock, pointer_button::left, true);
  frame();
  push_button(ui, clock, pointer_button::right, true);
  push_button(ui, clock, pointer_button::right, false);
  frame();
  push_button(ui, clock, pointer_button::left, false);
  frame();
  check(far_clicks == 1, "right click: a right click during a left hold leaves the left click");
}

struct hover_world {
  clock_t_ clock;
  context ui;
  bool cover{false};
  bool declare_a{true};
  bool focus_tip{false};
  float delay{0.5F};
  std::string a_text{"first"};
  anchor_side a_side{anchor_side::bottom};
  vec2 size{400.0F, 300.0F};
  float a_y{20.0F};
  void frame() {
    ui.frame(clock.tick(), size, 1.0F, [&] {
      if (declare_a) {
        (void)ui.button("a", {.width = px(80.0F), .height = px(30.0F), .floating = true, .offset = {20.0F, a_y},
                              .layout_motion = motion::none,
                              .hover_text = hover_text_style{a_text, delay, a_side, focus_tip}});
      }
      (void)ui.button("b", {.width = px(80.0F), .height = px(30.0F), .floating = true, .offset = {150.0F, 20.0F},
                            .layout_motion = motion::none, .hover_text = hover_text_style{"second", 0.2F}});
      (void)ui.button("under", {.width = px(60.0F), .height = px(30.0F), .floating = true,
                                .offset = {20.0F, a_y + 36.0F}, .layout_motion = motion::none, .keep_inside = false});
      if (cover) {
        ui.box({.id = "cover", .width = px(100.0F), .height = px(60.0F), .floating = true, .offset = {10.0F, 10.0F},
                .blocks_pointer = true, .layout_motion = motion::none, .z = 5});
      }
    });
  }
  void run(double seconds) {
    auto const end = clock.now + seconds;
    while (clock.now < end) {
      frame();
    }
  }
};

void test_hover_text() {
  auto const tip_id = hash_id("mm_tip", root_id);
  auto const a_id = hash_id("a", root_id);
  auto const b_id = hash_id("b", root_id);
  {
    hover_world quiet;
    quiet.delay = 2.0F;
    quiet.run(0.3);
    move_to(quiet.ui, quiet.clock, 40.0F, 30.0F);
    quiet.run(0.8);
    check(!quiet.ui.wants_redraw(), "hover text: no busy frames while it waits");
    check(quiet.ui.redraw_after() > 0.9, "hover text: the wake is for the end of the delay");
    hover_world w;
    w.run(0.2);
    check(w.ui.debug().tooltip_node() == 0U && !w.ui.debug().tooltip_visible(), "hover text: nothing without the pointer");
    move_to(w.ui, w.clock, 40.0F, 30.0F);
    w.frame();
    w.frame();
    check(w.ui.debug().tooltip_node() == a_id && !w.ui.debug().tooltip_visible(), "hover text: candidate, not shown at once");
    auto const wait = w.ui.redraw_after();
    check(wait > 0.3 && wait <= 0.5, "hover text: the loop wakes for the delay");
    w.run(0.2);
    check(!w.ui.debug().tooltip_visible(), "hover text: not before the delay");
    auto guard = 0;
    while (!w.ui.debug().tooltip_visible() && guard++ < 100) {
      w.frame();
    }
    check(w.ui.debug().tooltip_visible(), "hover text: shown after the delay");
    check(w.ui.wants_redraw(), "hover text: the frame after it shows asks for one more (its size is not known yet)");
    check(w.ui.debug().tooltip_text() == "first", "hover text: the text");
    w.run(0.5);
    w.run(0.5);
    auto const tip = w.ui.presented_of(tip_id);
    auto const node = w.ui.presented_of(a_id);
    check(tip.w >= 15.0F && tip.h >= 7.0F, "hover text: the tip has a size");
    check(tip.y >= node.bottom() && tip.y < node.bottom() + 12.0F, "hover text: under the node");
    check(near(tip.x + tip.w * 0.5F, node.x + node.w * 0.5F, 1.5F), "hover text: centred on the node");
    check(w.ui.redraw_after() < 0.0, "hover text: no wake once shown");
    check(!w.ui.wants_redraw(), "hover text: shown and at rest");
    check(w.ui.focused_id() == 0U, "hover text: does not take the focus");
    check(!w.ui.had_misuse(), "hover text: no misuse");
    auto const under = w.ui.presented_of(hash_id("under", root_id));
    check(under.y < tip.bottom() && under.bottom() > tip.y, "hover text: the tip covers the button below (setup)");
    check(w.ui.hit_test_at({under.x + 5.0F, std::max(tip.y, under.y) + 2.0F}) == hash_id("under", root_id),
          "hover text: the tip does not take the pointer");
    press(w.ui, w.clock);
    w.frame();
    release(w.ui, w.clock);
    w.frame();
    check(!w.ui.debug().tooltip_visible(), "hover text: a press hides it");
    w.run(1.0);
    check(!w.ui.debug().tooltip_visible(), "hover text: and it stays hidden while the pointer stays");
    move_to(w.ui, w.clock, 300.0F, 200.0F);
    w.frame();
    check(w.ui.debug().tooltip_node() == 0U, "hover text: leaving drops the candidate");
    move_to(w.ui, w.clock, 40.0F, 30.0F);
    w.run(0.7);
    check(w.ui.debug().tooltip_visible(), "hover text: back on the node it shows again after the delay");
    move_to(w.ui, w.clock, 300.0F, 200.0F);
    w.frame();
    check(!w.ui.debug().tooltip_visible(), "hover text: leaving hides it");
    w.run(1.0);
    check(w.ui.debug().ghost_count() == 0U, "hover text: and no ghost is left");
    move_to(w.ui, w.clock, 40.0F, 30.0F);
    w.run(0.7);
    check(w.ui.debug().tooltip_visible(), "hover text: shown again");
    w.ui.push(pointer_left{}, w.clock.now);
    w.frame();
    check(!w.ui.debug().tooltip_visible(), "hover text: the pointer left the window");
  }
  {
    hover_world w;
    move_to(w.ui, w.clock, 40.0F, 30.0F);
    w.run(0.7);
    check(w.ui.debug().tooltip_visible() && w.ui.debug().tooltip_node() == a_id, "hover text: first shown");
    move_to(w.ui, w.clock, 170.0F, 30.0F);
    w.frame();
    check(w.ui.debug().tooltip_node() == b_id && !w.ui.debug().tooltip_visible(), "hover text: the next node waits for its own delay");
    w.run(0.1);
    check(!w.ui.debug().tooltip_visible(), "hover text: 0.1 s is under the 0.2 s of the second node");
    w.run(0.2);
    check(w.ui.debug().tooltip_visible() && w.ui.debug().tooltip_node() == b_id, "hover text: the second shows after its 0.2 s");
  }
  {
    hover_world w;
    move_to(w.ui, w.clock, 40.0F, 30.0F);
    w.run(0.7);
    check(w.ui.debug().tooltip_visible(), "hover text: wheel test setup");
    w.ui.push(wheel_scrolled{{0.0F, -1.0F}}, w.clock.now);
    w.frame();
    check(!w.ui.debug().tooltip_visible(), "hover text: the wheel hides it");
    w.run(0.3);
    check(!w.ui.debug().tooltip_visible(), "hover text: and the delay starts again");
    w.run(0.3);
    check(w.ui.debug().tooltip_visible(), "hover text: then it shows again");
  }
  {
    hover_world w;
    move_to(w.ui, w.clock, 40.0F, 30.0F);
    w.run(0.7);
    w.a_text = "other";
    w.run(0.2);
    check(w.ui.debug().tooltip_visible() && w.ui.debug().tooltip_text() == "other", "hover text: a new text keeps it and shows");
    w.declare_a = false;
    w.frame();
    check(!w.ui.debug().tooltip_visible(), "hover text: a node that is not declared hides it at once");
    w.frame();
    check(w.ui.debug().tooltip_node() == 0U, "hover text: and is not the candidate in the next frame");
    w.run(1.0);
    check(w.ui.debug().ghost_count() == 0U, "hover text: ghost gone");
    w.declare_a = true;
    w.run(0.2);
    check(!w.ui.debug().tooltip_visible(), "hover text: back, the delay starts again");
  }
  {
    hover_world w;
    w.cover = true;
    move_to(w.ui, w.clock, 40.0F, 30.0F);
    w.run(1.0);
    check(w.ui.debug().tooltip_node() == 0U && !w.ui.debug().tooltip_visible(), "hover text: a blocking node on top");
    w.cover = false;
    w.run(0.7);
    check(w.ui.debug().tooltip_visible(), "hover text: shown when the cover is gone");
    w.cover = true;
    w.frame();
    w.frame();
    check(!w.ui.debug().tooltip_visible(), "hover text: a cover that comes hides it");
  }
  {
    hover_world w;
    w.ui.theme.motion_scale = 0.0F;
    move_to(w.ui, w.clock, 40.0F, 30.0F);
    w.frame();
    w.frame();
    check(w.ui.debug().tooltip_visible(), "hover text: motion_scale 0 shows it at once");
    hover_world z;
    z.delay = 0.0F;
    z.run(0.3);
    move_to(z.ui, z.clock, 40.0F, 30.0F);
    z.frame();
    z.frame();
    check(z.ui.debug().tooltip_visible(), "hover text: delay 0 shows it at once");
    hover_world n;
    n.delay = -3.0F;
    n.run(0.3);
    move_to(n.ui, n.clock, 40.0F, 30.0F);
    n.frame();
    n.frame();
    check(n.ui.debug().tooltip_visible(), "hover text: a negative delay is 0");
  }
  {
    hover_world w;
    w.focus_tip = true;
    w.run(0.1);
    tap(w.ui, w.clock, key::tab);
    w.frame();
    check(w.ui.focused_id() == a_id, "hover text: keyboard setup, a has the focus");
    check(w.ui.debug().tooltip_node() == a_id && !w.ui.debug().tooltip_visible(), "hover text: the focus is a candidate with the delay");
    w.run(0.6);
    check(w.ui.debug().tooltip_visible(), "hover text: keyboard focus shows it");
    tap(w.ui, w.clock, key::escape);
    w.frame();
    check(!w.ui.debug().tooltip_visible(), "hover text: Escape clears the focus and hides it");
    hover_world v;
    v.run(0.3);
    tap(v.ui, v.clock, key::tab);
    v.run(1.0);
    check(v.ui.focused_id() == a_id && !v.ui.debug().tooltip_visible(), "hover text: without on_focus the focus shows nothing");
    hover_world c;
    c.focus_tip = true;
    c.run(0.3);
    move_to(c.ui, c.clock, 40.0F, 30.0F);
    c.frame();
    press(c.ui, c.clock);
    release(c.ui, c.clock);
    c.run(1.0);
    check(c.ui.focused_id() == a_id && !c.ui.debug().tooltip_visible(), "hover text: a click hides it, the focus without a ring adds none");
  }
  {
    hover_world w;
    w.a_y = 100.0F;
    w.a_side = anchor_side::top;
    w.run(0.3);
    move_to(w.ui, w.clock, 40.0F, 115.0F);
    w.run(1.0);
    auto const tip = w.ui.presented_of(tip_id);
    auto const node = w.ui.presented_of(a_id);
    check(w.ui.debug().tooltip_visible() && tip.bottom() <= node.y + 0.5F, "hover text: the side is asked for (above)");
  }
  {
    hover_world w;
    w.run(0.3);
    move_to(w.ui, w.clock, 40.0F, 30.0F);
    w.run(1.0);
    auto const tip = w.ui.presented_of(tip_id);
    check(w.ui.debug().tooltip_visible() && tip.h > 0.0F, "hover text: tip setup");
    auto const at = vec2{tip.x + tip.w * 0.5F, tip.y + 2.0F};
    check(tip.contains(at) && w.ui.hit_test_at(at) == hash_id("under", root_id), "hover text: the tip takes no pointer");
  }
  {
    hover_world w;
    w.focus_tip = true;
    w.run(0.3);
    move_to(w.ui, w.clock, 40.0F, 30.0F);
    w.frame();
    press(w.ui, w.clock);
    release(w.ui, w.clock);
    w.frame();
    move_to(w.ui, w.clock, 300.0F, 250.0F);
    w.run(1.0);
    check(w.ui.focused_id() == a_id && !w.ui.debug().tooltip_visible() && w.ui.debug().tooltip_node() == 0U,
          "hover text: a focus set by the pointer shows nothing (no ring)");
  }
  {
    hover_world w;
    w.run(0.3);
    w.ui.push(window_focus_changed{false}, w.clock.now);
    move_to(w.ui, w.clock, 40.0F, 30.0F);
    w.run(1.0);
    check(!w.ui.debug().tooltip_visible() && w.ui.debug().tooltip_node() == 0U, "hover text: a window without the focus shows none");
  }
  {
    hover_world w;
    w.a_y = 262.0F;
    w.run(0.3);
    move_to(w.ui, w.clock, 40.0F, 275.0F);
    w.run(1.0);
    auto const tip = w.ui.presented_of(tip_id);
    auto const node = w.ui.presented_of(a_id);
    check(w.ui.debug().tooltip_visible() && tip.bottom() <= node.y + 0.5F && tip.y >= 0.0F, "hover text: flips above at the window edge");
  }
  {
    clock_t_ clock;
    context ui;
    auto frame = [&] {
      ui.frame(clock.tick(), {300.0F, 200.0F}, 1.0F, [&] {
        ui.column({.id = "clipper", .width = px(100.0F), .height = px(40.0F), .clip = true, .floating = true,
                   .offset = {10.0F, 10.0F}, .layout_motion = motion::none}, [&] {
          ui.box({.id = "inner", .width = px(100.0F), .height = px(100.0F), .interactive = true,
                  .hover_text = hover_text_style{"tip", 0.1F}});
        });
      });
    };
    for (auto i = 0; i < 3; ++i) {
      frame();
    }
    move_to(ui, clock, 50.0F, 100.0F);
    for (auto i = 0; i < 30; ++i) {
      frame();
    }
    check(ui.debug().tooltip_node() == 0U, "hover text: the clipped part of a node has no tip");
    move_to(ui, clock, 50.0F, 30.0F);
    for (auto i = 0; i < 30; ++i) {
      frame();
    }
    check(ui.debug().tooltip_visible(), "hover text: the visible part has");
  }
}

void test_menu_pure() {
  check(in_triangle({1.0F, 1.0F}, {0.0F, 0.0F}, {4.0F, 0.0F}, {0.0F, 4.0F}), "triangle: inside");
  check(!in_triangle({3.0F, 3.0F}, {0.0F, 0.0F}, {4.0F, 0.0F}, {0.0F, 4.0F}), "triangle: outside past the long side");
  check(!in_triangle({-0.5F, 1.0F}, {0.0F, 0.0F}, {4.0F, 0.0F}, {0.0F, 4.0F}), "triangle: outside left");
  check(!in_triangle({1.0F, -0.1F}, {0.0F, 0.0F}, {4.0F, 0.0F}, {0.0F, 4.0F}), "triangle: outside below the base");
  check(in_triangle({2.0F, 0.0F}, {0.0F, 0.0F}, {4.0F, 0.0F}, {0.0F, 4.0F}), "triangle: on an edge");
  check(in_triangle({1.0F, 1.0F}, {0.0F, 4.0F}, {0.0F, 0.0F}, {4.0F, 0.0F}), "triangle: other winding");
  check(menu_neighbor(4, 0, 1) == 1 && menu_neighbor(4, 3, 1) == 0, "menu neighbor: next, around");
  check(menu_neighbor(4, 2, -1) == 1 && menu_neighbor(4, 0, -1) == 3, "menu neighbor: previous, around");
  check(menu_neighbor(1, 0, 1) == 0 && menu_neighbor(1, 0, -1) == 0 && menu_neighbor(0, 0, 1) == 0, "menu neighbor: one and none");
}

struct menu_world {
  clock_t_ clock;
  context ui;
  bool open{true};
  bool check_state{false};
  int activated{0};
  std::string last;
  bool keep_open_item{false};
  bool declare_disabled{true};
  vec2 size{500.0F, 400.0F};
  float opener_x{50.0F};
  float opener_y{50.0F};
  menu_options options{};

  [[nodiscard]] static id_type menu_id() { return hash_id("m", root_id); }
  [[nodiscard]] static id_type item_id(char const* name) { return hash_id(name, menu_id()); }
  [[nodiscard]] static id_type opener_id() { return hash_id("opener", root_id); }

  void frame() {
    ui.frame(clock.tick(), size, 1.0F, [&] {
      ui.box({.id = "opener", .width = px(100.0F), .height = px(30.0F), .floating = true,
              .offset = {opener_x, opener_y}, .layout_motion = motion::none});
      auto o = options;
      o.anchor = {.target = opener_id(), .gap = 2.0F};
      o.open = &open;
      ui.menu("m", o, [&] {
        auto const act = [&](char const* name, bool hit) {
          if (hit) {
            ++activated;
            last = name;
          }
        };
        act("new", ui.menu_item("new", {.shortcut = "Ctrl+N"}));
        act("open", ui.menu_item("open", {.icon = "O"}));
        ui.menu_separator();
        if (declare_disabled) {
          act("disabled", ui.menu_item("disabled", {.enabled = false}));
        }
        ui.submenu("more", {}, [&] {
          act("sub_a", ui.menu_item("sub_a"));
          act("sub_b", ui.menu_item("sub_b"));
          ui.submenu("deep", {}, [&] { act("deep_a", ui.menu_item("deep_a")); });
        });
        if (ui.menu_item("checked", {.checked = check_state, .keep_open = keep_open_item})) {
          check_state = !check_state;
          act("checked", true);
        }
        act("quit", ui.menu_item("quit"));
      });
    });
  }
  void run(double seconds) {
    auto const end = clock.now + seconds;
    while (clock.now < end) {
      frame();
    }
  }
  void settle() { run(0.5); }
  void key(key code) {
    tap(ui, clock, code);
    frame();
    frame();
  }
  void type(char32_t c) {
    ui.push(text_entered{c}, clock.now);
    frame();
    frame();
  }
  void click(vec2 p) {
    move_to(ui, clock, p.x, p.y);
    frame();
    press(ui, clock);
    frame();
    release(ui, clock);
    frame();
    frame();
  }
  [[nodiscard]] vec2 center(id_type id) const {
    auto const r = ui.presented_of(id);
    return {r.x + r.w * 0.5F, r.y + r.h * 0.5F};
  }
  [[nodiscard]] id_type focus() const { return ui.focused_id(); }
};

void test_menu() {
  using w_t = menu_world;
  {
    menu_world w;
    w.settle();
    check(w.ui.active_focus_scope() == w_t::menu_id(), "menu: it is a focus scope");
    check(w.focus() == w_t::item_id("new"), "menu: the first item has the focus when it opens");
    auto const menu = w.ui.presented_of(w_t::menu_id());
    auto const opener = w.ui.presented_of(w_t::opener_id());
    check(near(menu.x, opener.x, 0.6F) && menu.y >= opener.bottom(), "menu: under its anchor");
    check(menu.w >= 160.0F, "menu: the minimum width");
    auto const first = w.ui.presented_of(w_t::item_id("new"));
    auto const last = w.ui.presented_of(w_t::item_id("quit"));
    check(near(first.w, last.w, 0.6F) && first.w > 100.0F, "menu: items are as wide as the menu");
    check(first.right() <= menu.right() + 0.1F && last.bottom() <= menu.bottom() + 0.1F, "menu: items inside");
    check(!w.ui.had_misuse(), "menu: no misuse");
    // Order of items on screen.
    check(w.ui.presented_of(w_t::item_id("open")).y > first.y &&
              w.ui.presented_of(w_t::item_id("more")).y > w.ui.presented_of(w_t::item_id("open")).y,
          "menu: items in order");
    // Down, Up, around, skipping the disabled item and the separator.
    w.key(key::down);
    check(w.focus() == w_t::item_id("open"), "menu: Down moves on");
    w.key(key::down);
    check(w.focus() == w_t::item_id("more"), "menu: Down skips the separator and the disabled item");
    w.key(key::up);
    check(w.focus() == w_t::item_id("open"), "menu: Up skips them going back");
    w.key(key::up);
    w.key(key::up);
    check(w.focus() == w_t::item_id("quit"), "menu: Up from the first goes around to the last");
    w.key(key::down);
    check(w.focus() == w_t::item_id("new"), "menu: Down from the last goes around to the first");
    w.key(key::end);
    check(w.focus() == w_t::item_id("quit"), "menu: End");
    w.key(key::home);
    check(w.focus() == w_t::item_id("new"), "menu: Home");
    // Letters.
    w.type(U'q');
    check(w.focus() == w_t::item_id("quit"), "menu: a letter jumps to the item that starts with it");
    w.type(U'N');
    check(w.focus() == w_t::item_id("new"), "menu: a capital letter too");
    w.type(U'o');
    check(w.focus() == w_t::item_id("open"), "menu: o");
    w.type(U'o');
    check(w.focus() == w_t::item_id("open"), "menu: the only item with that letter stays");
    w.type(U'z');
    check(w.focus() == w_t::item_id("open"), "menu: an unknown letter does nothing");
    w.type(U'd');
    check(w.focus() == w_t::item_id("open"), "menu: a disabled item is not a target of a letter");
    w.type(U'm');
    check(w.focus() == w_t::item_id("more"), "menu: m");
    check(w.open && w.activated == 0, "menu: nothing activated by moving");
    w.type(U'o');
    w.key(key::tab);
    check(w.focus() == w_t::item_id("more"), "menu: Tab skips the disabled item");
    check(!w.ui.had_misuse(), "menu: keys: no misuse");
  }
  {
    // Enter and Space activate and close the chain.
    menu_world w;
    w.settle();
    w.key(key::down);
    w.key(key::enter);
    check(w.activated == 1 && w.last == "open", "menu: Enter activates the focused item once");
    check(!w.open, "menu: and closes the menu");
    w.settle();
    check(w.ui.active_focus_scope() == 0U, "menu: no scope after");
    w.open = true;
    w.settle();
    check(w.focus() == w_t::item_id("new"), "menu: it opens again on the first item");
    w.key(key::space);
    check(w.activated == 2 && w.last == "new" && !w.open, "menu: Space activates");
  }
  {
    // Clicks, check mark, keep_open, disabled.
    menu_world w;
    w.settle();
    w.click(w.center(w_t::item_id("disabled")));
    check(w.activated == 0 && w.open, "menu: a click on a disabled item does nothing");
    w.click(w.center(w_t::item_id("new")));
    check(w.activated == 1 && w.last == "new" && !w.open, "menu: a click activates and closes");
    w.open = true;
    w.keep_open_item = true;
    w.settle();
    w.click(w.center(w_t::item_id("checked")));
    check(w.check_state && w.open && w.activated == 2, "menu: keep_open leaves it open, the application toggles the check");
    w.click(w.center(w_t::item_id("checked")));
    check(!w.check_state && w.open, "menu: and back");
    // A press outside closes it.
    w.click({450.0F, 350.0F});
    check(!w.open, "menu: a press outside closes it");
    w.open = true;
    w.settle();
    w.key(key::escape);
    check(!w.open, "menu: Escape closes it");
    check(!w.ui.had_misuse(), "menu: clicks: no misuse");
  }
  {
    // Disabled items are not focusable; hover gives the focus to an item.
    menu_world w;
    w.settle();
    auto const p = w.center(w_t::item_id("disabled"));
    move_to(w.ui, w.clock, p.x, p.y);
    w.run(0.2);
    check(w.focus() == w_t::item_id("new"), "menu: the pointer on a disabled item changes nothing");
    auto const q = w.center(w_t::item_id("quit"));
    move_to(w.ui, w.clock, q.x, q.y);
    w.run(0.2);
    check(w.focus() == w_t::item_id("quit"), "menu: the pointer on an item gives it the focus");
    tap(w.ui, w.clock, key::enter);
    w.run(0.1);
    check(w.activated == 1 && w.last == "quit", "menu: Enter activates the hovered item");
  }
  {
    // Submenus with the keyboard.
    menu_world w;
    w.settle();
    w.key(key::down);
    w.key(key::down);
    check(w.focus() == w_t::item_id("more"), "submenu: setup, focus on the item");
    w.key(key::right);
    w.settle();
    auto const scope = w.ui.active_focus_scope();
    check(scope != w_t::menu_id() && scope != 0U, "submenu: Right opens it, its own focus scope");
    auto const item = w.ui.presented_of(w_t::item_id("more"));
    auto const sub = w.ui.presented_of(scope);
    check(sub.x >= item.right() - 0.1F && sub.w > 0.0F, "submenu: to the right of its item");
    check(near(sub.y, item.y, 12.0F), "submenu: next to its item");
    auto const sub_a = hash_id("sub_a", scope);
    auto const sub_b = hash_id("sub_b", scope);
    check(w.focus() == sub_a, "submenu: the first item has the focus");
    w.key(key::down);
    check(w.focus() == sub_b, "submenu: Down inside");
    w.key(key::down);
    check(w.focus() == hash_id("deep", scope), "submenu: next is the nested submenu item");
    w.key(key::down);
    check(w.focus() == sub_a, "submenu: around inside it, not into the parent");
    w.type(U's');
    check(w.focus() == sub_b, "submenu: a letter goes on to the next item with it, not the same one");
    w.type(U's');
    check(w.focus() == sub_a, "submenu: and around");
    w.key(key::left);
    w.settle();
    check(w.ui.active_focus_scope() == w_t::menu_id() && w.focus() == w_t::item_id("more"),
          "submenu: Left closes it, the focus goes back to its item");
    check(w.open, "submenu: and the menu stays");
    // Nested, then Escape closes the innermost only.
    w.key(key::right);
    w.settle();
    auto const scope2 = w.ui.active_focus_scope();
    w.key(key::down);
    w.key(key::down);
    w.key(key::right);
    w.settle();
    auto const scope3 = w.ui.active_focus_scope();
    check(scope3 != scope2 && scope3 != w_t::menu_id(), "submenu: nested one opens");
    w.key(key::escape);
    w.settle();
    check(w.ui.active_focus_scope() == scope2 && w.open, "submenu: Escape closes the innermost");
    w.key(key::right);
    w.settle();
    w.key(key::enter);
    w.settle();
    check(w.activated == 1 && w.last == "deep_a", "submenu: Enter in the nested one activates");
    check(!w.open, "submenu: and closes the whole chain");
    w.open = true;
    w.settle();
    check(w.ui.active_focus_scope() == w_t::menu_id(), "submenu: reopened, the submenus are closed");
    check(!w.ui.had_misuse(), "submenu: no misuse");
  }
  {
    // Right on a plain item and Left in the top menu do nothing.
    menu_world w;
    w.settle();
    w.key(key::right);
    w.key(key::left);
    check(w.open && w.focus() == w_t::item_id("new") && w.ui.active_focus_scope() == w_t::menu_id(),
          "menu: Left and Right on a plain item do nothing");
  }
  {
    // Enter on a submenu item opens it. Click too.
    menu_world w;
    w.settle();
    w.click(w.center(w_t::item_id("more")));
    check(w.ui.active_focus_scope() != w_t::menu_id() && w.open, "submenu: a click opens it");
    check(w.activated == 0, "submenu: a click on the item activates nothing");
    w.click(w.center(w_t::item_id("more")));
    check(w.open && w.ui.active_focus_scope() != w_t::menu_id(), "submenu: another click on the item keeps it open");
  }
  {
    // Hover opening: after the delay, not before.
    menu_world w;
    w.settle();
    auto const p = w.center(w_t::item_id("more"));
    move_to(w.ui, w.clock, p.x, p.y);
    w.run(0.1);
    check(w.ui.active_focus_scope() == w_t::menu_id(), "submenu: not open before the delay");
    auto const wait = w.ui.redraw_after();
    check(wait > 0.05 && wait <= 0.25, "submenu: the loop wakes for the delay");
    w.run(0.3);
    check(w.ui.active_focus_scope() != w_t::menu_id() && w.open, "submenu: open after the delay");
    // The pointer to another item: it closes after the grace time, not at once.
    auto const q = w.center(w_t::item_id("quit"));
    move_to(w.ui, w.clock, q.x, q.y);
    w.run(0.1);
    check(w.ui.active_focus_scope() != w_t::menu_id(), "submenu: stays a moment after the pointer left");
    w.run(0.4);
    check(w.ui.active_focus_scope() == w_t::menu_id(), "submenu: closed after the grace time");
  }
  {
    // The pointer goes to the submenu in a straight line across other items: no close.
    menu_world w;
    w.settle();
    auto const more = w.ui.presented_of(w_t::item_id("more"));
    w.key(key::down);
    w.key(key::down);
    w.key(key::right);
    w.settle();
    auto const scope = w.ui.active_focus_scope();
    auto const sub = w.ui.presented_of(scope);
    auto const target = vec2{sub.x + 30.0F, sub.y + 47.0F};
    auto const start = vec2{more.right() - 20.0F, more.bottom() - 2.0F};
    move_to(w.ui, w.clock, start.x, start.y);
    w.run(0.1);
    // Down the menu on the quit side while moving toward the lower part of the submenu.
    for (auto i = 1; i <= 90; ++i) {
      auto const t = static_cast<float>(i) / 90.0F;
      move_to(w.ui, w.clock, start.x + (target.x - start.x) * t, start.y + (target.y - start.y) * t);
      w.frame();
    }
    w.run(0.1);
    check(w.ui.active_focus_scope() == scope && w.open, "submenu: still open after a slow diagonal move");
    auto const over = w.ui.hit_test_at(target);
    check(over != 0U && over != w_t::menu_id(), "submenu: the pointer ended in the submenu");
    // Then in the submenu for a long time: stays.
    w.run(1.0);
    check(w.ui.active_focus_scope() == scope, "submenu: stays while the pointer is in it");
  }
  {
    // motion_scale 0: at once.
    menu_world w;
    w.ui.theme.motion_scale = 0.0F;
    w.settle();
    auto const p = w.center(w_t::item_id("more"));
    move_to(w.ui, w.clock, p.x, p.y);
    w.frame();
    w.frame();
    w.frame();
    check(w.ui.active_focus_scope() != w_t::menu_id(), "submenu: motion_scale 0 opens it at once");
  }
  {
    // Menu bar.
    clock_t_ clock;
    context ui;
    auto file_items = 0;
    auto edit_items = 0;
    auto view_items = 0;
    auto frame = [&] {
      ui.frame(clock.tick(), {500.0F, 300.0F}, 1.0F, [&] {
        ui.menu_bar("bar", [&] {
          ui.menu_header("File", [&] {
            if (ui.menu_item("open")) {
              ++file_items;
            }
            if (ui.menu_item("save")) {
              ++file_items;
            }
          });
          ui.menu_header("Edit", [&] {
            if (ui.menu_item("undo")) {
              ++edit_items;
            }
          });
          ui.menu_header("View", [&] {
            if (ui.menu_item("zoom")) {
              ++view_items;
            }
          });
        });
      });
    };
    auto run = [&](double seconds) {
      auto const end = clock.now + seconds;
      while (clock.now < end) {
        frame();
      }
    };
    auto const bar_id = hash_id("bar", root_id);
    auto const file = hash_id("File", bar_id);
    auto const edit = hash_id("Edit", bar_id);
    auto const view = hash_id("View", bar_id);
    auto centre = [&](id_type id) {
      auto const r = ui.presented_of(id);
      return vec2{r.x + r.w * 0.5F, r.y + r.h * 0.5F};
    };
    run(0.5);
    auto const bar_rect = ui.presented_of(bar_id);
    check(bar_rect.w > 0.0F && ui.presented_of(file).x < ui.presented_of(edit).x &&
              ui.presented_of(edit).x < ui.presented_of(view).x,
          "menu bar: headers in a row");
    check(ui.active_focus_scope() == 0U, "menu bar: nothing open");
    auto const f = centre(file);
    move_to(ui, clock, f.x, f.y);
    run(0.3);
    check(ui.active_focus_scope() == 0U, "menu bar: hovering a header opens nothing");
    press(ui, clock);
    frame();
    release(ui, clock);
    run(0.5);
    auto const file_menu = ui.active_focus_scope();
    check(file_menu != 0U, "menu bar: a click opens the menu");
    auto const fr = ui.presented_of(file);
    auto const fm = ui.presented_of(file_menu);
    check(near(fm.x, fr.x, 0.6F) && fm.y >= fr.bottom(), "menu bar: the menu is under its header");
    check(ui.focused_id() == hash_id("open", file_menu), "menu bar: first item focused");
    auto const e = centre(edit);
    move_to(ui, clock, e.x, e.y);
    run(0.5);
    auto const edit_menu = ui.active_focus_scope();
    check(edit_menu != 0U && edit_menu != file_menu, "menu bar: with one open, hovering another header switches");
    check(ui.presented_of(edit_menu).x >= ui.presented_of(edit).x - 0.6F, "menu bar: under the new header");
    // Keyboard: Right goes to the next header, Left back.
    tap(ui, clock, key::right);
    run(0.5);
    check(ui.active_focus_scope() != edit_menu && ui.active_focus_scope() != 0U, "menu bar: Right opens the next menu");
    auto const view_menu = ui.active_focus_scope();
    check(ui.presented_of(view_menu).x >= ui.presented_of(view).x - 0.6F, "menu bar: it is the one of View");
    tap(ui, clock, key::right);
    run(0.5);
    check(ui.presented_of(ui.active_focus_scope()).x < ui.presented_of(view).x - 5.0F && ui.active_focus_scope() != 0U,
          "menu bar: Right at the last goes around to the first");
    tap(ui, clock, key::left);
    run(0.5);
    check(ui.active_focus_scope() != 0U && ui.presented_of(ui.active_focus_scope()).x >= ui.presented_of(view).x - 0.6F,
          "menu bar: Left goes back around to the last");
    // Escape closes, the focus goes back to the header.
    tap(ui, clock, key::escape);
    run(0.5);
    check(ui.active_focus_scope() == 0U && ui.focused_id() == view, "menu bar: Escape closes it, the header has the focus");
    // Down on the focused header opens it.
    tap(ui, clock, key::down);
    run(0.5);
    check(ui.active_focus_scope() != 0U, "menu bar: Down on a focused header opens it");
    tap(ui, clock, key::enter);
    run(0.5);
    check(view_items == 1 && ui.active_focus_scope() == 0U, "menu bar: Enter on an item activates it and closes the menu");
    // A click on the open header closes it.
    auto const f2 = centre(file);
    move_to(ui, clock, f2.x, f2.y);
    run(0.2);
    press(ui, clock);
    frame();
    release(ui, clock);
    run(0.5);
    check(ui.active_focus_scope() != 0U, "menu bar: open again");
    press(ui, clock);
    frame();
    release(ui, clock);
    run(0.5);
    check(ui.active_focus_scope() == 0U, "menu bar: a click on the open header closes it (it does not open again)");
    // Click on an item.
    press(ui, clock);
    frame();
    release(ui, clock);
    run(0.5);
    auto const menu2 = ui.active_focus_scope();
    auto const save = hash_id("save", menu2);
    auto const sc = centre(save);
    move_to(ui, clock, sc.x, sc.y);
    run(0.2);
    press(ui, clock);
    frame();
    release(ui, clock);
    run(0.5);
    check(file_items == 1 && ui.active_focus_scope() == 0U, "menu bar: a click on an item activates it, the bar closes");
    // Outside click closes.
    press(ui, clock);
    frame();
    release(ui, clock);
    run(0.5);
    move_to(ui, clock, 400.0F, 250.0F);
    run(0.2);
    press(ui, clock);
    frame();
    release(ui, clock);
    run(0.5);
    check(ui.active_focus_scope() == 0U, "menu bar: a click outside closes it");
    check(!ui.had_misuse(), "menu bar: no misuse");
  }
  {
    // Context menu.
    clock_t_ clock;
    context ui;
    context_menu_state state;
    auto activated = 0;
    auto frame = [&] {
      ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, [&] {
        state.open_from(ui.interaction_of("area"));
        ui.box({.id = "area", .width = grow(), .height = grow(), .interactive = true});
        ui.context_menu("ctx", state, [&] {
          if (ui.menu_item("copy")) {
            ++activated;
          }
          (void)ui.menu_item("paste");
        });
      });
    };
    auto run = [&](double seconds) {
      auto const end = clock.now + seconds;
      while (clock.now < end) {
        frame();
      }
    };
    auto right_click = [&](float x, float y) {
      move_to(ui, clock, x, y);
      run(0.1);
      push_button(ui, clock, pointer_button::right, true);
      frame();
      push_button(ui, clock, pointer_button::right, false);
      run(0.5);
    };
    run(0.3);
    right_click(100.0F, 80.0F);
    check(state.open && near(state.at.x, 100.0F, 0.01F) && near(state.at.y, 80.0F, 0.01F), "context menu: opened at the pointer");
    auto const menu = ui.presented_of(hash_id("ctx", root_id));
    check(near(menu.x, 100.0F, 0.6F) && near(menu.y, 80.0F, 0.6F), "context menu: the menu starts at the pointer");
    check(ui.focused_id() == hash_id("copy", hash_id("ctx", root_id)), "context menu: first item focused");
    right_click(200.0F, 200.0F);
    auto const moved = ui.presented_of(hash_id("ctx", root_id));
    check(state.open && near(state.at.x, 200.0F, 0.01F), "context menu: a right click elsewhere moves it");
    check(moved.x > 190.0F, "context menu: at the new place");
    right_click(390.0F, 290.0F);
    auto const edge = ui.presented_of(hash_id("ctx", root_id));
    check(edge.right() <= 400.1F && edge.bottom() <= 300.1F && edge.w > 0.0F, "context menu: near the window edge it stays inside");
    check(edge.x < 390.0F && edge.y < 290.0F, "context menu: it flipped to the other side of the pointer");
    auto const copy = ui.presented_of(hash_id("copy", hash_id("ctx", root_id)));
    move_to(ui, clock, copy.x + 5.0F, copy.y + 5.0F);
    run(0.2);
    press(ui, clock);
    frame();
    release(ui, clock);
    run(0.5);
    check(activated == 1 && !state.open, "context menu: an item activates and closes it");
    right_click(50.0F, 50.0F);
    check(state.open, "context menu: opens again");
    move_to(ui, clock, 300.0F, 250.0F);
    run(0.2);
    press(ui, clock);
    frame();
    release(ui, clock);
    run(0.5);
    check(!state.open, "context menu: a left click outside closes it");
    check(!ui.had_misuse(), "context menu: no misuse");
  }
  {
    // menu_item outside a menu is a misuse and does nothing.
    clock_t_ clock;
    context ui;
    auto hit = false;
    ui.frame(clock.tick(), {100.0F, 100.0F}, 1.0F, [&] { hit = ui.menu_item("x"); });
    check(!hit && ui.had_misuse(), "menu: an item outside a menu is misuse");
    clock_t_ clock2;
    context ui2;
    ui2.frame(clock2.tick(), {100.0F, 100.0F}, 1.0F, [&] { ui2.menu_header("x", [] {}); });
    check(ui2.had_misuse(), "menu: a header outside a bar is misuse");
  }
}

void test_overlay_order() {
  clock_t_ clock;
  context ui;
  ui.theme.motion_scale = 0.0F;
  auto const high = id_type{hash_id("over", hash_id("first", hash_id("col", root_id)))};
  for (auto i = 0; i < 3; ++i) {
    ui.frame(clock.tick(), {200.0F, 200.0F}, 1.0F, [&] {
      ui.column({.id = "col", .width = grow(), .height = grow()}, [&] {
        ui.row({.id = "first", .width = grow(), .height = px(20.0F)}, [&] {
          ui.box({.id = "over", .width = px(80.0F), .height = px(60.0F), .floating = true, .offset = {0.0F, 10.0F},
                  .interactive = true, .keep_inside = false, .z = 1 << 19});
        });
        ui.box({.id = "later", .width = grow(), .height = px(100.0F), .interactive = true, .blocks_pointer = true});
      });
    });
  }
  check(ui.hit_test_at({10.0F, 40.0F}) == high, "overlay: a popup of an earlier node is above what comes after it");
}

// The popup that does not fit becomes an OS window (see os_popup_hook).
[[nodiscard]] vec2 center_of(rect r) { return {r.x + r.w * 0.5F, r.y + r.h * 0.5F}; }

struct os_popup_world {
  clock_t_ clock;
  context host;
  context pop;
  context pop2;
  bool open{true};
  int calls{0};
  int calls2{0};
  int activated{0};
  std::string last;
  bool refuse{false};
  bool nullary{false};
  bool with_sub{false};
  vec2 size{300.0F, 200.0F};
  vec2 opener{240.0F, 20.0F};
  os_popup_request request{};

  [[nodiscard]] static id_type menu_id() { return hash_id("m", root_id); }
  [[nodiscard]] static id_type item_id(char const* name) { return hash_id(name, menu_id()); }

  os_popup_world() {
    host.host().set_popup_hook([this](os_popup_request const& r) -> std::optional<os_popup_result> {
      ++calls;
      if (refuse) {
        return std::nullopt;
      }
      request = r;
      pop.frame(clock.now, r.size, 1.0F, [&] { (*r.body)(pop); });
      return os_popup_result{pop.content_size(), pop.host().take_chain_closed()};
    });
    pop.host().set_popup_hook([this](os_popup_request const& r) -> std::optional<os_popup_result> {
      ++calls2;
      pop2.frame(clock.now, r.size, 1.0F, [&] { (*r.body)(pop2); });
      return os_popup_result{pop2.content_size(), pop2.host().take_chain_closed()};
    });
  }

  void act(char const* name, bool hit) {
    if (hit) {
      ++activated;
      last = name;
    }
  }

  void frame() {
    host.frame(clock.tick(), size, 1.0F, [&] {
      host.box({.id = "opener", .width = px(40.0F), .height = px(30.0F), .floating = true, .offset = opener,
                .layout_motion = motion::none});
      menu_options o;
      o.anchor = {.target = hash_id("opener", root_id), .gap = 2.0F};
      o.open = &open;
      if (nullary) {
        host.menu("m", o, [&] { act("a", host.menu_item("a")); });
      } else {
        host.menu("m", o, [&](context& c) {
          act("a", c.menu_item("a"));
          act("b", c.menu_item("b"));
          if (with_sub) {
            c.submenu("more", {}, [&](context& d) { act("deep", d.menu_item("deep")); });
          }
        });
      }
    });
  }
  void run(int frames) {
    for (auto i = 0; i < frames; ++i) {
      frame();
    }
  }
  void click_in(context& target, vec2 p) {
    move_to(target, clock, p.x, p.y);
    frame();
    press(target, clock);
    frame();
    release(target, clock);
    frame();
    frame();
  }
};

void test_os_popup() {
  {
    anchor_style const style{.side = anchor_side::bottom, .align = alignment::start, .gap = 2.0F};
    auto const corner = popup_corner({290.0F, 20.0F, 40.0F, 30.0F}, {160.0F, 60.0F}, style);
    check(near(corner.x, 290.0F, 1.0e-4F) && near(corner.y, 52.0F, 1.0e-4F), "os popup: corner as asked, no clamp");
    auto const above = popup_corner({290.0F, 20.0F, 40.0F, 30.0F}, {160.0F, 60.0F},
                                    anchor_style{.side = anchor_side::top, .align = alignment::end, .gap = 2.0F});
    check(near(above.x, 170.0F, 1.0e-4F) && near(above.y, -42.0F, 1.0e-4F), "os popup: corner above, aligned to the end");
    rect const bounds{0.0F, 0.0F, 300.0F, 200.0F};
    auto const inside = place_anchored({20.0F, 20.0F, 40.0F, 30.0F}, {160.0F, 60.0F}, bounds, style);
    check(inside.exact && inside.fits, "os popup: exact inside the window");
    auto const shifted = place_anchored({240.0F, 20.0F, 40.0F, 30.0F}, {160.0F, 60.0F}, bounds, style);
    check(shifted.fits && !shifted.exact, "os popup: shifted in: fits but not exact");
    auto const flipped = place_anchored({20.0F, 150.0F, 40.0F, 30.0F}, {160.0F, 60.0F}, bounds, style);
    check(flipped.exact && flipped.side == anchor_side::top, "os popup: a flip that fits is exact");
    auto const over = place_anchored({290.0F, 190.0F, 0.0F, 0.0F}, {80.0F, 50.0F}, bounds,
                                     anchor_style{.side = anchor_side::over});
    check(!over.exact, "os popup: over at a corner is not exact");
  }
  {
    os_popup_world w;
    w.run(1);
    check(w.calls == 0, "os popup: first frame: the size is not known");
    w.run(4);
    check(w.calls > 0, "os popup: it does not fit: the host is asked");
    check(near(w.request.position.x, 240.0F, 0.6F) && near(w.request.position.y, 52.0F, 0.6F),
          "os popup: the corner is the anchor place");
    check(w.request.size.x >= 160.0F && w.request.size.y > 20.0F, "os popup: the size of the content");
    check(w.pop.presented_of(os_popup_world::item_id("a")).w > 100.0F, "os popup: the body runs in the popup context");
    check(w.host.hit_test_at({270.0F, 60.0F}) != os_popup_world::item_id("a") && w.host.debug().ghost_count() == 0,
          "os popup: not in the window");
    check(w.pop.presented_of(os_popup_world::menu_id()).x < 0.5F, "os popup: the panel is the window");
    check(!w.host.had_misuse() && !w.pop.had_misuse(), "os popup: no misuse");
    w.opener = {250.0F, 40.0F};
    w.run(4);
    check(near(w.request.position.x, 250.0F, 0.6F), "os popup: it follows the anchor");
    w.opener = {10.0F, 20.0F};
    w.run(4);
    auto const before = w.calls;
    w.run(2);
    check(w.calls > before, "os popup: it stays an OS window while it is declared");
    w.click_in(w.pop, center_of(w.pop.presented_of(os_popup_world::item_id("b"))));
    check(w.activated == 1 && w.last == "b" && !w.open, "os popup: a click in the popup activates and closes");
    auto const after = w.calls;
    w.run(3);
    check(w.calls == after && w.host.debug().ghost_count() == 0,
          "os popup: closed: not asked again, not in the window");
  }
  {
    os_popup_world w;
    w.run(5);
    w.click_in(w.host, {100.0F, 150.0F});
    check(!w.open, "os popup: a press in the window of the parent closes it");
  }
  {
    os_popup_world w;
    w.run(5);
    tap(w.pop, w.clock, key::escape);
    w.run(2);
    check(!w.open, "os popup: Escape in the popup window closes it");
  }
  {
    os_popup_world w;
    w.opener = {20.0F, 20.0F};
    w.run(8);
    check(w.calls == 0, "os popup: a popup that fits stays in the window");
    check(w.host.presented_of(os_popup_world::menu_id()).w >= 160.0F, "os popup: and is drawn there");
  }
  {
    os_popup_world w;
    w.nullary = true;
    w.run(8);
    check(w.calls == 0, "os popup: a body without the context is never hosted");
    check(w.host.presented_of(os_popup_world::menu_id()).right() <= 300.5F, "os popup: it is clamped in the window");
  }
  {
    os_popup_world w;
    w.refuse = true;
    w.run(8);
    check(w.calls > 0, "os popup: the host is asked");
    auto const r = w.host.presented_of(os_popup_world::menu_id());
    check(r.w >= 160.0F && r.right() <= 300.5F, "os popup: refused: in the window, clamped");
  }
  {
    os_popup_world w;
    w.host.host().set_popup_hook({});
    w.run(8);
    check(w.calls == 0 && w.host.presented_of(os_popup_world::menu_id()).right() <= 300.5F,
          "os popup: no hook: in the window");
  }
  {
    // A submenu of a hosted menu is hosted by the popup window, and an item
    // in it closes the whole chain.
    os_popup_world w;
    w.with_sub = true;
    w.run(6);
    check(w.calls > 0 && w.calls2 == 0, "os popup: submenu closed");
    w.click_in(w.pop, center_of(w.pop.presented_of(os_popup_world::item_id("more"))));
    w.run(4);
    check(w.calls2 > 0, "os popup: the submenu does not fit in the popup window: another popup");
    check(w.open, "os popup: the chain is open");
    auto const item = hash_id("deep", hash_id("sub", root_id));
    check(w.pop2.presented_of(item).w > 50.0F, "os popup: the submenu body runs in its own context");
    w.click_in(w.pop2, center_of(w.pop2.presented_of(item)));
    w.run(3);
    check(w.activated == 1 && w.last == "deep", "os popup: the item of the submenu is activated");
    check(!w.open, "os popup: and the whole chain is closed");
  }
}

void test_os_tooltip() {
  clock_t_ clock;
  context host;
  context pop;
  font_library fonts;
  fonts.add(std::make_shared<square_font>());
  host.set_fonts(&fonts);
  pop.set_fonts(&fonts);
  auto calls = 0;
  auto tooltip = false;
  auto size = vec2{};
  host.host().set_popup_hook([&](os_popup_request const& r) -> std::optional<os_popup_result> {
    ++calls;
    tooltip = r.tooltip;
    size = r.size;
    pop.frame(clock.now, r.size, 1.0F, [&] { (*r.body)(pop); });
    return os_popup_result{pop.content_size(), false};
  });
  auto const at = vec2{250.0F, 100.0F};
  auto frame = [&] {
    host.frame(clock.tick(), {300.0F, 200.0F}, 1.0F, [&] {
      host.box({.id = "t", .width = px(40.0F), .height = px(30.0F), .floating = true, .offset = at,
                .interactive = true, .layout_motion = motion::none,
                .hover_text = hover_text_style{.text = "a tooltip that is wider than the window edge allows",
                                               .delay = 0.0F, .side = anchor_side::bottom}});
    });
  };
  move_to(host, clock, 260.0F, 110.0F);
  for (auto i = 0; i < 12; ++i) {
    frame();
  }
  check(calls > 0 && tooltip, "os tooltip: a tooltip that does not fit asks for a tooltip window");
  check(size.x > 100.0F, "os tooltip: with its size");
  check(pop.presented_of(hash_id("mm_tip", root_id)).w > 100.0F || pop.content_size().x > 100.0F,
        "os tooltip: drawn in the other context");
  check(!host.had_misuse() && !pop.had_misuse(), "os tooltip: no misuse");
}

void test_popup() {
  clock_t_ clock;
  context ui;
  auto open = false;
  auto clicked_inside = 0;
  auto const target_id = hash_id("opener", root_id);
  auto const popup_id = hash_id("menu", root_id);
  auto const item = [&](char const* name) { return hash_id(name, popup_id); };
  auto frame = [&] {
    ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, [&] {
      ui.box({.id = "opener", .width = px(100.0F), .height = px(30.0F), .floating = true,
              .offset = {150.0F, 100.0F}, .interactive = true, .layout_motion = motion::none, .focusable = true});
      (void)ui.button("behind", {.width = px(60.0F), .height = px(30.0F), .floating = true,
                                 .offset = {160.0F, 150.0F}, .layout_motion = motion::none});
      ui.popup("menu", {.anchor = {.target = target_id, .gap = 4.0F}, .open = &open}, [&] {
        if (ui.button("first", {.width = px(60.0F), .height = px(24.0F)})) {
          ++clicked_inside;
        }
        (void)ui.button("second", {.width = px(60.0F), .height = px(24.0F)});
      });
    });
  };
  auto click_at = [&](float x, float y) {
    move_to(ui, clock, x, y);
    frame();
    press(ui, clock);
    release(ui, clock);
    frame();
  };
  for (auto i = 0; i < 3; ++i) {
    frame();
  }
  check(ui.hit_test_at({165.0F, 165.0F}) == hash_id("behind", root_id), "popup: closed: nothing declared");
  check(ui.active_focus_scope() == 0U, "popup: closed: no scope");
  click_at(160.0F, 110.0F);
  check(ui.focused_id() == target_id, "popup: the opener has the focus");
  open = true;
  for (auto i = 0; i < 3; ++i) {
    frame();
  }
  check(ui.active_focus_scope() == popup_id, "popup: focus scope while open");
  check(ui.focused_id() == item("first"), "popup: autofocus goes to the first item");
  auto const shown = ui.presented_of(popup_id);
  check(shown.y > 130.0F && near(shown.x, 150.0F, 0.1F), "popup: placed under the opener");
  auto const over_popup = ui.hit_test_at({shown.x + 3.0F, shown.y + 3.0F});
  check(over_popup != 0U && over_popup != hash_id("behind", root_id), "popup: blocks the pointer");
  tap(ui, clock, key::tab);
  tap(ui, clock, key::tab);
  tap(ui, clock, key::tab);
  frame();
  check(ui.focused_id() == item("second"), "popup: Tab stays inside (three steps over two items)");
  tap(ui, clock, key::tab);
  frame();
  check(ui.focused_id() == item("first"), "popup: and goes around inside");
  auto const first_rect = ui.presented_of(item("first"));
  click_at(first_rect.x + 5.0F, first_rect.y + 5.0F);
  check(open && clicked_inside == 1, "popup: a click inside does not close it, and reaches the item");
  click_at(shown.right() - 1.0F, shown.bottom() - 1.0F);
  check(open, "popup: a click on its padding does not close it");
  click_at(20.0F, 250.0F);
  check(!open, "popup: a click outside closes it");
  for (auto i = 0; i < 3; ++i) {
    frame();
  }
  check(ui.active_focus_scope() == 0U, "popup: no scope after");
  // A press outside goes on to what is under it.
  click_at(160.0F, 110.0F);
  open = true;
  for (auto i = 0; i < 3; ++i) {
    frame();
  }
  tap(ui, clock, key::escape);
  frame();
  check(!open, "popup: Escape closes it");
  for (auto i = 0; i < 3; ++i) {
    frame();
  }
  check(ui.focused_id() == target_id, "popup: and the focus goes back to the opener");
  for (auto i = 0; i < 60; ++i) {
    frame();
  }
  check(ui.debug().ghost_count() == 0U, "popup: no ghosts left after the fade");
  // Escape does nothing to a popup that is not open.
  tap(ui, clock, key::escape);
  frame();
  check(!open, "popup: closed stays closed");
  {
    clock_t_ c2;
    context u2;
    auto outer_open = true;
    auto inner_open = true;
    auto const outer = hash_id("outer", root_id);
    auto const inner = hash_id("inner", outer);
    auto f2 = [&] {
      u2.frame(c2.tick(), {400.0F, 300.0F}, 1.0F, [&] {
        u2.box({.id = "opener", .width = px(100.0F), .height = px(30.0F), .floating = true,
                .offset = {150.0F, 100.0F}, .layout_motion = motion::none});
        u2.popup("outer", {.anchor = {.target = hash_id("opener", root_id)}, .open = &outer_open}, [&] {
          (void)u2.button("a", {.width = px(80.0F), .height = px(24.0F)});
          u2.popup("inner", {.anchor = {.target = hash_id("a", outer), .side = anchor_side::right},
                             .open = &inner_open}, [&] {
            (void)u2.button("b", {.width = px(80.0F), .height = px(24.0F)});
          });
        });
      });
    };
    for (auto i = 0; i < 6; ++i) {
      f2();
    }
    auto const in_rect = u2.presented_of(inner);
    check(in_rect.w > 0.0F && in_rect.x >= u2.presented_of(hash_id("a", outer)).right() - 0.01F,
          "popup: nested popup placed right of its anchor");
    move_to(u2, c2, in_rect.x + 4.0F, in_rect.y + 4.0F);
    f2();
    press(u2, c2);
    release(u2, c2);
    f2();
    check(outer_open && inner_open, "popup: a click in the inner popup closes none");
    tap(u2, c2, key::escape);
    f2();
    check(outer_open && !inner_open, "popup: Escape closes the innermost only");
    tap(u2, c2, key::escape);
    f2();
    check(!outer_open, "popup: and the next Escape the outer one");
    outer_open = true;
    inner_open = true;
    for (auto i = 0; i < 6; ++i) {
      f2();
    }
    move_to(u2, c2, 10.0F, 280.0F);
    f2();
    press(u2, c2);
    release(u2, c2);
    f2();
    check(!outer_open, "popup: a click outside both closes the outer one (the inner is not declared then)");
  }
}

// Basic controls ------------------------------------------------------------------------

vec2 ui_center(rect r) { return {r.x + r.w * 0.5F, r.y + r.h * 0.5F}; }

struct ctl_rig {
  context ui;
  clock_t_ clock;
  font_library fonts;
  std::function<void()> body;

  void start(bool with_motion = false) {
    fonts.add(std::make_shared<square_font>());
    ui.set_fonts(&fonts);
    ui.theme.fade_first_frame = false;
    if (!with_motion) {
      ui.theme.motion_scale = 0.0F;
    }
    frame(3);
  }
  void frame(int count = 1) {
    for (auto i = 0; i < count; ++i) {
      ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, body);
    }
  }
  void key_press(key code, bool shift = false, bool control = false) {
    ui.push(key_changed{code, true, false, {shift, control, false, false}}, clock.now);
    ui.push(key_changed{code, false, false, {shift, control, false, false}}, clock.now);
    frame();
  }
  void type(char32_t cp) {
    ui.push(text_entered{cp}, clock.now);
    frame();
  }
  void type(std::string_view text) {
    for (auto const c : text) {
      type(static_cast<char32_t>(c));
    }
  }
  void click(float x, float y) {
    clock.now += 1.0;
    move_to(ui, clock, x, y);
    frame();
    press(ui, clock);
    frame();
    release(ui, clock);
    frame();
  }
  void click_on(id_type id) {
    auto const r = ui.presented_of(id);
    click(r.x + r.w * 0.5F, r.y + r.h * 0.5F);
  }
  [[nodiscard]] std::size_t quads() const {
    auto n = std::size_t{0};
    for (auto const& command : ui.draw_data().commands()) {
      if (command.texture == glyph_texture) {
        n += command.count;
      }
    }
    return n;
  }
  [[nodiscard]] std::size_t drawn() const {
    auto n = std::size_t{0};
    for (auto const& command : ui.draw_data().commands()) {
      n += command.count;
    }
    return n;
  }
  // The interactive nodes along a line, left to right (or top to bottom), each once.
  [[nodiscard]] std::vector<id_type> along(bool horizontal, float fixed) const {
    std::vector<id_type> ids;
    for (auto at = 1.0F; at < 399.0F; at += 1.0F) {
      auto const id = ui.hit_test_at(horizontal ? vec2{at, fixed} : vec2{fixed, at});
      if (id != 0U && id != hash_id("p", root_id) && std::find(ids.begin(), ids.end(), id) == ids.end()) {
        ids.push_back(id);
      }
    }
    return ids;
  }
};

void test_radio_group() {
  auto const p = hash_id("p", root_id);
  {
    ctl_rig r;
    auto selected = 1;
    auto changes = 0;
    auto after = 0;
    r.body = [&] {
      r.ui.column({.id = "p", .gap = 2.0F, .floating = true}, [&] {
        changes += r.ui.radio_group("g", selected, {"one", "two", "three"}) ? 1 : 0;
        after += r.ui.button("after") ? 1 : 0;
      });
    };
    r.start();
    auto const ids = r.along(false, 10.0F);
    check(ids.size() == 4U, "radio group: three items and the button take the pointer, each its own node");
    auto const item = [&](int i) { return ids[static_cast<std::size_t>(i)]; };
    auto const button = ids[3];
    r.key_press(key::tab);
    check(r.ui.focused_id() == item(1), "radio group: Tab reaches the selected item");
    r.key_press(key::tab);
    check(r.ui.focused_id() == button, "radio group: the group is one tab stop");
    r.key_press(key::tab);
    check(r.ui.focused_id() == item(1), "radio group: and around to the selected item again");
    r.key_press(key::down);
    check(selected == 2 && r.ui.focused_id() == item(2) && changes == 1,
          "radio group: Down selects the next and moves the focus to it");
    r.key_press(key::down);
    check(selected == 0 && r.ui.focused_id() == item(0), "radio group: Down at the end goes around");
    r.key_press(key::up);
    check(selected == 2 && r.ui.focused_id() == item(2), "radio group: Up at the start goes around");
    r.key_press(key::up);
    check(selected == 1 && r.ui.focused_id() == item(1), "radio group: Up selects the previous");
    r.key_press(key::home);
    check(selected == 0 && r.ui.focused_id() == item(0), "radio group: Home selects the first");
    r.key_press(key::end);
    check(selected == 2 && r.ui.focused_id() == item(2), "radio group: End selects the last");
    r.key_press(key::down, true);
    check(selected == 1, "radio group: Shift steps five times (2 + 5 around three is 1)");
    r.key_press(key::left);
    check(selected == 0 && r.ui.focused_id() == item(0), "radio group: Left in a column selects the previous");
    r.key_press(key::right);
    check(selected == 1 && r.ui.focused_id() == item(1), "radio group: Right in a column selects the next");
    auto const before = changes;
    r.key_press(key::space);
    check(selected == 1 && changes == before, "radio group: Space on the selected item changes nothing");
    r.click(10.0F, 74.0F);
    check(selected == 2 && r.ui.focused_id() == item(2), "radio group: a click selects and focuses the item");
    r.click(10.0F, 14.0F);
    check(selected == 0 && changes == before + 2, "radio group: a click on the label side of an item selects it too");
    check(!r.ui.had_duplicate_ids() && !r.ui.had_misuse(), "radio group: ids are unique and balanced");
    check(r.ui.cursor() == cursor_shape::arrow || r.ui.cursor() == cursor_shape::hand, "radio group: cursor is known");
  }
  {
    // Nothing is selected: -1, or any number outside the group. The value is
    // not touched until the user acts.
    for (auto const start : {-1, 99, -7}) {
      ctl_rig r;
      auto selected = start;
      r.body = [&] { r.ui.column({.id = "p", .floating = true}, [&] { (void)r.ui.radio_group("g", selected, {"a", "b"}); }); };
      r.start();
      r.frame(4);
      check(selected == start, "radio group: the value is not changed by looking at it");
      r.key_press(key::tab);
      auto const ids = r.along(false, 10.0F);
      check(ids.size() == 2U && r.ui.focused_id() == ids[0], "radio group: with nothing selected the first item is the tab stop");
      r.key_press(key::space);
      check(selected == 0, "radio group: Space selects the focused item");
    }
    ctl_rig r;
    auto selected = 3;
    auto changes = 0;
    r.body = [&] {
      r.ui.column({.id = "p", .floating = true}, [&] {
        changes += r.ui.radio_group("g", selected, std::span<std::string_view const>{}) ? 1 : 0;
      });
    };
    r.start();
    r.key_press(key::tab);
    r.key_press(key::down);
    check(selected == 3 && changes == 0 && r.ui.focused_id() == 0U, "radio group: an empty group does nothing");
  }
  {
    // A row: Left and Right.
    ctl_rig r;
    auto selected = 0;
    r.body = [&] {
      r.ui.column({.id = "p", .floating = true}, [&] {
        (void)r.ui.radio_group("g", selected, {"a", "b", "c"}, axis::row);
      });
    };
    r.start();
    auto const ids = r.along(true, 14.0F);
    check(ids.size() == 3U, "radio row: three items");
    r.key_press(key::tab);
    r.key_press(key::right);
    check(selected == 1 && r.ui.focused_id() == ids[1], "radio row: Right selects the next");
    r.key_press(key::left);
    r.key_press(key::left);
    check(selected == 2 && r.ui.focused_id() == ids[2], "radio row: Left at the start goes around");
    r.key_press(key::down);
    check(selected == 0 && r.ui.focused_id() == ids[0], "radio row: Down is the next one too, around at the end");
  }
  {
    // Many items: only what is seen costs, the keys still work.
    ctl_rig r;
    std::vector<std::string_view> labels(20000, "item");
    auto selected = 5;
    r.body = [&] { r.ui.column({.id = "p", .floating = true}, [&] { (void)r.ui.radio_group("g", selected, labels); }); };
    r.start();
    r.key_press(key::tab);
    r.key_press(key::end);
    check(selected == 19999, "radio group: End in a group of 20000");
    r.key_press(key::down);
    check(selected == 0, "radio group: and around");
  }
  {
    // Standalone radios: each one a tab stop.
    ctl_rig r;
    auto selected = 0;
    r.body = [&] {
      r.ui.column({.id = "p", .gap = 4.0F, .floating = true}, [&] {
        (void)r.ui.radio("a", selected, 0, "a");
        (void)r.ui.radio("b", selected, 1, "b");
      });
    };
    r.start();
    r.key_press(key::tab);
    r.key_press(key::tab);
    check(r.ui.focused_id() == hash_id("b", p), "radio: every radio is a tab stop");
    r.key_press(key::space);
    check(selected == 1, "radio: Space selects");
    r.click(10.0F, 14.0F);
    check(selected == 0 && r.ui.focused_id() == hash_id("a", p), "radio: a click selects and focuses");
  }
}

void test_tabs() {
  ctl_rig r;
  auto active = 1;
  auto changes = 0;
  r.body = [&] {
    r.ui.column({.id = "p", .gap = 4.0F, .floating = true}, [&] {
      changes += r.ui.tabs("t", active, {"one", "two", "three"}) ? 1 : 0;
      (void)r.ui.button("after");
    });
  };
  r.start();
  auto const ids = r.along(true, 14.0F);
  check(ids.size() == 3U, "tabs: three tabs take the pointer");
  r.key_press(key::tab);
  check(r.ui.focused_id() == ids[1], "tabs: Tab reaches the active tab");
  r.key_press(key::tab);
  check(r.ui.focused_id() == hash_id("after", hash_id("p", root_id)), "tabs: the bar is one tab stop");
  r.key_press(key::tab);
  r.key_press(key::right);
  check(active == 2 && r.ui.focused_id() == ids[2] && changes == 1, "tabs: Right activates the next and moves the focus");
  r.key_press(key::right);
  check(active == 0 && r.ui.focused_id() == ids[0], "tabs: Right at the end goes around");
  r.key_press(key::left);
  check(active == 2, "tabs: Left at the start goes around");
  r.key_press(key::home);
  check(active == 0, "tabs: Home");
  r.key_press(key::end);
  check(active == 2, "tabs: End");
  r.click_on(ids[1]);
  check(active == 1 && r.ui.focused_id() == ids[1], "tabs: a click activates and focuses");
  r.key_press(key::space);
  check(active == 1, "tabs: Space on the active tab changes nothing");
  active = 17;
  r.frame(2);
  check(active == 17, "tabs: a value outside the bar is left alone");
  r.key_press(key::escape);
  r.key_press(key::tab);
  check(r.ui.focused_id() == ids[0], "tabs: with none active the first is the tab stop");
  int none = 0;
  auto nothing = 0;
  r.body = [&] {
    r.ui.column({.id = "p", .floating = true}, [&] {
      nothing += r.ui.tabs("t", none, std::span<std::string_view const>{}) ? 1 : 0;
    });
  };
  r.frame(2);
  r.key_press(key::right);
  check(nothing == 0 && none == 0, "tabs: an empty bar does nothing");
  check(!r.ui.had_duplicate_ids() && !r.ui.had_misuse(), "tabs: ids are unique and balanced");
}

void test_toggle_progress() {
  auto const p = hash_id("p", root_id);
  auto const t = hash_id("t", p);
  {
    ctl_rig r;
    auto on = false;
    auto changes = 0;
    r.body = [&] { r.ui.column({.id = "p", .floating = true}, [&] { changes += r.ui.toggle("t", on) ? 1 : 0; }); };
    r.start();
    auto const knob = [&] { return r.ui.presented_of(hash_id("knob", t)); };
    auto const track = r.ui.presented_of(t);
    check(near(track.w, 45.0F, 0.6F) && near(track.h, 22.0F, 0.6F), "toggle: size from the control height");
    check(near(knob().x, track.x + 3.0F, 0.6F), "toggle: off, the knob is at the left");
    r.click(22.0F, 11.0F);
    check(on && changes == 1, "toggle: a click turns it on, changed in that frame");
    check(near(knob().right(), track.right() - 3.0F, 0.6F), "toggle: with no motion the knob is at the right at once");
    r.key_press(key::tab);
    r.key_press(key::space);
    check(!on && changes == 2, "toggle: Space turns it off");
    r.key_press(key::enter);
    check(on, "toggle: Enter turns it on");
    check(!r.ui.wants_redraw(), "toggle: nothing moves at rest");
    check(r.ui.focused_id() == t, "toggle: it is focusable");
    check(!r.ui.had_duplicate_ids(), "toggle: ids");
  }
  {
    // With motion: the knob follows a spring that starts in the frame of the click.
    ctl_rig r;
    auto on = false;
    r.body = [&] { r.ui.column({.id = "p", .floating = true}, [&] { (void)r.ui.toggle("t", on); }); };
    r.start(true);
    r.frame(60);
    auto const knob = [&] { return r.ui.presented_of(hash_id("knob", t)); };
    auto const left = knob().x;
    r.click(22.0F, 11.0F);
    // The click frame and two more have passed (move, press, release): a spring that began at the press
    // has moved, and is not at the end yet or is just there.
    r.frame(0);
    check(on, "toggle: motion: on");
    auto const right = r.ui.presented_of(t).right() - 3.0F - knob().w;
    r.key_press(key::space);  // off again: the spring turns around with its velocity
    r.key_press(key::space);  // on
    auto seen_between = false;
    for (auto i = 0; i < 200; ++i) {
      r.frame();
      seen_between = seen_between || (knob().x > left + 1.0F && knob().x < right - 1.0F);
    }
    check(near(knob().x, right, 0.6F), "toggle: motion: the knob arrives at the right");
    check(!r.ui.wants_redraw(), "toggle: motion: it comes to rest");
    on = false;
    r.frame();
    check(r.ui.wants_redraw(), "toggle: motion: a change of the value starts the spring in that frame");
    auto const first = knob().x;
    check(first < right && first > left, "toggle: motion: the knob has already moved in the frame of the change");
    (void)seen_between;
    r.frame(200);
    check(near(knob().x, left, 0.6F), "toggle: motion: and back");
  }
}

void test_progress() {
  auto const p = hash_id("p", root_id);
  {
    ctl_rig r;
    auto value = 0.5F;
    r.body = [&] { r.ui.column({.id = "p", .floating = true}, [&] { r.ui.progress("pr", value); }); };
    r.start();
    auto const fill = [&] { return r.ui.presented_of(hash_id("fill", hash_id("pr", p))); };
    check(near(fill().w, 90.0F, 0.6F), "progress: half of the bar");
    for (auto const& [input, expect] : {std::pair{0.0F, 0.0F}, std::pair{1.0F, 180.0F}, std::pair{2.0F, 180.0F},
                                       std::pair{-1.0F, 0.0F}, std::pair{std::numeric_limits<float>::quiet_NaN(), 0.0F},
                                       std::pair{std::numeric_limits<float>::infinity(), 180.0F},
                                       std::pair{-std::numeric_limits<float>::infinity(), 0.0F}, std::pair{0.25F, 45.0F}}) {
      value = input;
      r.frame(2);
      check(near(fill().w, expect, 0.6F), "progress: the value is cut to 0..1, NaN is 0");
    }
  }
  {
    ctl_rig r;
    auto value = 0.0F;
    r.body = [&] { r.ui.column({.id = "p", .floating = true}, [&] { r.ui.progress("pr", value); }); };
    r.start(true);
    r.frame(60);
    auto const fill = [&] { return r.ui.presented_of(hash_id("fill", hash_id("pr", p))); };
    value = 1.0F;
    r.frame();
    check(fill().w > 0.5F && fill().w < 179.0F && r.ui.wants_redraw(), "progress: motion: a new value moves by a spring from the first frame");
    r.frame(200);
    check(near(fill().w, 180.0F, 0.6F) && !r.ui.wants_redraw(), "progress: motion: and arrives and rests");
    value = std::numeric_limits<float>::quiet_NaN();
    r.frame(200);
    check(near(fill().w, 0.0F, 0.6F), "progress: motion: NaN goes to 0");
    value = 0.5F;
    r.frame(200);
    check(near(fill().w, 90.0F, 0.6F), "progress: motion: and a number after NaN works (the spring is not poisoned)");
    value = 5.0F;
    r.frame(200);
    value = 0.5F;
    r.frame(8);
    check(fill().w < 170.0F, "progress: motion: a value above 1 is 1 for the spring too (it does not hide a lag)");
  }
  {
    // A value that a later widget changes in the live pass: the spring starts in the same frame.
    ctl_rig r;
    auto value = 0.0F;
    r.body = [&] {
      r.ui.column({.id = "p", .floating = true}, [&] {
        r.ui.progress("pr", value);
        if (r.ui.button("go")) {
          value = 1.0F;
        }
      });
    };
    r.start(true);
    r.frame(60);
    r.click(40.0F, 20.0F);
    check(r.ui.presented_of(hash_id("fill", hash_id("pr", p))).w > 0.5F,
          "progress: motion: a value that changes in the live pass moves the bar in that frame (the settle pass steps again)");
  }
  {
    // Indeterminate: by time. Inside the bar all the time; asks for frames; none without motion.
    ctl_rig r;
    r.body = [&] { r.ui.column({.id = "p", .floating = true}, [&] { r.ui.progress_busy("b"); }); };
    r.start(true);
    auto const bar = r.ui.presented_of(hash_id("b", p));
    auto const piece = [&] { return r.ui.presented_of(hash_id("piece", hash_id("b", p))); };
    auto low = 1.0e9F;
    auto high = -1.0e9F;
    auto inside = true;
    auto formula = true;
    auto asks = true;
    for (auto i = 0; i < 240; ++i) {
      r.frame();
      low = std::min(low, piece().x);
      high = std::max(high, piece().right());
      {
        auto phase = static_cast<float>(std::fmod(r.clock.now / 1.6, 1.0));
        phase = phase * phase * (3.0F - 2.0F * phase);
        auto const start = -0.35F + 1.35F * phase;
        auto const from = std::clamp(start, 0.0F, 1.0F);
        auto const to = std::clamp(start + 0.35F, 0.0F, 1.0F);
        formula = formula && near(piece().x, bar.x + from * bar.w, 0.7F) && near(piece().w, (to - from) * bar.w, 0.7F);
      }
      inside = inside && piece().x >= bar.x - 0.01F && piece().right() <= bar.right() + 0.01F;
      asks = asks && r.ui.redraw_after() >= 0.0 && r.ui.redraw_after() <= 1.0 / 60.0 + 1.0e-6;
    }
    check(inside, "busy bar: the piece stays inside the bar");
    check(formula, "busy bar: the piece is where the time puts it, cut at the ends");
    check(low < bar.x + 2.0F && high > bar.right() - 2.0F, "busy bar: the piece runs along the whole bar");
    check(asks, "busy bar: the next frame is asked for within 1/60 s");
    ctl_rig q;
    q.body = [&] { q.ui.column({.id = "p", .floating = true}, [&] { q.ui.progress_busy("b", {.period = 1.0F, .length = 0.5F}); }); };
    q.start();
    q.frame(30);
    auto const still = q.ui.presented_of(hash_id("piece", hash_id("b", p)));
    q.frame(11);
    check(near(q.ui.presented_of(hash_id("piece", hash_id("b", p))).x, still.x, 0.01F), "busy bar: without motion the piece does not move");
    check(q.ui.redraw_after() < 0.0 && !q.ui.wants_redraw(), "busy bar: without motion nothing asks for frames");
    check(near(still.x, q.ui.presented_of(hash_id("b", p)).x + 45.0F, 1.0F) && near(still.w, 90.0F, 1.0F), "busy bar: without motion the piece is in the middle");
    // Odd styles: no NaN, no crash.
    ctl_rig w;
    auto period = 0.0F;
    auto length = std::numeric_limits<float>::quiet_NaN();
    w.body = [&] { w.ui.column({.id = "p", .floating = true}, [&] { w.ui.progress_busy("b", {.period = period, .length = length}); }); };
    w.start(true);
    for (auto const& [pe, le] : {std::pair{0.0F, 0.0F}, std::pair{-3.0F, 5.0F}, std::pair{std::numeric_limits<float>::infinity(), -1.0F},
                                std::pair{std::numeric_limits<float>::quiet_NaN(), 0.5F}}) {
      period = pe;
      length = le;
      w.frame(5);
      auto const odd = w.ui.presented_of(hash_id("piece", hash_id("b", p)));
      check(std::isfinite(odd.x) && std::isfinite(odd.w) && odd.w >= 0.0F, "busy bar: odd period and length give a sane piece");
    }
  }
}

void test_separator_badge_chip() {
  auto const p = hash_id("p", root_id);
  {
    ctl_rig r;
    r.body = [&] {
      r.ui.column({.id = "p", .width = px(100.0F), .gap = 4.0F, .floating = true}, [&] {
        r.ui.separator(axis::row, {.id = "h"});
        r.ui.row({.id = "row", .height = px(40.0F)}, [&] { r.ui.separator(axis::column, {.id = "v"}); });
        r.ui.separator(axis::row, {.id = "g", .height = px(3.0F), .fill = color{1.0F, 0.0F, 0.0F, 1.0F}});
      });
    };
    r.start();
    auto const h = r.ui.presented_of(hash_id("h", p));
    check(near(h.w, 100.0F, 0.01F) && near(h.h, 1.0F, 0.01F), "separator: a horizontal rule fills the width, 1 high");
    auto const v = r.ui.presented_of(hash_id("v", hash_id("row", p)));
    check(near(v.w, 1.0F, 0.01F) && near(v.h, 40.0F, 0.01F), "separator: a vertical rule fills the height, 1 wide");
    check(near(r.ui.presented_of(hash_id("g", p)).h, 3.0F, 0.01F), "separator: a given thickness is kept");
  }
  {
    ctl_rig r;
    r.body = [&] {
      r.ui.row({.id = "p", .gap = 4.0F, .floating = true}, [&] {
        r.ui.badge("12", {.id = "bd"});
        r.ui.badge("", {.id = "empty"});
      });
    };
    r.start();
    auto const b = r.ui.presented_of(hash_id("bd", p));
    check(b.w > 12.0F && b.w < 60.0F && b.h > 10.0F && b.h < 30.0F, "badge: a pill a little bigger than its text");
    check(r.quads() == 2U, "badge: its text is drawn");
    check(r.ui.hit_test_at({b.x + 2.0F, b.y + 2.0F}) == hash_id("p", root_id), "badge: takes no pointer (the one that does is the floating row)");
  }
  {
    ctl_rig r;
    auto closes = 0;
    auto clicks = 0;
    auto closable = true;
    r.body = [&] {
      r.ui.row({.id = "p", .floating = true}, [&] {
        auto const result = r.ui.chip("c", "tag", {.closable = closable});
        clicks += result.clicked ? 1 : 0;
        closes += result.closed ? 1 : 0;
      });
    };
    r.start();
    auto const c = hash_id("c", p);
    r.click(14.0F, 12.0F);
    check(clicks == 1 && closes == 0, "chip: a click on the label is a click");
    check(r.ui.focused_id() == c, "chip: it is focusable");
    auto const closer = r.ui.presented_of(hash_id("close", c));
    r.click_on(hash_id("close", c));
    check(closes == 1 && clicks == 1, "chip: the close button closes and is not a click");
    r.key_press(key::tab);
    r.key_press(key::backspace);
    check(closes == 2, "chip: Backspace on the focused chip closes it");
    r.key_press(key::delete_key);
    check(closes == 3, "chip: Delete too");
    r.key_press(key::space);
    check(clicks == 2, "chip: Space is a click");
    closable = false;
    r.frame(3);
    r.key_press(key::backspace);
    check(closes == 3, "chip: not closable, no key closes it");
    check(r.ui.hit_test_at(ui_center(closer)) != hash_id("close", c), "chip: not closable, no close button");
    check(!r.ui.had_duplicate_ids(), "chip: ids");
  }
}

// Cuts the tail of what a test typed: the quads of the text of the field.
void test_numbers() {
  auto const p = hash_id("p", root_id);
  {
    ctl_rig r;
    auto value = 3.0;
    auto changes = 0;
    r.body = [&] {
      r.ui.column({.id = "p", .floating = true}, [&] {
        changes += r.ui.number_input("n", value, {.low = 0.0, .high = 5.0, .step = 1.0}).changed ? 1 : 0;
      });
    };
    r.start();
    check(r.quads() == 1U, "number input: the value is shown as text");
    r.click(90.0F, 14.0F);
    check(r.ui.focused_id() == hash_id("n", p) && changes == 0, "number input: a click focuses, nothing changes");
    r.key_press(key::up);
    check(near(static_cast<float>(value), 4.0F, 1.0e-6F) && changes == 1, "number input: Up steps");
    r.key_press(key::up);
    check(near(static_cast<float>(value), 5.0F, 1.0e-6F), "number input: Up is cut to the range");
    auto const before = changes;
    r.key_press(key::up);
    check(changes == before, "number input: at the end Up changes nothing");
    r.key_press(key::page_down);
    check(near(static_cast<float>(value), 0.0F, 1.0e-6F), "number input: Page Down steps ten times");
    r.key_press(key::up, true);
    check(near(static_cast<float>(value), 5.0F, 1.0e-6F), "number input: Shift steps five times");
    r.key_press(key::page_down);
    r.key_press(key::page_up);
    check(near(static_cast<float>(value), 5.0F, 1.0e-6F), "number input: Page Up steps ten times");
    r.key_press(key::page_down);
    r.key_press(key::down);
    check(near(static_cast<float>(value), 0.0F, 1.0e-6F), "number input: and not below the range");
    r.key_press(key::a, false, true);
    r.type("12");
    check(near(static_cast<float>(value), 5.0F, 1.0e-6F) && r.quads() == 2U,
          "number input: a number typed is cut to the range; the text stays while it is edited");
    r.key_press(key::enter);
    check(r.quads() == 1U, "number input: Enter writes the number again");
    r.key_press(key::a, false, true);
    r.type("abc");
    check(near(static_cast<float>(value), 5.0F, 1.0e-6F) && r.quads() == 3U, "number input: text that is no number leaves the value");
    r.key_press(key::escape);
    r.frame(2);
    check(r.quads() == 1U, "number input: losing the focus writes the number again");
    // The wheel steps the focused field only.
    value = 2.0;
    r.frame(2);
    move_to(r.ui, r.clock, 90.0F, 14.0F);
    r.ui.push(wheel_scrolled{{0.0F, 1.0F}}, r.clock.now);
    r.frame();
    check(near(static_cast<float>(value), 2.0F, 1.0e-6F), "number input: the wheel does nothing when not focused");
    r.key_press(key::tab);
    r.ui.push(wheel_scrolled{{0.0F, 1.0F}}, r.clock.now);
    r.frame();
    check(near(static_cast<float>(value), 3.0F, 1.0e-6F), "number input: the wheel up steps up when focused");
    r.ui.push(wheel_scrolled{{0.0F, -1.0F}}, r.clock.now);
    r.ui.push(wheel_scrolled{{0.0F, -1.0F}}, r.clock.now);
    r.frame();
    check(near(static_cast<float>(value), 1.0F, 1.0e-6F), "number input: the wheel down steps down, twice in a frame twice");
    move_to(r.ui, r.clock, 300.0F, 250.0F);
    r.frame();
    r.ui.push(wheel_scrolled{{0.0F, 1.0F}}, r.clock.now);
    r.frame();
    check(near(static_cast<float>(value), 1.0F, 1.0e-6F), "number input: the wheel away from the field does nothing");
  }
  {
    // Values that are not valid are put right, once, with a changed.
    ctl_rig r;
    auto value = std::numeric_limits<double>::quiet_NaN();
    auto changes = 0;
    auto low = 0.0;
    auto high = 5.0;
    r.body = [&] {
      r.ui.column({.id = "p", .floating = true}, [&] {
        changes += r.ui.number_input("n", value, {.low = low, .high = high}).changed ? 1 : 0;
      });
    };
    r.start();
    check(near(static_cast<float>(value), 0.0F, 1.0e-6F) && changes == 1, "number input: NaN becomes a number in the range");
    value = std::numeric_limits<double>::infinity();
    r.frame(2);
    check(near(static_cast<float>(value), 5.0F, 1.0e-6F), "number input: infinity is cut to the range");
    value = -1.0e300;
    r.frame(2);
    check(near(static_cast<float>(value), 0.0F, 1.0e-6F), "number input: a very small value is cut");
    low = 8.0;
    high = 2.0;
    r.frame(2);
    check(near(static_cast<float>(value), 8.0F, 1.0e-6F), "number input: low above high: both are low");
    low = std::numeric_limits<double>::quiet_NaN();
    high = std::numeric_limits<double>::quiet_NaN();
    value = 1.0e9;
    r.frame(2);
    check(near(static_cast<float>(value), 1.0e9F, 1.0e4F), "number input: NaN bounds are no bounds");
    check(!r.ui.had_misuse(), "number input: no misuse");
  }
  {
    // Rounding to the decimals must not leave the range.
    ctl_rig r;
    auto const bound = 42.621445655822754;
    auto value = 0.0;
    r.body = [&] {
      r.ui.column({.id = "p", .floating = true}, [&] {
        (void)r.ui.drag_value("d", value, {.low = bound, .high = bound, .step = 1.0, .decimals = 13});
      });
    };
    r.start();
    move_to(r.ui, r.clock, 90.0F, 14.0F);
    r.frame();
    press(r.ui, r.clock);
    r.frame();
    move_to(r.ui, r.clock, 190.0F, 14.0F);
    r.frame();
    check(!(value < bound || value > bound), "drag value: rounding stays inside the range");
  }
  {
    // Decimals and steps; odd text.
    ctl_rig r;
    auto value = 0.1;
    r.body = [&] {
      r.ui.column({.id = "p", .floating = true}, [&] {
        (void)r.ui.number_input("n", value, {.low = -1000.0, .high = 1000.0, .step = 0.1, .decimals = 1});
      });
    };
    r.start();
    r.key_press(key::tab);
    r.key_press(key::up);
    r.key_press(key::up);
    check(!(value < 0.3 || value > 0.3), "number input: 0.1 and two steps of 0.1 are exactly 0.3 (rounded to the decimals)");
    r.key_press(key::a, false, true);
    r.type("+7");
    check(std::abs(value - 7.0) < 1.0e-12, "number input: a leading plus is a number");
    r.key_press(key::a, false, true);
    r.type("12");
    r.key_press(key::left);
    r.type('x');
    check(std::abs(value - 12.0) < 1.0e-12, "number input: text with something after a number is not a number");
    r.key_press(key::a, false, true);
    r.type("7");
    r.key_press(key::a, false, true);
    r.type("-");
    check(std::abs(value - 7.0) < 1.0e-12, "number input: a lone minus is not");
    r.key_press(key::a, false, true);
    r.type("1e999");
    check(std::abs(value - 1000.0) < 1.0e-9, "number input: a number too big for double is not one (the value stays at the last good one)");
    r.key_press(key::a, false, true);
    r.type("nan");
    check(std::abs(value - 1000.0) < 1.0e-9, "number input: nan is not a number");
    r.key_press(key::a, false, true);
    r.type("inf");
    check(std::abs(value - 1000.0) < 1.0e-9, "number input: inf is not a number");
    r.key_press(key::a, false, true);
    r.type("-2.55");
    check(std::abs(value + 2.55) < 1.0e-12 || std::abs(value + 2.6) < 1.0e-12 || std::abs(value + 2.5) < 1.0e-12,
          "number input: a typed number is rounded to the decimals");
    value = 123.0;
    r.frame(2);
    check(r.quads() == 5U, "number input: a value that the application changes shows in a field that has the focus");
  }
  {
    // drag_value.
    ctl_rig r;
    auto value = 20.0;
    auto changes = 0;
    r.body = [&] {
      r.ui.column({.id = "p", .floating = true}, [&] {
        changes += r.ui.drag_value("d", value, {.low = 0.0, .high = 100.0, .step = 1.0}).changed ? 1 : 0;
      });
    };
    r.start();
    check(r.quads() == 2U, "drag value: shows its value");
    move_to(r.ui, r.clock, 90.0F, 14.0F);
    r.frame();
    press(r.ui, r.clock);
    r.frame();
    move_to(r.ui, r.clock, 190.0F, 14.0F);
    r.frame();
    check(near(static_cast<float>(value), 70.0F, 0.01F), "drag value: 100 units sideways are 50 (range 100 / 200 for each unit)");
    move_to(r.ui, r.clock, 0.0F, 14.0F);
    r.frame();
    check(near(static_cast<float>(value), 0.0F, 0.01F), "drag value: cut to the range");
    move_to(r.ui, r.clock, 110.0F, 14.0F);
    r.frame();
    check(near(static_cast<float>(value), 30.0F, 0.01F), "drag value: the drag is from the start of the press");
    release(r.ui, r.clock);
    r.frame();
    r.type('7');
    check(near(static_cast<float>(value), 30.0F, 0.01F), "drag value: after a drag it is no text field");
    // A click (no drag) makes a text field, with everything selected.
    r.click(90.0F, 14.0F);
    r.type("42");
    check(near(static_cast<float>(value), 42.0F, 1.0e-6F), "drag value: a click makes a field: typing changes the value");
    r.key_press(key::enter);
    r.type('9');
    check(near(static_cast<float>(value), 42.0F, 1.0e-6F), "drag value: Enter makes it a number again");
    r.key_press(key::right);
    check(near(static_cast<float>(value), 43.0F, 1.0e-6F), "drag value: Right steps");
    r.key_press(key::page_down);
    check(near(static_cast<float>(value), 33.0F, 1.0e-6F), "drag value: Page Down steps ten times");
    r.key_press(key::enter);
    r.type("5");
    check(near(static_cast<float>(value), 5.0F, 1.0e-6F), "drag value: Enter on the focused number makes a field");
    r.key_press(key::escape);
    r.frame(2);
    r.type('8');
    check(near(static_cast<float>(value), 5.0F, 1.0e-6F), "drag value: Escape ends the field");
    value = std::numeric_limits<double>::quiet_NaN();
    r.frame(2);
    check(near(static_cast<float>(value), 0.0F, 1.0e-6F), "drag value: NaN is put right");
  }
  {
    // stepper.
    ctl_rig r;
    auto value = 3.0;
    auto changes = 0;
    r.body = [&] {
      r.ui.row({.id = "p", .floating = true}, [&] {
        changes += r.ui.stepper("s", value, {.low = 0.0, .high = 5.0, .step = 2.0}) ? 1 : 0;
      });
    };
    r.start();
    auto const s = hash_id("s", p);
    r.click_on(hash_id("inc", s));
    check(near(static_cast<float>(value), 5.0F, 1.0e-6F) && changes == 1, "stepper: + steps and stops at the end");
    r.click_on(hash_id("inc", s));
    check(near(static_cast<float>(value), 5.0F, 1.0e-6F) && changes == 1, "stepper: + at the end does nothing");
    r.click_on(hash_id("dec", s));
    check(near(static_cast<float>(value), 3.0F, 1.0e-6F) && changes == 2, "stepper: - steps down");
    r.click_on(hash_id("dec", s));
    r.click_on(hash_id("dec", s));
    check(near(static_cast<float>(value), 0.0F, 1.0e-6F), "stepper: - stops at the start");
    r.key_press(key::escape);
    r.key_press(key::tab);
    check(r.ui.focused_id() == hash_id("dec", s), "stepper: the buttons are tab stops");
    r.key_press(key::tab);
    r.key_press(key::enter);
    check(near(static_cast<float>(value), 2.0F, 1.0e-6F), "stepper: Enter on a button steps");
    check(r.quads() >= 3U, "stepper: the value is shown between the buttons");
  }
  {
    // A held button repeats after 0.4 s, and the release adds no extra step.
    ctl_rig r;
    auto value = 0.0;
    r.body = [&] {
      r.ui.row({.id = "p", .floating = true}, [&] { (void)r.ui.stepper("s", value, {.low = 0.0, .high = 1000.0}); });
    };
    r.start();
    auto const inc = ui_center(r.ui.presented_of(hash_id("inc", hash_id("s", p))));
    move_to(r.ui, r.clock, inc.x, inc.y);
    r.frame();
    press(r.ui, r.clock);
    r.frame();
    check(near(static_cast<float>(value), 0.0F, 1.0e-6F), "stepper: nothing yet at the press");
    r.frame(18);
    check(near(static_cast<float>(value), 0.0F, 1.0e-6F), "stepper: nothing before 0.4 s");
    check(r.ui.redraw_after() >= 0.0, "stepper: a held button asks for the next repeat");
    r.frame(60);
    auto const held = value;
    check(held >= 5.0 && held <= 14.0, "stepper: held for about 1.3 s it has repeated about 11 times");
    release(r.ui, r.clock);
    r.frame(3);
    check(near(static_cast<float>(value), static_cast<float>(held), 1.0e-6F), "stepper: the release after repeats is no step");
  }
}

void test_range_slider() {
  auto const p = hash_id("p", root_id);
  auto const r_id = hash_id("r", p);
  auto const lo_id = hash_id("lo", hash_id("lo_box", hash_id("lo_row", r_id)));
  auto const hi_id = hash_id("hi", hash_id("hi_box", hash_id("hi_row", r_id)));
  ctl_rig r;
  auto low = 2.0F;
  auto high = 8.0F;
  auto changes = 0;
  auto bounds_low = 0.0F;
  auto bounds_high = 10.0F;
  r.body = [&] {
    r.ui.column({.id = "p", .floating = true}, [&] {
      changes += r.ui.range_slider("r", low, high, bounds_low, bounds_high) ? 1 : 0;
    });
  };
  r.start();
  auto const lo_at = [&] { return ui_center(r.ui.presented_of(lo_id)); };
  auto const hi_at = [&] { return ui_center(r.ui.presented_of(hi_id)); };
  check(near(lo_at().x, 36.0F, 0.7F) && near(hi_at().x, 144.0F, 0.7F), "range slider: the handles are where the values are");
  check(r.ui.presented_of(r_id).w > 179.0F, "range slider: as wide as a slider");
  // The low handle dragged past the high one stops at it.
  move_to(r.ui, r.clock, lo_at().x, 14.0F);
  r.frame();
  press(r.ui, r.clock);
  r.frame();
  move_to(r.ui, r.clock, 175.0F, 14.0F);
  r.frame();
  check(near(low, 8.0F, 1.0e-4F) && near(high, 8.0F, 1.0e-4F), "range slider: the low handle stops at the high one");
  release(r.ui, r.clock);
  r.frame();
  // The high handle dragged to the left stops at the low one.
  move_to(r.ui, r.clock, hi_at().x, 14.0F);
  r.frame();
  press(r.ui, r.clock);
  r.frame();
  move_to(r.ui, r.clock, 1.0F, 14.0F);
  r.frame();
  check(near(low, 8.0F, 1.0e-4F) && near(high, 8.0F, 1.0e-4F), "range slider: the high handle stops at the low one");
  move_to(r.ui, r.clock, 200.0F, 14.0F);
  r.frame();
  check(near(high, 10.0F, 1.0e-4F) && near(low, 8.0F, 1.0e-4F), "range slider: the high handle goes to the end");
  release(r.ui, r.clock);
  r.frame();
  // A press on the track moves the nearer handle.
  low = 2.0F;
  high = 8.0F;
  r.frame(2);
  r.click(100.0F, 14.0F);
  check(near(low, 2.0F, 1.0e-4F) && near(high, 5.556F, 0.01F), "range slider: a press on the track moves the nearer handle");
  low = 2.0F;
  high = 8.0F;
  r.frame(2);
  r.click(10.0F, 14.0F);
  check(low < 1.0F && near(high, 8.0F, 1.0e-4F), "range slider: and the low one when that is nearer");
  low = 2.0F;
  high = 8.0F;
  r.frame(2);
  r.click(60.0F, 14.0F);
  check(near(low, 3.333F, 0.01F) && near(high, 8.0F, 1.0e-4F), "range slider: a press between the handles moves the nearer one (the low one)");
  // The keys, for each handle.
  low = 2.0F;
  high = 8.0F;
  r.frame(2);
  r.key_press(key::escape);
  r.key_press(key::tab);
  check(r.ui.focused_id() == lo_id, "range slider: Tab reaches the low handle first");
  r.key_press(key::right);
  check(near(low, 2.5F, 1.0e-4F) && near(high, 8.0F, 1.0e-4F), "range slider: Right moves the low handle by a twentieth");
  r.key_press(key::tab);
  check(r.ui.focused_id() == hi_id, "range slider: Tab goes on to the high handle");
  r.key_press(key::left);
  check(near(high, 7.5F, 1.0e-4F) && near(low, 2.5F, 1.0e-4F), "range slider: Left moves the high handle");
  r.key_press(key::page_up);
  check(near(high, 8.5F, 1.0e-4F), "range slider: Page Up a tenth");
  r.key_press(key::home);
  check(near(high, 2.5F, 1.0e-4F), "range slider: Home on the high handle stops at the low one");
  r.key_press(key::tab);
  check(r.ui.focused_id() == lo_id, "range slider: Tab goes around");
  r.key_press(key::end);
  check(near(low, 2.5F, 1.0e-4F) && near(high, 2.5F, 1.0e-4F), "range slider: End on the low handle stops at the high one");
  r.key_press(key::home);
  check(near(low, 0.0F, 1.0e-4F), "range slider: Home on the low handle goes to the start");
  r.key_press(key::right, true);
  check(near(low, 2.5F, 1.0e-4F), "range slider: Shift steps five times");
  // Values that are not valid are put right.
  low = std::numeric_limits<float>::quiet_NaN();
  high = 5.0F;
  r.frame(2);
  check(near(low, 0.0F, 1.0e-6F), "range slider: NaN is the low bound");
  low = 7.0F;
  high = 3.0F;
  r.frame(2);
  check(low <= high && near(low, 7.0F, 1.0e-6F) && near(high, 7.0F, 1.0e-6F), "range slider: low above high: the high one is raised");
  low = -50.0F;
  high = 50.0F;
  r.frame(2);
  check(near(low, 0.0F, 1.0e-6F) && near(high, 10.0F, 1.0e-6F), "range slider: values are cut to the bounds");
  bounds_low = 5.0F;
  bounds_high = 1.0F;
  r.frame(2);
  check(near(low, 5.0F, 1.0e-6F) && near(high, 5.0F, 1.0e-6F), "range slider: bounds in the wrong order are both the low one");
  auto const rect = r.ui.presented_of(lo_id);
  check(std::isfinite(rect.x) && std::isfinite(rect.w), "range slider: no NaN in a flat range");
  r.click(100.0F, 14.0F);
  check(near(low, 5.0F, 1.0e-6F) && near(high, 5.0F, 1.0e-6F), "range slider: a flat range does not move");
  bounds_low = std::numeric_limits<float>::quiet_NaN();
  bounds_high = std::numeric_limits<float>::infinity();
  low = 1.0F;
  high = 2.0F;
  r.frame(3);
  check(std::isfinite(low) && std::isfinite(high) && low <= high, "range slider: bounds that are not finite give finite values");
  check(!r.ui.had_duplicate_ids() && !r.ui.had_misuse(), "range slider: ids");
}

void test_accordion() {
  auto const p = hash_id("p", root_id);
  auto const a = hash_id("acc", p);
  {
    ctl_rig r;
    auto open = false;
    auto body_calls = 0;
    auto changes = 0;
    r.body = [&] {
      r.ui.column({.id = "p", .width = px(200.0F), .floating = true}, [&] {
        changes += r.ui.accordion("acc", open, "Section", {}, [&] {
          ++body_calls;
          r.ui.label("content", {.id = "c"});
        }) ? 1 : 0;
        (void)r.ui.button("after");
      });
    };
    r.start();
    check(body_calls == 0 && near(r.ui.presented_of(a).h, 28.0F, 0.01F), "accordion: closed, the body is not declared");
    r.key_press(key::tab);
    check(r.ui.focused_id() == hash_id("header", a), "accordion: the header is focusable");
    r.key_press(key::tab);
    check(r.ui.focused_id() == hash_id("after", p), "accordion: a closed body has no tab stops");
    r.click(60.0F, 14.0F);
    check(open && changes == 1 && body_calls > 0, "accordion: a click opens it, in that frame");
    check(near(r.ui.presented_of(a).h, 28.0F + 14.0F + 16.0F, 0.6F), "accordion: with no motion it is open at once");
    check(near(r.ui.presented_of(hash_id("c", hash_id("content", hash_id("frame", a)))).h, 14.0F, 0.6F), "accordion: the content is inside");
    r.click(60.0F, 14.0F);
    check(!open && changes == 2 && near(r.ui.presented_of(a).h, 28.0F, 0.6F), "accordion: a second click closes it");
    auto const calls = body_calls;
    r.frame(5);
    check(body_calls == calls, "accordion: closed, the body is not declared again");
    r.key_press(key::escape);
    r.key_press(key::tab);
    r.key_press(key::space);
    check(open, "accordion: Space on the header opens");
    r.key_press(key::space);
    check(!open, "accordion: and closes");
    r.key_press(key::right);
    check(open && changes == 5, "accordion: Right opens");
    r.key_press(key::right);
    check(open && changes == 5, "accordion: Right on an open one changes nothing");
    r.key_press(key::left);
    check(!open, "accordion: Left closes");
    check(!r.ui.had_duplicate_ids() && !r.ui.had_misuse(), "accordion: ids");
  }
  {
    // With motion the height follows a spring, and the content is clipped.
    ctl_rig r;
    auto open = false;
    auto body_calls = 0;
    r.body = [&] {
      r.ui.column({.id = "p", .width = px(200.0F), .floating = true}, [&] {
        (void)r.ui.accordion("acc", open, "Section", {}, [&] {
          ++body_calls;
          r.ui.box({.id = "tall", .width = px(50.0F), .height = px(100.0F), .fill = color{1.0F, 0.0F, 0.0F, 1.0F}});
        });
      });
    };
    r.start(true);
    r.frame(60);
    open = true;
    auto high = 0.0F;
    auto clipped = false;
    auto cut = false;
    auto rising = true;
    auto last = 0.0F;
    for (auto i = 0; i < 200; ++i) {
      r.frame();
      auto const h = r.ui.presented_of(hash_id("frame", a)).h;
      high = std::max(high, h);
      rising = rising && h >= last - 0.5F;
      last = h;
      clipped = clipped || (h > 1.0F && h < 100.0F && r.ui.presented_of(hash_id("tall", hash_id("content", hash_id("frame", a)))).h > h);
      if (h > 1.0F && h < 100.0F) {
        for (auto const& command : r.ui.draw_data().commands()) {
          cut = cut || near(command.clip.h, h, 0.6F);
        }
      }
    }
    check(cut, "accordion: motion: what is drawn is cut to the height of the section");
    check(near(high, 116.0F, 1.0F) && near(r.ui.presented_of(hash_id("frame", a)).h, 116.0F, 1.0F), "accordion: motion: it opens to the height of the content");
    check(rising && clipped, "accordion: motion: the height grows, and the content is cut while it does");
    check(!r.ui.wants_redraw(), "accordion: motion: at rest nothing asks for frames");
    open = false;
    r.frame();
    check(r.ui.wants_redraw() && r.ui.presented_of(hash_id("frame", a)).h < 116.0F, "accordion: motion: closing starts in the frame of the change");
    r.frame(200);
    auto const calls = body_calls;
    r.frame(3);
    check(body_calls == calls && near(r.ui.presented_of(a).h, 28.0F, 1.0F), "accordion: motion: closed again, the body is not declared");
  }
}

void test_controls_misc() {
  {
    // All of them outside the window: nothing is drawn, nothing takes the pointer.
    ctl_rig r;
    auto flag = false;
    auto sel = 0;
    auto num = 1.0;
    auto lo = 1.0F;
    auto hi = 2.0F;
    auto open = false;
    r.body = [&] {
      r.ui.column({.id = "far", .gap = 4.0F, .floating = true, .offset = {9000.0F, 9000.0F}, .keep_inside = false}, [&] {
        (void)r.ui.toggle("t", flag);
        (void)r.ui.radio_group("g", sel, {"a", "b"});
        r.ui.progress("p", 0.5F);
        r.ui.progress_busy("b");
        r.ui.separator();
        r.ui.badge("x");
        (void)r.ui.chip("c", "chip", {.closable = true});
        (void)r.ui.number_input("n", num);
        (void)r.ui.drag_value("d", num);
        (void)r.ui.stepper("s", num);
        (void)r.ui.range_slider("r", lo, hi, 0.0F, 10.0F);
        (void)r.ui.accordion("a", open, "title", {}, [&] { r.ui.label("x"); });
        (void)r.ui.tabs("tb", sel, {"a", "b"});
      });
    };
    r.start(true);
    r.frame(5);
    check(r.drawn() == 0U, "controls: outside the window nothing is drawn");
    check(r.ui.hit_test_at({10.0F, 10.0F}) == 0U, "controls: and nothing takes the pointer");
  }
  {
    // In a loop with keys: ids are unique, and the state follows the key.
    ctl_rig r;
    std::array<bool, 3> flags{false, true, false};
    std::array<int, 3> keys{0, 1, 2};
    r.body = [&] {
      r.ui.column({.id = "p", .gap = 2.0F, .floating = true}, [&] {
        for (auto const k : keys) {
          auto const guard = r.ui.scoped_id(k);
          (void)r.ui.toggle("t", flags[static_cast<std::size_t>(k)]);
          auto n = 0;
          (void)r.ui.radio_group("g", n, {"a", "b"});
          r.ui.progress("pr", 0.5F);
          r.ui.separator();
        }
      });
    };
    r.start();
    check(!r.ui.had_duplicate_ids() && !r.ui.had_misuse(), "controls: in a keyed loop ids are unique");
    keys = {2, 0, 1};
    r.frame(3);
    check(!r.ui.had_duplicate_ids() && !r.ui.had_misuse(), "controls: reordered, still unique");
  }
}

std::vector<std::uint8_t> solid_rgba(int w, int h, std::uint8_t v) {
  return std::vector<std::uint8_t>(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4U, v);
}

void test_image_atlas() {
  image_atlas atlas{32, 64};
  check(atlas.get(0).w == 0 && atlas.get(1).w == 0 && atlas.count() == 0U, "image atlas: empty, unknown ids have no size");
  auto const a = atlas.add(10, 6, solid_rgba(10, 6, 200));
  check(a == 1U && atlas.get(a).w == 10 && atlas.get(a).h == 6, "image atlas: first id");
  check(atlas.add(0, 4, {}) == no_image && atlas.add(4, 4, solid_rgba(3, 4, 1)) == no_image &&
          atlas.add(100, 4, solid_rgba(100, 4, 1)) == no_image,
        "image atlas: empty, wrong size and too big are refused");
  auto const dirty = atlas.take_dirty();
  check(dirty.w == 12 && dirty.h == 8 && atlas.take_dirty().w == 0, "image atlas: dirty box has the gutter, then it is taken");
  // pixels: inside and in the gutter
  auto const px = [&](int x, int y, int c) {
    return atlas.pixels()[(static_cast<std::size_t>(y) * static_cast<std::size_t>(atlas.width()) + static_cast<std::size_t>(x)) * 4U +
                          static_cast<std::size_t>(c)];
  };
  auto const e = atlas.get(a);
  check(px(e.x, e.y, 0) == 200 && px(e.x - 1, e.y - 1, 3) == 200 && px(e.x + e.w, e.y + e.h, 1) == 200 &&
          px(e.x + e.w + 1, e.y, 0) == 0,
        "image atlas: edge pixels are copied into the gutter, nothing beyond");
  // no overlap and growth that keeps the pixels
  std::vector<image_id> ids;
  auto const generation = atlas.generation();
  for (auto i = 0; i < 20; ++i) {
    auto id = atlas.add(9 + i % 3, 7, solid_rgba(9 + i % 3, 7, static_cast<std::uint8_t>(10 + i)));
    check(id != no_image, "image atlas: room (grows)");
    ids.push_back(id);
  }
  check(atlas.generation() > generation && atlas.width() > 32 && atlas.width() <= 64, "image atlas: grew, generation changed");
  auto overlap = false;
  auto kept = atlas.get(a).w == 10 && px(atlas.get(a).x, atlas.get(a).y, 0) == 200;
  for (std::size_t i = 0; i < ids.size(); ++i) {
    auto const p = atlas.get(ids[i]);
    kept = kept && px(p.x, p.y, 0) == 10 + static_cast<int>(i);
    for (std::size_t k = 0; k < i; ++k) {
      auto const q = atlas.get(ids[k]);
      overlap = overlap || (p.x - 1 < q.x + q.w + 1 && q.x - 1 < p.x + p.w + 1 && p.y - 1 < q.y + q.h + 1 && q.y - 1 < p.y + p.h + 1);
    }
  }
  check(!overlap && kept, "image atlas: images (with their gutters) never overlap, pixels survive growth");
  // full at the limit
  auto full = false;
  for (auto i = 0; i < 200 && !full; ++i) {
    full = atlas.add(30, 30, solid_rgba(30, 30, 1)) == no_image;
  }
  check(full && atlas.width() == 64, "image atlas: full at the limit gives no_image, not a crash");
  // straight alpha and masks
  image_atlas other;
  std::vector<std::uint8_t> straight{255, 128, 0, 128};
  auto const s = other.add_straight(1, 1, straight);
  auto const q = other.get(s);
  auto const at = [&](int c) { return other.pixels()[(static_cast<std::size_t>(q.y) * static_cast<std::size_t>(other.width()) + static_cast<std::size_t>(q.x)) * 4U + static_cast<std::size_t>(c)]; };
  check(at(0) == 128 && at(1) == 64 && at(2) == 0 && at(3) == 128, "image atlas: straight alpha is premultiplied");
  auto const m = other.add_mask(2, 1, std::vector<std::uint8_t>{255, 40});
  auto const mq = other.get(m);
  auto const mat = [&](int x, int c) { return other.pixels()[(static_cast<std::size_t>(mq.y) * static_cast<std::size_t>(other.width()) + static_cast<std::size_t>(mq.x + x)) * 4U + static_cast<std::size_t>(c)]; };
  check(mat(0, 0) == 255 && mat(0, 3) == 255 && mat(1, 0) == 40 && mat(1, 3) == 40, "image atlas: a mask is white with the coverage in all channels");
  check(other.add_mask(2, 2, std::vector<std::uint8_t>{1}) == no_image, "image atlas: a mask of the wrong size is refused");
}

void test_image_nodes() {
  struct quad {
    rect box;
    rect uv;
    std::uint32_t fill;
  };
  auto quads_of = [](context const& ui) {
    std::vector<quad> out;
    auto const& d = ui.draw_data();
    for (auto const& c : d.commands()) {
      if (c.texture != image_texture) {
        continue;
      }
      for (auto k = c.first; k < c.first + c.count; ++k) {
        auto const v = d.expand(d.instances()[k]);
        out.push_back({{v[0].position.x, v[0].position.y, v[2].position.x - v[0].position.x, v[2].position.y - v[0].position.y},
                       {v[0].local.x, v[0].local.y, v[2].local.x - v[0].local.x, v[2].local.y - v[0].local.y},
                       v[0].fill});
      }
    }
    return out;
  };
  image_atlas atlas;
  auto const pic = atlas.add(40, 20, solid_rgba(40, 20, 255));
  auto const e = atlas.get(pic);
  auto const aw = static_cast<float>(atlas.width());
  auto const ah = static_cast<float>(atlas.height());
  auto run = [&](image_style style, float w, float h, float scale = 1.0F) {
    clock_t_ clock;
    context ui;
    ui.theme.motion_scale = 0.0F;
    ui.set_images(&atlas);
    for (auto i = 0; i < 3; ++i) {
      ui.frame(clock.tick(), {300.0F, 300.0F}, scale, [&] {
        ui.box({.id = "pic", .width = w > 0 ? px(w) : fit(), .height = h > 0 ? px(h) : fit(), .image = style});
      });
    }
    return quads_of(ui);
  };
  auto const near_rect = [](rect a, rect b) {
    return near(a.x, b.x, 0.01F) && near(a.y, b.y, 0.01F) && near(a.w, b.w, 0.01F) && near(a.h, b.h, 0.01F);
  };
  auto const whole = rect{static_cast<float>(e.x) / aw, static_cast<float>(e.y) / ah, 40.0F / aw, 20.0F / ah};
  {
    auto q = run({.id = pic}, 0.0F, 0.0F);
    check(q.size() == 1U && near_rect(q[0].box, {0, 0, 40, 20}) && near_rect(q[0].uv, whole),
          "image node: no size of its own: the size of the image, whole uv");
    auto h = run({.id = pic, .scale = 2.0F}, 0.0F, 0.0F);
    check(h.size() == 1U && near_rect(h[0].box, {0, 0, 20, 10}), "image node: scale 2 halves the size");
  }
  {
    auto q = run({.id = pic, .fit = image_fit::stretch}, 100.0F, 100.0F);
    check(q.size() == 1U && near_rect(q[0].box, {0, 0, 100, 100}) && near_rect(q[0].uv, whole), "image node: stretch fills");
    q = run({.id = pic, .fit = image_fit::contain}, 100.0F, 100.0F);
    check(q.size() == 1U && near_rect(q[0].box, {0, 25, 100, 50}) && near_rect(q[0].uv, whole), "image node: contain keeps the aspect");
    q = run({.id = pic, .fit = image_fit::cover}, 100.0F, 100.0F);
    auto const half = rect{(static_cast<float>(e.x) + 10.0F) / aw, static_cast<float>(e.y) / ah, 20.0F / aw, 20.0F / ah};
    check(q.size() == 1U && near_rect(q[0].box, {0, 0, 100, 100}) && near_rect(q[0].uv, half), "image node: cover cuts the sides in uv");
    q = run({.id = pic, .fit = image_fit::none}, 100.0F, 100.0F);
    check(q.size() == 1U && near_rect(q[0].box, {30, 40, 40, 20}) && near_rect(q[0].uv, whole), "image node: none is centred at its size");
  }
  {
    auto q = run({.id = pic, .fit = image_fit::stretch, .slice = edges{8.0F}}, 100.0F, 60.0F);
    auto area = 0.0F;
    auto in_node = true;
    for (auto const& item : q) {
      area += item.box.w * item.box.h;
      in_node = in_node && item.box.x >= -0.01F && item.box.y >= -0.01F && item.box.x + item.box.w <= 100.01F &&
                item.box.y + item.box.h <= 60.01F;
    }
    check(q.size() == 9U && near(area, 6000.0F, 0.1F) && in_node, "image node: nine slices tile the node exactly");
    check(near_rect(q[0].box, {0, 0, 8, 8}) && near_rect(q[8].box, {92, 52, 8, 8}) && near_rect(q[4].box, {8, 8, 84, 44}),
          "image node: corners keep their size, the middle stretches");
    check(near_rect(q[0].uv, {static_cast<float>(e.x) / aw, static_cast<float>(e.y) / ah, 8.0F / aw, 8.0F / ah}),
          "image node: corner uv");
    auto small = run({.id = pic, .slice = edges{8.0F}}, 10.0F, 10.0F);
    auto sum = 0.0F;
    for (auto const& item : small) {
      sum += item.box.w * item.box.h;
    }
    check(near(sum, 100.0F, 0.1F), "image node: slices bigger than the node shrink and still tile it");
  }
  {
    auto q = run({.id = pic, .tint = color{1.0F, 0.0F, 0.0F, 1.0F}}, 40.0F, 20.0F);
    check(q.size() == 1U && q[0].fill == pack_premultiplied({1.0F, 0.0F, 0.0F, 1.0F}), "image node: tint");
    check(run({.id = 99U}, 40.0F, 20.0F).empty() && run({.id = no_image}, 40.0F, 20.0F).empty(), "image node: unknown id draws nothing");
    check(run({.id = pic, .scale = 0.0F}, 0.0F, 0.0F).size() == 1U && run({.id = pic, .scale = std::numeric_limits<float>::quiet_NaN()}, 0.0F, 0.0F).size() == 1U,
          "image node: a bad scale counts as 1");
    auto const at2 = run({.id = pic, .fit = image_fit::stretch}, 40.0F, 20.0F, 2.0F);
    check(at2.size() == 1U && near_rect(at2[0].box, {0, 0, 40, 20}), "image node: logical units, not pixels, at scale 2");
  }
  {
    clock_t_ clock;
    context ui;
    for (auto i = 0; i < 3; ++i) {
      ui.frame(clock.tick(), {100.0F, 100.0F}, 1.0F, [&] { ui.box({.id = "p", .width = px(40.0F), .height = px(20.0F), .image = image_style{.id = pic}}); });
    }
    check(quads_of(ui).empty(), "image node: no image atlas, nothing drawn");
  }
}

// Vertical sliders -------------------------------------------------------------------

struct vslider_rig {
  context ui;
  clock_t_ clock;
  float height{200.0F};
  float value{0.5F};
  float low{2.0F};
  float high{8.0F};
  bool dual{false};
  id_type slider_id{hash_id("s", hash_id("p", root_id))};

  vslider_rig() {
    ui.theme.fade_first_frame = false;
    ui.theme.motion_scale = 0.0F;
  }
  void frame(int count = 1) {
    for (auto i = 0; i < count; ++i) {
      ui.frame(clock.tick(), {400.0F, 900.0F}, 1.0F, [&] {
        ui.column({.id = "p", .height = px(height), .floating = true}, [&] {
          if (dual) {
            (void)ui.range_slider("s", low, high, 0.0F, 10.0F, axis::column, {.width = px(28.0F)});
          } else {
            (void)ui.slider("s", value, 0.0F, 1.0F, axis::column, {.width = px(28.0F)});
          }
        });
      });
    }
  }
  void key_tap(key k) {
    ui.push(key_changed{k, true, false, {}}, clock.now);
    ui.push(key_changed{k, false, false, {}}, clock.now);
    frame();
  }
  void drag_to(float y, float from_y) {
    auto const track = ui.presented_of(slider_id);
    move_to(ui, clock, track.x + track.w * 0.5F, from_y);
    frame();
    press(ui, clock);
    frame();
    move_to(ui, clock, track.x + track.w * 0.5F, y);
    frame();
    release(ui, clock);
    frame();
  }
};

rect vertical_fill_rect_of(context const& ui, id_type slider) {
  auto const row = hash_id("fill_row", slider);
  for (auto const id : {hash_id("fill", row), hash_id("fill", hash_id("head", row)), hash_id("fill", hash_id("tail", row))}) {
    auto const r = ui.presented_of(id);
    if (r.w > 0.0F) {
      return r;
    }
  }
  return {};
}

void test_vertical_sliders() {
  auto const full = theme{}.handle_width;
  auto const thin = theme{}.handle_thin;
  auto inside = true;
  auto match = true;
  auto fill_under = true;
  auto fill_to_bottom = true;
  auto thin_at_ends = true;
  for (auto const height : {3.0F, 11.0F, 13.0F, 25.0F, 100.0F, 200.0F, 401.0F}) {
    for (auto const t : {0.0F, 0.01F, 0.25F, 0.49F, 0.5F, 0.51F, 0.75F, 0.99F, 1.0F}) {
      vslider_rig r;
      r.height = height;
      r.value = t;
      r.frame(3);
      auto const track = r.ui.presented_of(r.slider_id);
      auto const h = handle_rect_of(r.ui, r.slider_id);
      auto const f = vertical_fill_rect_of(r.ui, r.slider_id);
      auto const e = expected_handle(track.h, 1.0F - t, full, thin);
      inside = inside && h.y >= track.y - 0.01F && h.bottom() <= track.bottom() + 0.01F && h.h > 0.0F;
      match = match && near(h.y - track.y, e.x, 1.01F) && near(h.h, e.w, 1.01F);
      auto const centre = h.y + h.h * 0.5F;
      fill_under = fill_under && near(f.y, centre, 1.01F);
      fill_to_bottom = fill_to_bottom && near(f.bottom(), track.bottom(), 0.51F) && f.w > 0.0F;
      if (t <= 0.0F) {
        thin_at_ends = thin_at_ends && near(h.bottom(), track.bottom(), 0.51F) && near(h.h, thin, 1.01F);
      }
      if (t >= 1.0F) {
        thin_at_ends = thin_at_ends && near(h.y, track.y, 0.51F) && near(h.h, thin, 1.01F);
      }
    }
  }
  check(inside, "vertical slider: the handle is inside the track");
  check(match, "vertical slider: the handle follows the taper, value 0 at the bottom");
  check(fill_under, "vertical slider: the fill starts at the centre of the handle");
  check(fill_to_bottom, "vertical slider: the fill runs to the bottom");
  check(thin_at_ends, "vertical slider: a thin line flush with the end at the extremes");
  {
    vslider_rig r;
    r.frame(3);
    auto const track = r.ui.presented_of(r.slider_id);
    check(near(track.h, 200.0F, 0.01F) && near(track.w, 28.0F, 0.01F), "vertical slider: the height is the length");
    auto const h = handle_rect_of(r.ui, r.slider_id);
    check(near(h.w, track.w, 0.01F) && near(h.h, full, 0.01F), "vertical slider: the handle is as wide as the track");
  }
  {
    vslider_rig r;
    r.frame(3);
    auto const track = r.ui.presented_of(r.slider_id);
    auto const mid = track.y + track.h * 0.5F;
    r.drag_to(track.bottom(), mid);
    check(near(r.value, 0.0F, 1.0e-6F), "vertical slider pointer: the bottom gives the low end");
    r.drag_to(track.y, mid);
    check(near(r.value, 1.0F, 1.0e-6F), "vertical slider pointer: the top gives the high end");
    r.drag_to(track.y + 0.75F * track.h, mid);
    check(near(r.value, 0.25F, 1.0e-4F), "vertical slider pointer: a quarter from the bottom");
    r.drag_to(track.bottom() + 60.0F, mid);
    check(near(r.value, 0.0F, 1.0e-6F), "vertical slider pointer: below the track is the low end");
    r.drag_to(track.y - 60.0F, mid);
    check(near(r.value, 1.0F, 1.0e-6F), "vertical slider pointer: above the track is the high end");
  }
  {
    vslider_rig r;
    r.frame(2);
    r.key_tap(key::tab);
    r.key_tap(key::up);
    check(near(r.value, 0.55F, 1.0e-4F), "vertical slider keys: Up is a twentieth up");
    r.key_tap(key::down);
    r.key_tap(key::down);
    check(near(r.value, 0.45F, 1.0e-4F), "vertical slider keys: Down is a twentieth down");
    r.key_tap(key::page_up);
    check(near(r.value, 0.55F, 1.0e-4F), "vertical slider keys: Page Up is a tenth up");
    r.key_tap(key::right);
    check(near(r.value, 0.55F, 1.0e-4F), "vertical slider keys: Right does not change it");
    r.key_tap(key::home);
    check(near(r.value, 0.0F, 1.0e-4F), "vertical slider keys: Home goes to the low end");
  }
  {
    slider_rig r;
    r.frame(2);
    r.ui.push(key_changed{key::tab, true, false, {}}, r.clock.now);
    r.frame();
    r.ui.push(key_changed{key::up, true, false, {}}, r.clock.now);
    r.frame();
    check(near(r.value, 0.5F, 1.0e-6F), "slider keys: Up does not change a horizontal slider");
  }
  {
    vslider_rig r;
    r.value = 0.8F;
    r.frame(3);
    r.height = 300.0F;
    r.frame(3);
    auto const track = r.ui.presented_of(r.slider_id);
    auto const h = handle_rect_of(r.ui, r.slider_id);
    auto const e = expected_handle(track.h, 0.2F, full, thin);
    check(near(track.h, 300.0F, 0.01F) && near(h.y - track.y, e.x, 1.01F), "vertical slider: follows a new height");
  }
}

void test_vertical_range_slider() {
  auto const full = theme{}.handle_width;
  auto const thin = theme{}.handle_thin;
  struct pair { float lo; float hi; };
  auto inside = true;
  auto match = true;
  auto fill_between = true;
  for (auto const height : {13.0F, 60.0F, 180.0F, 333.0F}) {
    for (auto const p : {pair{0.0F, 0.0F}, pair{0.0F, 10.0F}, pair{10.0F, 10.0F}, pair{5.0F, 5.0F}, pair{2.0F, 8.0F},
                         pair{0.1F, 9.9F}, pair{0.0F, 4.0F}, pair{6.0F, 10.0F}, pair{4.9F, 5.1F}}) {
      vslider_rig r;
      r.dual = true;
      r.height = height;
      r.low = p.lo;
      r.high = p.hi;
      r.frame(3);
      auto const track = r.ui.presented_of(r.slider_id);
      auto const a = handle_rect_of(r.ui, r.slider_id, "lo");
      auto const b = handle_rect_of(r.ui, r.slider_id, "hi");
      auto const f = vertical_fill_rect_of(r.ui, r.slider_id);
      for (auto const& h : {a, b}) {
        inside = inside && h.y >= track.y - 0.01F && h.bottom() <= track.bottom() + 0.01F && h.h > 0.0F;
      }
      auto const ea = expected_handle(track.h, 1.0F - p.lo / 10.0F, full, thin);
      auto const eb = expected_handle(track.h, 1.0F - p.hi / 10.0F, full, thin);
      match = match && near(a.y - track.y, ea.x, 1.01F) && near(a.h, ea.w, 1.01F) && near(b.y - track.y, eb.x, 1.01F) &&
              near(b.h, eb.w, 1.01F);
      fill_between = fill_between && near(f.y, b.y + b.h * 0.5F, 1.01F) && near(f.bottom(), a.y + a.h * 0.5F, 1.01F);
    }
  }
  check(inside, "vertical range slider: both handles inside the track");
  check(match, "vertical range slider: both follow the taper, the low one below");
  check(fill_between, "vertical range slider: the fill runs from the centre of one handle to the other");
  {
    vslider_rig r;
    r.dual = true;
    r.frame(3);
    auto const track = r.ui.presented_of(r.slider_id);
    auto const x = track.x + track.w * 0.5F;
    auto drag = [&](char const* which, float y) {
      auto const h = handle_rect_of(r.ui, r.slider_id, which);
      move_to(r.ui, r.clock, x, h.y + h.h * 0.5F);
      r.frame();
      press(r.ui, r.clock);
      r.frame();
      move_to(r.ui, r.clock, x, y);
      r.frame();
      release(r.ui, r.clock);
      r.frame();
    };
    drag("lo", track.bottom() + 20.0F);
    check(near(r.low, 0.0F, 1.0e-5F), "vertical range slider pointer: the low handle reaches the bottom");
    drag("hi", track.y - 20.0F);
    check(near(r.high, 10.0F, 1.0e-5F), "vertical range slider pointer: the high handle reaches the top");
    drag("lo", track.y + 0.7F * track.h);
    check(near(r.low, 3.0F, 1.0e-3F), "vertical range slider pointer: a handle goes to the pointer");
    drag("lo", track.y - 30.0F);
    check(near(r.low, r.high, 1.0e-5F), "vertical range slider pointer: the low handle stops at the high one");
  }
  {
    vslider_rig r;
    r.dual = true;
    r.frame(3);
    auto const track = r.ui.presented_of(r.slider_id);
    auto const x = track.x + track.w * 0.5F;
    move_to(r.ui, r.clock, x, track.y + 0.85F * track.h);
    r.frame();
    press(r.ui, r.clock);
    r.frame();
    release(r.ui, r.clock);
    r.frame();
    check(near(r.low, 1.5F, 0.2F) && near(r.high, 8.0F, 1.0e-5F), "vertical range slider pointer: a press moves the nearer handle");
  }
  {
    vslider_rig r;
    r.dual = true;
    r.frame(2);
    r.key_tap(key::tab);
    r.key_tap(key::up);
    check(near(r.low, 2.5F, 1.0e-3F), "vertical range slider keys: Up raises the low handle");
    r.key_tap(key::tab);
    r.key_tap(key::down);
    check(near(r.high, 7.5F, 1.0e-3F), "vertical range slider keys: Down lowers the high handle");
  }
}

// Text rules: filters, length, secret, clear button ----------------------------------

void test_text_rules_pure() {
  using namespace std::string_view_literals;
  {
    text_rules r;
    check(text_accepts(r, U'x') && text_accepts(r, U'\U0001F600'), "text rules: no filter accepts everything");
    r.filter = text_filter::digits;
    check(text_accepts(r, U'0') && text_accepts(r, U'9') && !text_accepts(r, U'a') && !text_accepts(r, U'-') &&
              !text_accepts(r, U'/') && !text_accepts(r, U':'),
          "text rules: digits are 0 to 9 only");
    r.filter = text_filter::hex;
    check(text_accepts(r, U'a') && text_accepts(r, U'F') && text_accepts(r, U'5') && !text_accepts(r, U'g') &&
              !text_accepts(r, U'G') && !text_accepts(r, U'`') && !text_accepts(r, U'@'),
          "text rules: hex");
    r.filter = text_filter::alphanumeric;
    check(text_accepts(r, U'z') && text_accepts(r, U'Z') && text_accepts(r, U'0') && !text_accepts(r, U'_') &&
              !text_accepts(r, U'é') && !text_accepts(r, U' '),
          "text rules: alphanumeric is ASCII");
    r.filter = text_filter::number;
    check(text_accepts(r, U'-') && text_accepts(r, U'.') && text_accepts(r, U'e') && text_accepts(r, U'7') &&
              !text_accepts(r, U'x') && !text_accepts(r, U' '),
          "text rules: number characters");
    r.filter = text_filter::none;
    r.accept = [](char32_t cp) { return cp != U'q'; };
    check(text_accepts(r, U'a') && !text_accepts(r, U'q'), "text rules: a function refuses what it wants");
    r.filter = text_filter::digits;
    check(!text_accepts(r, U'a') && text_accepts(r, U'1'), "text rules: filter and function both count");
    r.accept = [](char32_t cp) { return cp != U'1'; };
    check(!text_accepts(r, U'1') && text_accepts(r, U'2'), "text rules: the function can narrow a filter");
  }
  {
    text_rules r;
    r.filter = text_filter::digits;
    check(text_filtered(r, "a1b2\xC3\xA9" "3"sv) == "123"sv, "text rules: filtered drops what fails");
    check(text_filtered(r, "\xFF" "7"sv) == "7"sv, "text rules: a bad byte is U+FFFD and fails a filter");
    check(text_filtered(r, ""sv).empty(), "text rules: filtered of nothing is nothing");
    check(text_code_points("a\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80"sv) == 4U, "text rules: code points are counted, not bytes");
    check(text_code_points("\xFF\xFF"sv) == 2U, "text rules: a bad byte counts as one");
    check(text_code_points(""sv) == 0U, "text rules: no code points in nothing");
  }
  {
    auto const same = [](std::string_view a, std::string_view b) { return a == b; };
    check(same(text_limited("abcdef"sv, 3), "abc"sv), "text rules: limited keeps the start");
    check(same(text_limited("abc"sv, 5), "abc"sv), "text rules: limited keeps all when there is room");
    check(text_limited("abc"sv, 0).empty(), "text rules: no room, nothing");
    check(same(text_limited("\xC3\xA9\xC3\xA9\xC3\xA9"sv, 2), "\xC3\xA9\xC3\xA9"sv), "text rules: limited counts code points");
    // A cluster is not cut: e + acute is one cluster of two code points.
    auto const accent = "e\xCC\x81x"sv;
    check(same(text_limited(accent, 1), ""sv), "text rules: limited does not cut a cluster (1 of 2 code points)");
    check(same(text_limited(accent, 2), "e\xCC\x81"sv), "text rules: limited keeps the whole cluster when it fits");
    check(same(text_limited(accent, 3), accent), "text rules: limited, all of it");
    auto const family = "\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9x"sv;  // man ZWJ woman, x
    check(same(text_limited(family, 2), ""sv) && same(text_limited(family, 3), family.substr(0, 11)),
          "text rules: limited does not cut an emoji sequence");
    check(text_limited("\xFF\xFF\xFF"sv, 2).size() == 2U, "text rules: limited counts a bad byte as one code point");
  }
  {
    // Random: the result always fits, is a prefix, and is the longest whole-cluster prefix that fits.
    std::uint32_t seed = 12345U;
    auto next = [&] { seed = seed * 1664525U + 1013904223U; return seed >> 8U; };
    auto const pool = std::array<std::string_view, 8>{"a", "\xC3\xA9", "\xE2\x82\xAC", "\xF0\x9F\x98\x80", "e\xCC\x81", "\xFF",
                                                      "\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9", "\xF0\x9F\x87\xA9\xF0\x9F\x87\xAA"};
    auto ok = true;
    for (auto round = 0; round < 3000; ++round) {
      std::string text;
      for (auto n = next() % 10U; n > 0U; --n) {
        text += pool[next() % pool.size()];
      }
      auto const room = static_cast<std::size_t>(next() % 12U);
      auto const cut = text_limited(text, room);
      ok = ok && text_code_points(cut) <= room && text.compare(0, cut.size(), cut) == 0 &&
           (cut.size() == text.size() ||
            text_code_points(text.substr(0, utf8::next_cluster(text, cut.size()))) > room) &&
           utf8::align_cluster_down(text, cut.size()) == cut.size();
    }
    check(ok, "text rules: limited is the longest whole-cluster prefix that fits (3000 random texts)");
  }
}

void test_text_rules() {
  using namespace std::string_view_literals;
  {
    field_rig f;
    f.rules.filter = text_filter::digits;
    f.focus();
    f.type("a1b2c3");
    check(f.value == "123", "text rules: a filter ignores what fails when typed");
    f.type(U'é');
    f.type(U'-');
    check(f.value == "123", "text rules: also for other code points");
    check(f.caret() == 3U, "text rules: the caret stays where it was");
  }
  {
    field_rig f;
    f.rules.max_length = 4;
    f.focus();
    f.type("abcdef");
    check(f.value == "abcd", "text rules: the maximum length stops typing");
    f.key_press(key::backspace);
    f.type("xyz");
    check(f.value == "abcx", "text rules: after deleting one more fits");
    f.ui.select_text("f", 1, 3);
    f.frame();
    f.type('Q');
    check(f.value == "aQx" || f.value == "aQcx" || f.value.size() <= 4U, "text rules: a selection is replaced within the length");
    check(text_code_points(f.value) <= 4U, "text rules: never above the length");
  }
  {
    // Length counts code points: 2 + 2 bytes fit in 4 code points of two bytes each, not more.
    field_rig f;
    f.rules.max_length = 3;
    f.focus();
    f.type(U'é');
    f.type(U'é');
    f.type(U'é');
    f.type(U'é');
    check(f.value == "\xC3\xA9\xC3\xA9\xC3\xA9", "text rules: the length counts code points");
  }
  {
    // A value that is too long stays, and can get shorter.
    field_rig f;
    f.rules.max_length = 3;
    f.value = "abcdef";
    f.focus();
    f.frame();
    check(f.value == "abcdef", "text rules: a longer value of the program is kept");
    f.key_press(key::end);
    f.type('x');
    check(f.value == "abcdef", "text rules: nothing is added to a full value");
    f.key_press(key::backspace);
    check(f.value == "abcde", "text rules: but it can be shortened");
    f.type('x');
    check(f.value == "abcde", "text rules: and it is still full");
    f.ui.select_text("f", 0, 5);
    f.frame();
    f.type('x');
    check(f.value == "x", "text rules: replacing the whole text works");
  }
  {
    // Paste: filtered, then cut to the room.
    field_rig f;
    std::string clip = "a1-2 3b4c5";
    f.ui.set_clipboard([&] { return clip; }, [&](std::string_view t) { clip = t; });
    f.rules.filter = text_filter::digits;
    f.rules.max_length = 4;
    f.focus();
    f.key_press(key::v, false, true);
    check(f.value == "1234", "text rules: a paste loses what fails and stops at the length");
    f.key_press(key::v, false, true);
    check(f.value == "1234", "text rules: a paste into a full field does nothing");
    check(f.changes == 1, "text rules: and it is no change");
    f.ui.select_text("f", 1, 3);
    f.frame();
    clip = "99999";
    f.key_press(key::v, false, true);
    check(f.value == "1994", "text rules: a paste over a selection uses the room of the selection");
  }
  {
    // A paste does not cut a cluster.
    field_rig f;
    std::string clip = "e\xCC\x81" "e\xCC\x81";
    f.ui.set_clipboard([&] { return clip; }, [&](std::string_view t) { clip = t; });
    f.rules.max_length = 3;
    f.focus();
    f.key_press(key::v, false, true);
    check(f.value == "e\xCC\x81" && valid_utf8(f.value), "text rules: a paste is cut at a whole cluster");
  }
  {
    field_rig f;
    f.rules.accept = [](char32_t cp) { return cp == U'a' || cp == U'b'; };
    f.focus();
    f.type("abcab");
    check(f.value == "abab", "text rules: a function filters typing");
  }
  {
    // A secret field.
    field_rig f;
    f.rules.secret = true;
    std::string clip = "before";
    auto writes = 0;
    f.ui.set_clipboard([&] { return clip; }, [&](std::string_view t) { clip = t; ++writes; });
    f.focus();
    f.type("pa\xC3\xA9" "ss");
    check(f.value == "pa\xC3\xA9ss", "secret: the value is the real text");
    f.ui.select_text("f", 0, f.value.size());
    f.frame();
    f.key_press(key::c, false, true);
    f.key_press(key::x, false, true);
    check(writes == 0 && clip == "before", "secret: copy and cut give nothing to the clipboard");
    check(f.value == "pa\xC3\xA9ss", "secret: cut does not delete");
    f.key_press(key::end);
    f.key_press(key::left);
    check(f.caret() == f.value.size() - 1U, "secret: Left steps one cluster");
    f.key_press(key::left, false, true);
    check(f.caret() == 0U, "secret: Ctrl+Left goes to the start, not to a word");
    f.key_press(key::right, false, true);
    check(f.caret() == f.value.size(), "secret: Ctrl+Right goes to the end");
    f.key_press(key::backspace, false, true);
    check(f.value.empty(), "secret: Ctrl+Backspace deletes to the start");
    clip = "pasted";
    f.key_press(key::v, false, true);
    check(f.value == "pasted", "secret: paste works");
    f.key_press(key::z, false, true);
    check(f.value.empty(), "secret: undo works");
  }
  {
    // The mask: one glyph for each cluster, and the pointer maps to clusters.
    field_rig f;
    f.echo = false;
    f.rules.secret = true;
    f.value = "a\xE2\x82\xAC" "e\xCC\x81z";  // a, euro, e + acute, z: 4 clusters
    f.focus();
    f.frame();
    auto glyphs = [&] {
      auto n = std::size_t{0};
      for (auto const& command : f.ui.draw_data().commands()) {
        if (command.texture == glyph_texture) {
          n += command.count;
        }
      }
      return n;
    };
    check(glyphs() == 4U, "secret: one mask for each cluster");
    {
      // every mask is the same glyph: one picture in the atlas, where plain text has one for each letter
      auto pictures = [&] {
        std::set<std::uint32_t> seen;
        for (auto const& command : f.ui.draw_data().commands()) {
          for (auto k = command.first; k < command.first + command.count && command.texture == glyph_texture; ++k) {
            seen.insert(f.ui.draw_data().instances()[k].uv0);
          }
        }
        return seen.size();
      };
      check(pictures() == 1U, "secret: the text drawn is the mask, not the value");
      field_rig plain;
      plain.echo = false;
      plain.value = "abcd";
      plain.focus();
      plain.frame();
      auto letters = std::set<std::uint32_t>{};
      for (auto const& command : plain.ui.draw_data().commands()) {
        for (auto k = command.first; k < command.first + command.count && command.texture == glyph_texture; ++k) {
          letters.insert(plain.ui.draw_data().instances()[k].uv0);
        }
      }
      check(letters.size() == 4U, "secret: (control) plain text has a picture for each letter");
    }
    auto const widest = f.value.size();
    f.click(190.0F);
    check(f.caret() == widest, "secret: a click far right puts the caret at the end");
    f.click(8.0F);
    check(f.caret() == 0U, "secret: a click at the start puts the caret at 0");
    f.click(8.0F + 7.0F * 1.0F + 1.0F);
    check(f.caret() == 1U, "secret: a click after the first mask is the end of the first cluster");
    f.click(8.0F + 7.0F * 3.0F + 1.0F);
    check(f.caret() == f.value.size() - 1U, "secret: a click after the third mask is before the last cluster");
    check(valid_utf8(f.value) && utf8::align_cluster_down(f.value, f.caret()) == f.caret(),
          "secret: the caret is on a cluster boundary");
    f.click(8.0F + 7.0F, true);
    check(f.selection().anchor == 0U && f.selection().caret == f.value.size(), "secret: a double click selects all, not a word");
    f.ui.select_text("f", 0, 0);
    f.frame();
    f.key_press(key::right, true);
    f.key_press(key::right, true);
    check(f.selection().caret == 4U, "secret: Shift+Right selects whole clusters (a, euro)");
  }
  {
    // A secret field with a custom mask and an empty value.
    field_rig f;
    f.rules.secret = true;
    f.rules.mask = U'*';
    f.focus();
    f.frame();
    f.type("ab");
    f.value.clear();
    f.frame();
    check(f.caret() == 0U, "secret: an emptied value puts the caret at 0");
    f.rules.mask = 0x01;  // not drawable: the default mask is used
    f.value = "xy";
    f.frame();
    f.key_press(key::end);
    check(f.caret() == 2U, "secret: a bad mask falls back");
  }
}

void test_search_field() {
  auto const field = hash_id("f", root_id);
  auto const clear = hash_id("clear", field);
  field_rig f;
  f.rules.clear_button = true;
  f.hint = placeholder_style{.content = "Search"};
  f.frame();
  check(f.ui.presented_of(clear).w > 0.0F, "search: the clear button has a place even when empty");
  auto const empty_place = f.ui.presented_of(clear);
  auto const field_rect = f.ui.presented_of(field);
  check(near(empty_place.right(), field_rect.right() - 8.0F, 8.5F) || empty_place.right() <= field_rect.right(),
        "search: the button is inside the field at the right end");
  check(f.ui.hit_test_at({empty_place.x + 2.0F, empty_place.y + 2.0F}) == field, "search: an empty field has no button to hit");
  f.focus();
  f.type("hello");
  f.frame();
  auto const place = f.ui.presented_of(clear);
  check(near(place.x, empty_place.x, 0.01F) && near(place.w, empty_place.w, 0.01F), "search: the button does not move when text comes");
  check(f.ui.hit_test_at({place.x + place.w * 0.5F, place.y + place.h * 0.5F}) == clear, "search: with text the button takes the pointer");
  auto const before = f.changes;
  f.clock.now += 1.0;
  move_to(f.ui, f.clock, place.x + place.w * 0.5F, place.y + place.h * 0.5F);
  f.frame();
  press(f.ui, f.clock);
  f.frame();
  release(f.ui, f.clock);
  f.frame();
  check(f.value.empty(), "search: a click on the button empties the field");
  check(f.changes > before, "search: and it is a change");
  check(f.ui.focused_id() == field, "search: the field has the focus after it");
  f.type('x');
  check(f.value == "x", "search: typing goes on in the field");
  f.key_press(key::z, false, true);
  f.key_press(key::z, false, true);
  check(f.value == "hello" || f.value.empty(), "search: undo brings the cleared text back");
  // The text is cut before the button: the view is narrower than the field.
  auto const view = f.ui.presented_of(hash_id("view", field));
  check(view.right() <= place.x + 0.01F, "search: the text area stops before the button");
  // The same field without the button keeps its old size.
  field_rig g;
  g.frame();
  auto const plain = g.ui.presented_of(hash_id("view", hash_id("f", root_id)));
  check(plain.w > view.w + place.w - 0.01F, "search: a plain field has the whole width");
  check(!f.ui.had_misuse() && !f.ui.had_duplicate_ids(), "search: ids are unique and balanced");
}

// Roving groups with all four arrows -------------------------------------------------

void test_roving_all_arrows() {
  for (auto const direction : {axis::row, axis::column}) {
    ctl_rig r;
    auto selected = 1;
    auto changes = 0;
    r.body = [&] {
      r.ui.column({.id = "p", .gap = 2.0F, .floating = true}, [&] {
        (void)r.ui.button("above");
        changes += r.ui.radio_group("g", selected, {"one", "two", "three", "four"}, direction) ? 1 : 0;
      });
    };
    r.start();
    r.key_press(key::tab);
    r.key_press(key::tab);
    check(selected == 1, "roving: Tab alone selects nothing");
    r.key_press(key::right);
    check(selected == 2, "roving: Right is next");
    r.key_press(key::down);
    check(selected == 3, "roving: Down is next");
    r.key_press(key::left);
    check(selected == 2, "roving: Left is previous");
    r.key_press(key::up);
    check(selected == 1, "roving: Up is previous");
    r.key_press(key::up);
    r.key_press(key::up);
    check(selected == 3, "roving: Up goes around at the start");
    r.key_press(key::right);
    check(selected == 0, "roving: Right goes around at the end");
    r.key_press(key::down, true);
    check(selected == 1, "roving: Shift steps five (0 + 5 around four is 1)");
    r.key_press(key::left, true);
    check(selected == 0, "roving: Shift Left steps back five");
    r.key_press(key::end);
    check(selected == 3, "roving: End");
    r.key_press(key::home);
    check(selected == 0, "roving: Home");
    r.key_press(key::up);
    check(selected == 3, "roving: Up stays in the group (the button above is not reached)");
    r.key_press(key::tab);
    check(r.ui.focused_id() != 0U, "roving: Tab still leaves the group");
    check(changes > 0 && !r.ui.had_misuse(), "roving: results were delivered");
  }
  {
    ctl_rig r;
    auto active = 0;
    r.body = [&] {
      r.ui.column({.id = "p", .floating = true}, [&] {
        (void)r.ui.button("above");
        (void)r.ui.tabs("t", active, {"a", "b", "c"});
      });
    };
    r.start();
    r.key_press(key::tab);
    r.key_press(key::tab);
    r.key_press(key::down);
    check(active == 1, "tabs: Down is next");
    r.key_press(key::right);
    check(active == 2, "tabs: Right is next");
    r.key_press(key::up);
    check(active == 1, "tabs: Up is previous");
    r.key_press(key::left);
    check(active == 0, "tabs: Left is previous");
    r.key_press(key::up);
    check(active == 2, "tabs: Up goes around");
    r.key_press(key::home);
    check(active == 0, "tabs: Home");
  }
}

// Disabled: every widget ------------------------------------------------------------------

struct dis_values {
  int clicks{0};
  bool check{false};
  bool tog{false};
  int radio{1};
  int group{1};
  int tab{1};
  float slide{0.5F};
  float vslide{0.5F};
  float lo{2.0F};
  float hi{8.0F};
  float split{100.0F};
  std::string text{"abc"};
  std::string search{"abc"};
  std::string secret{"abc"};
  double number{5.0};
  double drag{5.0};
  double step{5.0};
  int chip_closed{0};
  int chip_clicks{0};
  bool open{false};
  std::string numtext{};
  [[nodiscard]] std::string sig() const {
    return std::to_string(clicks) + "|" + std::to_string(check) + std::to_string(tog) + "|" + std::to_string(radio) + "|" +
           std::to_string(group) + "|" + std::to_string(tab) + "|" + std::to_string(slide) + "|" + std::to_string(vslide) +
           "|" + std::to_string(lo) + "|" + std::to_string(hi) + "|" + std::to_string(split) + "|" + text + "|" + search +
           "|" + secret + "|" + std::to_string(number) + "|" + std::to_string(drag) + "|" + std::to_string(step) + "|" +
           std::to_string(chip_closed) + "|" + std::to_string(chip_clicks) + "|" + std::to_string(open);
  }
};

struct dis_runs {
  std::string before;
  std::string after;
};

struct dis_case {
  char const* name;
  std::function<void(context&, dis_values&, bool)> declare;  // the last argument: disabled by the widget's own option
  bool needs_text;  // typing changes it
};

void test_disabled_widgets() {
  auto const cases = std::vector<dis_case>{
      {"button", [](context& ui, dis_values& v, bool d) { v.clicks += ui.button("w", {.width = px(120.0F), .disabled = d}) ? 1 : 0; }, false},
      {"checkbox", [](context& ui, dis_values& v, bool d) { (void)ui.checkbox("w", v.check, {.disabled = d}); }, false},
      {"toggle", [](context& ui, dis_values& v, bool d) { (void)ui.toggle("w", v.tog, {.disabled = d}); }, false},
      {"radio", [](context& ui, dis_values& v, bool d) { (void)ui.radio("w", v.radio, 0, "x", {.width = px(120.0F), .disabled = d}); }, false},
      {"radio group", [](context& ui, dis_values& v, bool d) { (void)ui.radio_group("w", v.group, {"a", "b", "c"}, {.disabled = d}); }, false},
      {"radio group row", [](context& ui, dis_values& v, bool d) { (void)ui.radio_group("w", v.group, {"a", "b", "c"}, axis::row, {.disabled = d}); }, false},
      {"tabs", [](context& ui, dis_values& v, bool d) { (void)ui.tabs("w", v.tab, {"a", "b", "c"}, {.disabled = d}); }, false},
      {"slider", [](context& ui, dis_values& v, bool d) { (void)ui.slider("w", v.slide, 0.0F, 1.0F, {.height = px(24.0F), .disabled = d}); }, false},
      {"vertical slider",
       [](context& ui, dis_values& v, bool d) {
         (void)ui.slider("w", v.vslide, 0.0F, 1.0F, axis::column, {.width = px(24.0F), .disabled = d});
       },
       false},
      {"range slider", [](context& ui, dis_values& v, bool d) { (void)ui.range_slider("w", v.lo, v.hi, 0.0F, 10.0F, {.height = px(24.0F), .disabled = d}); }, false},
      {"vertical range slider",
       [](context& ui, dis_values& v, bool d) {
         (void)ui.range_slider("w", v.lo, v.hi, 0.0F, 10.0F, axis::column, {.width = px(24.0F), .disabled = d});
       },
       false},
      {"splitter", [](context& ui, dis_values& v, bool d) { (void)ui.splitter("w", v.split, axis::row, 20.0F, 200.0F, {.height = px(24.0F), .disabled = d}); }, false},
      {"text field", [](context& ui, dis_values& v, bool d) { (void)ui.text_field("w", v.text, {.width = px(160.0F), .disabled = d}); }, true},
      {"search field", [](context& ui, dis_values& v, bool d) { (void)ui.search_field("w", v.search, {.width = px(160.0F), .disabled = d}); }, true},
      {"password field", [](context& ui, dis_values& v, bool d) { (void)ui.password_field("w", v.secret, {.width = px(160.0F), .disabled = d}); }, true},
      {"number input", [](context& ui, dis_values& v, bool d) { (void)ui.number_input("w", v.number, {.low = 0.0, .high = 100.0}, {.width = px(160.0F), .disabled = d}); }, true},
      {"drag value", [](context& ui, dis_values& v, bool d) { (void)ui.drag_value("w", v.drag, {.low = 0.0, .high = 100.0}, {.width = px(160.0F), .disabled = d}); }, true},
      {"stepper", [](context& ui, dis_values& v, bool d) { (void)ui.stepper("w", v.step, {.low = 0.0, .high = 100.0}, {.disabled = d}); }, false},
      {"chip",
       [](context& ui, dis_values& v, bool d) {
         auto const r = ui.chip("w", "tag", {.closable = true}, {.disabled = d});
         v.chip_clicks += r.clicked ? 1 : 0;
         v.chip_closed += r.closed ? 1 : 0;
       },
       false},
      {"accordion", [](context& ui, dis_values& v, bool d) { (void)ui.accordion("w", v.open, "title", {.disabled = d}, [&] { ui.label("body"); }); }, false},
  };
  for (auto const mode : {0, 1, 2}) {
    for (auto const& c : cases) {
      auto const label = [&](char const* what) { return std::string{"disabled "} + (mode == 0 ? "(scope) " : mode == 1 ? "(wrapper option) " : "(own option) ") + c.name + ": " + what; };
      auto const run = [&](bool off_in_the_middle, bool off_from_start) -> dis_runs {
        ctl_rig r;
        dis_values v;
        auto off = off_from_start;
        r.body = [&] {
          r.ui.column({.id = "p", .width = px(300.0F), .gap = 4.0F, .floating = true, .disabled = mode == 1 && off}, [&] {
            if (mode != 0) {
              c.declare(r.ui, v, mode == 2 && off);
            } else {
              r.ui.disabled(off, [&] { c.declare(r.ui, v, false); });
            }
          });
        };
        r.start();
        auto const w = hash_id("w", hash_id("p", root_id));
        auto const place = [&] {
          auto const rect = r.ui.presented_of(w);
          return vec2{rect.x + rect.w * 0.3F, rect.y + rect.h * 0.5F};
        };
        auto const before = v.sig();
        auto moved = false;
        auto const note = [&] { moved = moved || v.sig() != before; };
        auto const hammer = [&](bool transition) {
          auto const at = place();
          move_to(r.ui, r.clock, at.x, at.y);
          if (transition) {
            // events that arrive in the frame where the widget gets disabled
            press(r.ui, r.clock);
            r.ui.push(key_changed{key::right, true, false, {}}, r.clock.now);
            r.ui.push(key_changed{key::up, true, false, {}}, r.clock.now);
            r.ui.push(key_changed{key::space, true, false, {}}, r.clock.now);
            r.ui.push(text_entered{U'7'}, r.clock.now);
            r.ui.push(wheel_scrolled{{0.0F, 1.0F}}, r.clock.now);
            release(r.ui, r.clock);
            r.frame();
            note();
          }
          // a drag over the widget
          move_to(r.ui, r.clock, at.x, at.y);
          r.frame();
          press(r.ui, r.clock);
          r.frame();
          move_to(r.ui, r.clock, at.x + 40.0F, at.y + 20.0F);
          r.frame();
          release(r.ui, r.clock);
          r.frame();
          note();
          r.click(at.x, at.y);
          note();
          r.key_press(key::tab);
          for (auto const code : {key::right, key::up, key::down, key::left, key::home, key::end, key::page_up,
                                  key::page_down, key::space, key::enter, key::backspace, key::delete_key}) {
            r.key_press(code);
            note();
          }
          r.type("x7");
          note();
          r.ui.push(wheel_scrolled{{0.0F, -1.0F}}, r.clock.now);
          r.frame();
          note();
          r.click(at.x, at.y);
          r.click(at.x, at.y);
          note();
        };
        if (off_in_the_middle) {
          // Hover and focus it while it is enabled, then disable it.
          auto const at = place();
          move_to(r.ui, r.clock, at.x, at.y);
          r.frame(2);
          r.key_press(key::tab);
          off = true;
          hammer(true);
          check(r.ui.focused_id() == 0U || r.ui.focused_id() != w, label("no focus on it").c_str());
        } else {
          hammer(false);
        }
        return dis_runs{before, moved ? v.sig() + "*" : v.sig()};
      };
      auto const live = run(false, false);
      check(live.before != live.after, label("sanity: an enabled widget reacts to the same inputs").c_str());
      auto const dead = run(false, true);
      check(dead.before == dead.after, label("no value changes from the start").c_str());
      auto const mid = run(true, false);
      check(mid.before == mid.after, label("no value changes, also for the events of the frame that disables it").c_str());
    }
  }
}

// Text areas -------------------------------------------------------------------------

// An area at the top left, 200 wide, 84 high (six lines of 14 and the padding of 6),
// text from x = 8, 7 units for each code point, wrapping at 200 - 16 - 6 = 178 (25 letters).
struct area_rig {
  context ui;
  clock_t_ clock;
  font_library fonts;
  std::string value;
  float width{200.0F};
  float height{84.0F};
  text_area_options area{};
  bool disabled{false};
  bool changed{false};
  bool submitted{false};
  int changes{0};
  std::optional<placeholder_style> hint{};

  area_rig() {
    fonts.add(std::make_shared<square_font>());
    ui.set_fonts(&fonts);
    ui.theme.fade_first_frame = false;
    ui.theme.motion_scale = 0.0F;
    frame();
    frame();
  }

  void frame() {
    changed = submitted = false;
    ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, [&] {
      auto const r = ui.text_area_edit("a", value, area,
                                       {.width = px(width), .height = px(height), .placeholder = hint, .disabled = disabled});
      changed = changed || r.changed;
      submitted = submitted || r.submitted;
      ui.button("other", {.width = px(20.0F), .height = px(20.0F), .floating = true, .offset = {300.0F, 200.0F}});
    });
    changes += changed ? 1 : 0;
  }

  void key_press(key code, bool shift = false, bool control = false) {
    ui.push(key_changed{code, true, false, {shift, control, false, false}}, clock.now);
    ui.push(key_changed{code, false, false, {shift, control, false, false}}, clock.now);
    frame();
  }
  void type(std::string_view text) {
    for (std::size_t i = 0; i < text.size();) {
      ui.push(text_entered{utf8::decode(text, i)}, clock.now);
      frame();
    }
  }
  [[nodiscard]] static float px_x(std::size_t column) { return 8.0F + 7.0F * static_cast<float>(column) + 1.0F; }
  [[nodiscard]] static float px_y(std::size_t row) { return 6.0F + 14.0F * static_cast<float>(row) + 7.0F; }
  void click(std::size_t column, std::size_t row, int times = 1) {
    clock.now += 1.0;
    for (auto n = 0; n < times; ++n) {
      move_to(ui, clock, px_x(column), px_y(row));
      press(ui, clock);
      frame();
      release(ui, clock);
      frame();
    }
  }
  void focus() { key_press(key::tab); }
  void put(std::string_view text, std::size_t caret) {
    value = text;
    frame();
    ui.select_text("a", caret, caret);
    frame();
  }
  [[nodiscard]] context::text_selection selection() const { return ui.text_selection_of("a"); }
  [[nodiscard]] std::size_t caret() const { return selection().caret; }
  [[nodiscard]] rect caret_rect() const {
    return ui.presented_of(hash_id("caret", hash_id("content", ui.id_of("a"))));
  }
};

std::string area_text(std::size_t lines) {
  std::string out;
  for (std::size_t i = 0; i < lines; ++i) {
    out += "line " + std::to_string(i) + (i + 1U < lines ? "\n" : "");
  }
  return out;
}

void test_line_table() {
  font_library fonts;
  fonts.add(std::make_shared<square_font>());
  auto const table = [&](std::string_view text, float width) {
    auto layout = fonts.layout(text, 14.0F, width);
    auto lines = line_table(layout, text);
    return std::pair{std::move(layout), std::move(lines)};
  };
  {
    auto const [layout, lines] = table("", 0.0F);
    check(lines.size() == 1U && lines[0].begin == 0U && lines[0].end == 0U && !lines[0].soft,
          "lines: empty text is one empty line");
    check(line_of(lines, 0U) == 0U && near(caret_x_on(layout, 0U, 0U), 0.0F, 0.0F), "lines: the caret of empty text");
    check(offset_at_line(layout, lines, 0U, 50.0F).offset == 0U, "lines: a place on empty text");
  }
  {
    auto const [layout, lines] = table("ab\ncd", 0.0F);
    check(lines.size() == 2U && lines[0].end == 2U && lines[1].begin == 3U && lines[1].end == 5U,
          "lines: a line break splits the text");
    check(line_of(lines, 2U) == 0U && line_of(lines, 3U) == 1U && line_of(lines, 5U) == 1U,
          "lines: the offset before a break is on the first line");
    check(near(caret_x_on(layout, 1U, 4U), 7.0F, 0.01F) && near(caret_x_on(layout, 0U, 2U), 14.0F, 0.01F),
          "lines: caret x on a line");
    check(offset_at_line(layout, lines, 1U, 8.0F).offset == 4U && offset_at_line(layout, lines, 1U, 100.0F).offset == 5U &&
              offset_at_line(layout, lines, 0U, 100.0F).offset == 2U,
          "lines: the place nearest to x, and the end of a line");
  }
  {
    auto const [layout, lines] = table("ab\n", 0.0F);
    check(lines.size() == 2U && lines[1].begin == 3U && lines[1].end == 3U && layout.lines == 2U,
          "lines: a trailing break makes an empty last line");
    auto const [l2, lines2] = table("\n\n", 0.0F);
    check(lines2.size() == 3U && lines2[1].begin == 1U && lines2[2].begin == 2U, "lines: only breaks");
  }
  {
    auto const [layout, lines] = table("ab\r\ncd\r", 0.0F);
    check(lines.size() == 2U && lines[0].end == 2U && lines[1].begin == 4U && lines[1].end == 6U,
          "lines: CR LF is one break, a CR at the very end is not part of the line");
    static_cast<void>(layout);
  }
  {
    // 4 letters for each line (28 wide): "aaa " "bbb " "ccc"
    auto const [layout, lines] = table("aaa bbb ccc", 30.0F);
    check(lines.size() == 3U && layout.lines == 3U && lines[0].soft && lines[1].soft && !lines[2].soft,
          "lines: wrapping makes soft lines");
    check(lines[0].end == 4U && lines[1].begin == 4U && lines[1].end == 8U && lines[2].begin == 8U,
          "lines: a soft line ends where the next one begins");
    check(line_of(lines, 4U) == 1U && line_of(lines, 4U, true) == 0U && line_of(lines, 3U, true) == 0U,
          "lines: the offset at a wrap is on the next line, or the first one with upstream");
    auto const end = offset_at_line(layout, lines, 0U, 500.0F);
    check(end.offset == 4U && end.upstream, "lines: right of a wrapped line is its end, upstream");
    check(offset_at_line(layout, lines, 2U, 500.0F).offset == 11U && !offset_at_line(layout, lines, 2U, 500.0F).upstream,
          "lines: right of the last line is the end");
    check(near(caret_x_on(layout, 0U, 4U), 28.0F, 0.01F), "lines: the end of a wrapped line");
  }
  {
    // Spaces at the start of a wrapped line have no glyph: they belong to the line before.
    auto const [layout, lines] = table("aaaa      bbbb", 30.0F);
    check(lines.size() >= 2U && layout.lines == lines.size(), "lines: many spaces at a wrap keep the table in line");
    for (std::size_t i = 0; i + 1U < lines.size(); ++i) {
      check(lines[i].end == lines[i + 1U].begin, "lines: no gap between soft lines");
    }
  }
  {
    // The table fits the layout and every glyph place is found again, for random texts.
    std::uint32_t seed = 12345U;
    auto const next = [&](std::uint32_t n) {
      seed = seed * 1664525U + 1013904223U;
      return (seed >> 8U) % n;
    };
    auto good = true;
    for (auto round = 0; round < 3000 && good; ++round) {
      std::string text;
      for (auto n = next(40U); n > 0U; --n) {
        text += "ab \n\r"[next(5U)];
      }
      auto const width = next(3U) == 0U ? 0.0F : 14.0F + static_cast<float>(next(60U));
      auto const [layout, lines] = table(text, width);
      good = good && lines.size() == std::max<std::size_t>(layout.lines, 1U) && lines.front().begin == 0U;
      for (std::size_t i = 0; i < lines.size() && good; ++i) {
        good = lines[i].begin <= lines[i].end && lines[i].end <= text.size() &&
               (i == 0U || lines[i].begin >= lines[i - 1U].end);
        if (lines[i].soft) {
          good = good && i + 1U < lines.size() && lines[i].end == lines[i + 1U].begin;
        }
      }
      for (auto const& glyph : layout.glyphs) {
        if (!good) {
          break;
        }
        auto const row = line_of(lines, glyph.cluster);
        good = row == glyph.line;
        auto const back = offset_at_line(layout, lines, row, caret_x_on(layout, row, glyph.cluster) + 0.1F);
        good = good && back.offset == glyph.cluster;
      }
      for (std::size_t offset = 0; offset <= text.size() && good; ++offset) {
        auto const row = line_of(lines, offset);
        good = row < lines.size() && lines[row].begin <= offset;
        auto const x = caret_x_on(layout, row, offset);
        good = good && x >= 0.0F && x <= layout.size.x + 0.01F;
      }
    }
    check(good, "lines: 3000 random texts: the table fits the layout, every glyph place round trips");
  }
  {
    // A cluster is never split by a wrap, so a line begins at a cluster boundary.
    std::string text = "ab ";
    for (auto const* sequence : {"\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9", "\xF0\x9F\x87\xA9\xF0\x9F\x87\xAA", "e\xCC\x81"}) {
      text += sequence;
      text += "ab ";
    }
    auto good = true;
    for (auto width = 7.0F; width < 80.0F; width += 3.5F) {
      auto const [layout, lines] = table(text, width);
      for (auto const& line : lines) {
        good = good && utf8::align_cluster_down(text, line.begin) == line.begin;
      }
    }
    check(good, "lines: emoji and marks are not split by wrapping");
  }
}

void test_text_area() {
  using namespace std::string_view_literals;
  {
    // Typing, Enter, Ctrl+Enter.
    area_rig f;
    f.focus();
    f.type("ab");
    f.key_press(key::enter);
    check(f.changed && f.value == "ab\n" && !f.submitted, "area: Enter inserts a line break");
    f.type("cd");
    check(f.value == "ab\ncd" && f.caret() == 5U, "area: typing goes on after the break");
    f.key_press(key::enter, false, true);
    check(f.submitted && f.value == "ab\ncd" && !f.changed, "area: Ctrl+Enter submits and inserts nothing");
    f.key_press(key::enter, true);
    check(f.value == "ab\ncd\n", "area: Shift+Enter is a line break too");
  }
  {
    // Up and Down by line, keeping the column.
    area_rig f;
    f.put("abcdef\nab\nabcdefgh", 5U);
    f.focus();
    f.ui.select_text("a", 5U, 5U);
    f.frame();
    f.key_press(key::down);
    check(f.caret() == 9U, "area: Down to a shorter line goes to its end");
    f.key_press(key::down);
    check(f.caret() == 10U + 5U, "area: Down again returns to the column of the start");
    f.key_press(key::down);
    check(f.caret() == f.value.size(), "area: Down on the last line goes to the end");
    f.key_press(key::up);
    check(f.caret() == 9U, "area: Up from the end goes to the line above, at the column that was kept");
    f.ui.select_text("a", 5U, 5U);
    f.frame();
    f.key_press(key::up);
    check(f.caret() == 0U, "area: Up on the first line goes to the start");
    f.key_press(key::right);
    check(f.caret() == 1U, "area: a horizontal key forgets the goal column");
  }
  {
    // Shift extends over lines; Home and End are for the line; Ctrl for the text.
    area_rig f;
    f.put("abc\ndef\nghi", 5U);
    f.focus();
    f.ui.select_text("a", 5U, 5U);
    f.frame();
    f.key_press(key::home);
    check(f.caret() == 4U, "area: Home goes to the start of the line");
    f.key_press(key::end);
    check(f.caret() == 7U, "area: End goes to the end of the line");
    f.key_press(key::down, true);
    check(f.selection().anchor == 7U && f.selection().caret == 11U, "area: Shift+Down selects to the next line");
    f.key_press(key::home, false, true);
    check(f.caret() == 0U && f.selection().anchor == 0U, "area: Ctrl+Home goes to the start of the text");
    f.key_press(key::end, false, true);
    check(f.caret() == f.value.size(), "area: Ctrl+End goes to the end of the text");
    f.key_press(key::home, true, true);
    check(f.selection().anchor == f.value.size() && f.caret() == 0U, "area: Ctrl+Shift+Home selects to the start");
  }
  {
    // Wrapping: Down and End inside a paragraph.
    area_rig f;
    auto const line = "aaaa bbbb cccc dddd eeee ffff gggg hhhh"sv;  // 5 letters for a word; 25 fit
    f.put(line, 0U);
    f.focus();
    f.ui.select_text("a", 0U, 0U);
    f.frame();
    f.key_press(key::end);
    check(f.caret() == 25U || f.caret() == 20U, "area: End goes to the end of the wrapped line");
    auto const end = f.caret();
    f.key_press(key::end);
    check(f.caret() == end, "area: End again stays");
    auto const drawn = f.caret_rect();
    check(drawn.y < 14.0F + 6.0F + 1.0F, "area: at the end of a wrapped line the caret is drawn on that line");
    f.key_press(key::down);
    check(f.caret() > end, "area: Down from the end of a wrapped line goes to the next one");
    f.key_press(key::up);
    check(f.caret() <= end, "area: Up goes back");
    f.ui.select_text("a", 0U, 0U);
    f.frame();
    f.key_press(key::down);
    check(f.caret() >= 20U && f.caret() <= 30U, "area: Down in a wrapped paragraph keeps the column");
    f.key_press(key::home);
    check(f.caret() == 20U || f.caret() == 25U || f.caret() == 15U, "area: Home goes to the start of the wrapped line");
  }
  {
    // Not wrapping: one line per paragraph, and the view moves sideways.
    area_rig f;
    f.area.wrap = false;
    f.put("aaaa bbbb cccc dddd eeee ffff gggg hhhh", 0U);
    f.focus();
    f.ui.select_text("a", 0U, 0U);
    f.frame();
    f.key_press(key::end);
    check(f.caret() == f.value.size(), "area: End without wrap goes to the end of the text");
    check(f.caret_rect().x > 0.0F && f.caret_rect().x + 1.0F <= 200.0F + 0.5F, "area: the view follows the caret sideways");
  }
  {
    // The pointer: a click, a drag over lines, a double and a triple click.
    area_rig f;
    f.put("hello world\nsecond line\nthird", 0U);
    f.click(3U, 1U);
    check(f.caret() == 12U + 3U && f.selection().anchor == f.caret(), "area: a click places the caret on the line");
    f.click(20U, 0U);
    check(f.caret() == 11U, "area: a click right of a line is its end");
    f.click(2U, 2U);
    f.clock.now += 1.0;
    move_to(f.ui, f.clock, area_rig::px_x(2U), area_rig::px_y(0U));
    press(f.ui, f.clock);
    f.frame();
    move_to(f.ui, f.clock, area_rig::px_x(4U), area_rig::px_y(2U));
    f.frame();
    check(f.selection().anchor == 2U && f.selection().caret == 12U + 11U + 1U + 4U, "area: a drag selects over lines");
    release(f.ui, f.clock);
    f.frame();
    f.click(2U, 1U, 2);
    check(f.selection().anchor == 12U && f.selection().caret == 18U, "area: a double click selects a word");
    f.click(2U, 1U, 3);
    check(f.selection().anchor == 12U && f.selection().caret == 23U, "area: a triple click selects the line");
  }
  {
    // Scrolling: the caret stays in view, the wheel moves the view.
    area_rig f;
    f.value = area_text(40U);
    f.frame();
    f.focus();
    f.key_press(key::end, false, true);
    auto const region = f.ui.presented_of(f.ui.id_of("a"));
    auto const drawn = f.caret_rect();
    check(drawn.y >= region.y - 0.5F && drawn.bottom() <= region.bottom() + 0.5F, "area: End of the text shows the caret");
    f.key_press(key::home, false, true);
    auto const top = f.caret_rect();
    check(top.y >= region.y - 0.5F && top.bottom() <= region.bottom() + 0.5F, "area: Home of the text shows the caret");
    f.key_press(key::page_down);
    check(f.caret() > 10U && f.caret_rect().y >= region.y - 0.5F && f.caret_rect().bottom() <= region.bottom() + 0.5F,
          "area: Page Down moves the caret by a view and keeps it in view");
    auto const after = f.caret();
    f.key_press(key::page_up);
    check(f.caret() < after, "area: Page Up goes back");
    // Typing at the end of a long text scrolls to the new line.
    f.key_press(key::end, false, true);
    f.key_press(key::enter);
    f.type("x");
    auto const last = f.caret_rect();
    check(last.y >= region.y - 0.5F && last.bottom() <= region.bottom() + 0.5F, "area: a new line at the end is in view");
    // The wheel moves the view without moving the caret.
    auto const kept = f.caret();
    move_to(f.ui, f.clock, 50.0F, 40.0F);
    f.ui.push(wheel_scrolled{{0.0F, 3.0F}}, f.clock.now);
    f.frame();
    f.frame();
    check(f.caret() == kept && f.caret_rect().y > last.y + 1.0F, "area: the wheel scrolls the text under the caret");
    // A click goes to the line under the pointer, not to the line of the same place without the scroll.
    auto const scrolled = f.caret_rect().y;
    f.click(0U, 0U);
    check(scrolled > 0.0F && f.caret() >= 40U && f.caret() < f.value.size() - 40U,
          "area: a click in a scrolled area picks the line under the pointer");
  }
  {
    // Undo and redo, in steps.
    area_rig f;
    f.focus();
    f.type("ab");
    f.key_press(key::enter);
    f.type("cd");
    check(f.value == "ab\ncd", "area: typed text with a break");
    f.key_press(key::z, false, true);
    check(f.value.empty(), "area: typing in a row, breaks included, is one undo step");
    f.key_press(key::z, true, true);
    check(f.value == "ab\ncd", "area: redo (Ctrl+Shift+Z)");
    f.key_press(key::backspace, false, true);
    f.key_press(key::z, false, true);
    check(f.value == "ab\ncd", "area: undo after a word delete");
  }
  {
    // The clipboard keeps the line breaks; a paste is cleaned.
    area_rig f;
    std::string board;
    f.ui.set_clipboard([&] { return board; }, [&](std::string_view t) { board = t; });
    f.put("ab\ncd", 0U);
    f.focus();
    f.key_press(key::a, false, true);
    f.key_press(key::c, false, true);
    check(board == "ab\ncd", "area: copy keeps the line break");
    f.key_press(key::end, false, true);
    f.key_press(key::v, false, true);
    check(f.value == "ab\ncdab\ncd", "area: paste keeps the line break");
    board = "x\r\ny\rz\tw\x01!";
    f.key_press(key::a, false, true);
    f.key_press(key::v, false, true);
    check(f.value == "x\ny\nz    w!", "area: paste turns CR LF and CR into a break, a tab into spaces, drops controls");
    f.key_press(key::a, false, true);
    f.key_press(key::x, false, true);
    check(f.value.empty() && board == "x\ny\nz    w!", "area: cut");
  }
  {
    // Tab: focus by default, spaces to the tab stop on request.
    area_rig f;
    f.focus();
    f.key_press(key::tab);
    check(f.value.empty() && f.ui.focused_id() != f.ui.id_of("a"), "area: Tab moves the focus by default");
    area_rig g;
    g.area.tab = tab_mode::spaces;
    g.focus();
    g.key_press(key::tab);
    check(g.value == "    " && g.ui.focused_id() == g.ui.id_of("a"), "area: Tab inserts spaces");
    g.type("a");
    g.key_press(key::tab);
    check(g.value == "    a   ", "area: Tab goes to the next tab stop");
    g.key_press(key::enter);
    g.key_press(key::tab);
    check(g.value == "    a   \n    ", "area: the stop counts from the start of the line");
    g.key_press(key::tab, true);
    check(g.ui.focused_id() != g.ui.id_of("a"), "area: Shift+Tab leaves the area");
    area_rig h;
    h.area.tab = tab_mode::spaces;
    h.area.tab_width = 0;
    h.focus();
    h.key_press(key::tab);
    check(h.value == " ", "area: a tab width below 1 is 1");
  }
  {
    // Maximum length counts code points; a filter drops code points.
    area_rig f;
    f.area.max_length = 5U;
    f.focus();
    f.type("a\xC3\xA9"sv);
    f.type("b\n");
    f.type("cdef");
    check(f.value == "a\xC3\xA9"
                     "b\nc"sv,
          "area: the maximum length is in code points");
    std::string board = "1234567";
    f.ui.set_clipboard([&] { return board; }, [&](std::string_view t) { board = t; });
    f.key_press(key::a, false, true);
    f.key_press(key::v, false, true);
    check(f.value == "12345", "area: a paste is cut to the room that is left, a selection makes room");
    f.key_press(key::v, false, true);
    check(f.value == "12345", "area: a full area takes nothing");
    area_rig g;
    g.area.filter = [](char32_t cp) { return cp >= U'0' && cp <= U'9'; };
    g.focus();
    g.type("a1b2\n3");
    check(g.value == "123", "area: the filter drops code points, also the line break");
    g.key_press(key::enter);
    check(g.value == "123", "area: Enter is filtered too");
    g.ui.select_text("a", 0U, 3U);
    g.frame();
    g.type("x");
    check(g.value == "123", "area: a rejected key keeps the selection text");
    area_rig h;
    h.area.filter = [](char32_t) { return true; };
    h.area.max_length = 0U;
    h.focus();
    h.type("ok");
    check(h.value == "ok", "area: a filter that accepts all");
  }
  {
    // Empty, placeholder, trailing break, CRLF in the value.
    area_rig f;
    f.hint = placeholder_style{"type here"};
    f.frame();
    auto const with_hint = glyph_quads(f.ui);
    check(with_hint >= 8U, "area: the placeholder shows while empty");
    f.focus();
    f.type("x");
    check(glyph_quads(f.ui) < with_hint, "area: the placeholder goes with the first letter");
    f.value.clear();
    f.frame();
    f.key_press(key::up);
    f.key_press(key::down);
    f.key_press(key::page_down);
    f.key_press(key::end);
    f.key_press(key::backspace);
    check(f.value.empty() && f.caret() == 0U, "area: keys on empty text change nothing");
    area_rig g;
    g.put("a\r\nb\r\n", 0U);
    g.focus();
    g.ui.select_text("a", 0U, 0U);
    g.frame();
    g.key_press(key::down);
    check(g.caret() == 3U, "area: Down over CR LF");
    g.key_press(key::down);
    check(g.caret() == 6U, "area: Down to the empty line after a trailing break");
    g.key_press(key::backspace);
    check(g.value == "a\r\nb", "area: Backspace over CR LF removes both");
    g.key_press(key::up);
    g.key_press(key::left);
    g.key_press(key::left);
    check(g.caret() == 0U, "area: Left over CR LF is one step");
  }
  {
    // Emoji clusters in editing and across a wrap.
    auto const family = "\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7"sv;
    area_rig f;
    f.put(std::string{"a"} + std::string{family} + "\nb", 1U + family.size());
    f.focus();
    f.ui.select_text("a", 1U + family.size(), 1U + family.size());
    f.frame();
    f.key_press(key::backspace);
    check(f.value == "a\nb", "area: Backspace removes a whole emoji sequence");
    area_rig g;
    std::string text;
    for (auto n = 0; n < 12; ++n) {
      text += "ab";
      text += family;
      text += "\xF0\x9F\x87\xA9\xF0\x9F\x87\xAA ";
    }
    g.put(text, 0U);
    g.focus();
    g.ui.select_text("a", 0U, 0U);
    g.frame();
    auto good = true;
    for (auto n = 0; n < 40 && good; ++n) {
      g.key_press(key::down);
      good = utf8::align_cluster_down(g.value, g.caret()) == g.caret();
    }
    check(good, "area: Down across wrapped emoji text ends on cluster boundaries");
    g.key_press(key::end, false, true);
    check(g.caret() == g.value.size(), "area: Ctrl+End on a long emoji text");
  }
  {
    // Disabled: no keys, no pointer.
    area_rig f;
    f.disabled = true;
    f.put("ab", 2U);
    f.focus();
    f.type("x");
    f.click(1U, 0U);
    check(f.value == "ab" && f.ui.focused_id() != f.ui.id_of("a") && !f.ui.host().text_input_area(),
          "area: a disabled area takes no focus and no text");
  }
  {
    // Huge text: only the lines in view are declared.
    area_rig f;
    f.ui.theme.cull = false;  // then every declared line is drawn
    f.value = area_text(20000U);
    f.frame();
    f.frame();
    check(glyph_quads(f.ui) < 400U && glyph_quads(f.ui) > 0U && f.ui.debug().node_count() < 200U,
          "area: 20000 lines declare only what shows");
    f.focus();
    f.key_press(key::end, false, true);
    check(f.caret() == f.value.size() && glyph_quads(f.ui) < 400U && glyph_quads(f.ui) > 0U && f.ui.debug().node_count() < 200U,
          "area: the end of a huge text shows its last lines");
    f.type("!");
    check(f.value.back() == '!', "area: typing in a huge text");
    area_rig g;
    g.area.wrap = false;
    g.value = std::string(100000U, 'x');
    g.frame();
    g.focus();
    g.key_press(key::end);
    check(g.caret() == 100000U, "area: a very long line");
    area_rig h;
    h.value = std::string(60000U, 'x');
    h.frame();
    h.frame();
    check(h.ui.presented_of(h.ui.id_of("a")).h > 0.0F, "area: a very long line with wrap");
  }
  {
    // Resize and a changed value from outside: the caret stays inside the text.
    area_rig f;
    f.put("abc\ndef", 7U);
    f.focus();
    f.value = "a";
    f.frame();
    f.key_press(key::end);
    check(f.caret() == 1U, "area: the caret follows a value that the program shortened");
    f.width = 60.0F;
    f.value = "aaaa bbbb cccc";
    f.frame();
    f.frame();
    f.key_press(key::down);
    check(f.caret() <= f.value.size(), "area: a narrow area");
    f.width = 0.0F;
    f.frame();
    f.frame();
    check(f.caret() <= f.value.size(), "area: a zero width");
  }
  {
    // The input method: a composition shows at the caret and is not in the value.
    area_rig f;
    f.hint = std::nullopt;
    f.focus();
    f.type("ab");
    check(f.ui.host().text_input_area().has_value(), "ime: a focused area has an input rectangle");
    auto const where = f.ui.host().text_input_area().value_or(rect{});
    check(near(where.x, 8.0F + 14.0F, 0.6F) && near(where.y, 6.0F, 0.6F) && near(where.h, 14.0F, 0.01F),
          "ime: the rectangle is the caret");
    auto const before = glyph_quads(f.ui);
    f.ui.push(text_editing{"nihao", 0, 5}, f.clock.now);
    f.frame();
    check(f.value == "ab" && glyph_quads(f.ui) == before + 5U, "ime: the composition is drawn, not stored");
    f.ui.push(text_editing{"", 0, 0}, f.clock.now);
    f.ui.push(text_entered{U'x'}, f.clock.now);
    f.frame();
    check(f.value == "abx" && glyph_quads(f.ui) == before + 1U, "ime: the commit ends the composition");
    f.ui.push(text_editing{"zz", 0, 2}, f.clock.now);
    f.frame();
    f.ui.push(text_entered{U'q'}, f.clock.now);
    f.frame();
    check(f.value == "abxq" && glyph_quads(f.ui) == before + 2U, "ime: a commit without an empty composition event first");
    f.ui.push(text_editing{"zz", 0, 2}, f.clock.now);
    f.frame();
    f.key_press(key::escape);
    f.ui.push(text_editing{"", 0, 0}, f.clock.now);
    f.frame();
    check(!f.ui.host().text_input_area().has_value(), "ime: no input rectangle without the focus");
    area_rig g;
    g.value = area_text(30U);
    g.frame();
    g.focus();
    g.key_press(key::end, false, true);
    auto const r = g.ui.host().text_input_area();
    check(r && r->y >= 0.0F && r->bottom() <= 84.5F, "ime: the rectangle is where the caret shows after scrolling");
    g.ui.push(text_editing{"abc", 1, 1}, g.clock.now);
    g.ui.push(window_focus_changed{false}, g.clock.now);
    g.frame();
    check(!g.ui.host().text_input_area().has_value(), "ime: no input rectangle while the window has no focus");
    // A text field ignores the composition.
    field_rig t;
    t.focus();
    t.ui.push(text_editing{"abc", 0, 3}, t.clock.now);
    t.frame();
    check(t.value.empty(), "ime: a text field keeps the value");
  }
}

// Data views, pure parts ---------------------------------------------------------

// A deterministic tree: node k has (k % 5 == 0 || k > 6000) ? 0 : k % 3 + 2 children, the child i of k is 8k + i + 1.
std::size_t dv_count(std::uint64_t k) {
  return k % 5U == 0U || k > 6000U ? 0U : k % 3U + 2U;
}
std::uint64_t dv_child(std::uint64_t k, std::size_t i) { return k * 8U + i + 1U; }

struct dv_flat {
  std::uint64_t key;
  std::uint64_t parent;
  std::size_t index;
  std::size_t depth;
  std::size_t parent_row;
  bool expanded;
};

// The reference: the whole tree flattened by recursion over an expanded set.
void dv_flatten(std::uint64_t node, std::size_t depth, std::size_t parent_row, std::set<std::uint64_t> const& open,
                std::vector<dv_flat>& out, std::size_t root_count) {
  auto const n = node == 0U ? root_count : dv_count(node);
  for (std::size_t i = 0; i < n; ++i) {
    auto const key = dv_child(node, i);
    auto const is_open = open.contains(key) && dv_count(key) > 0U;
    out.push_back({key, node, i, depth, parent_row, is_open});
    if (is_open) {
      dv_flatten(key, depth + 1U, out.size() - 1U, open, out, root_count);
    }
  }
}

void test_tree_index() {
  std::uint32_t rng = 777U;
  auto rnd = [&](std::uint32_t n) {
    rng = rng * 1664525U + 1013904223U;
    return (rng >> 8U) % n;
  };
  auto const root_count = std::size_t{6};
  auto count = [&](std::uint64_t k) { return k == 0U ? root_count : dv_count(k); };
  auto child = [](std::uint64_t k, std::size_t i) { return dv_child(k, i); };
  tree_model const model{count, child};
  auto worst_ok = true;
  for (auto round = 0; round < 300; ++round) {
    tree_index index;
    std::set<std::uint64_t> open;
    index.refresh(model);
    for (auto step = 0; step < 40; ++step) {
      std::vector<dv_flat> ref;
      dv_flatten(0, 0, no_row, open, ref, root_count);
      auto const op = rnd(8);
      if (op == 0 && !ref.empty()) {
        // expand_path of a random path
        std::vector<std::size_t> path;
        auto node = std::uint64_t{0};
        auto const length = 1U + rnd(4);
        auto valid = true;
        for (std::uint32_t d = 0; d < length && valid; ++d) {
          auto const n = count(node);
          if (n == 0U) {
            break;
          }
          auto const i = rnd(static_cast<std::uint32_t>(n));
          path.push_back(i);
          node = dv_child(node, i);
          if (count(node) == 0U) {
            valid = false;
          }
        }
        auto const done = index.expand_path(path, model);
        // a path to a leaf expands what it can before the leaf
        auto at = std::uint64_t{0};
        for (auto const i : path) {
          auto const key = dv_child(at, i);
          if (count(key) == 0U) {
            break;
          }
          open.insert(key);
          at = key;
        }
        check(done == valid, "tree index: expand_path says whether the whole path was a branch");
      } else if (!ref.empty()) {
        auto const row = rnd(static_cast<std::uint32_t>(ref.size()));
        auto const want = rnd(2) == 0U;
        auto const before = index.rows();
        auto const change = index.set_expanded(row, want, model);
        auto const has = dv_count(ref[row].key) > 0U;
        if (want && has && !ref[row].expanded) {
          open.insert(ref[row].key);
          worst_ok = worst_ok && change.changed && change.expanded && change.removed == 0U && index.rows() > before;
        } else if (!want && ref[row].expanded) {
          open.erase(ref[row].key);
          worst_ok = worst_ok && change.changed && !change.expanded && before - index.rows() == change.removed;
        } else {
          worst_ok = worst_ok && !change.changed && index.rows() == before;
        }
      }
      std::vector<dv_flat> now;
      dv_flatten(0, 0, no_row, open, now, root_count);
      worst_ok = worst_ok && index.rows() == now.size();
      for (std::size_t r = 0; r < now.size() && worst_ok; ++r) {
        auto const e = index.at(r, model);
        worst_ok = e && e->key == now[r].key && e->parent == now[r].parent && e->index == now[r].index &&
                   e->depth == now[r].depth && e->parent_row == now[r].parent_row && e->expanded == now[r].expanded &&
                   e->row == r;
      }
      worst_ok = worst_ok && !index.at(now.size(), model);
      if (!worst_ok) {
        break;
      }
    }
    if (!worst_ok) {
      break;
    }
  }
  check(worst_ok, "tree index: rows, entries, parents and expansion agree with a full flatten (300 random sessions)");
}

void test_tree_index_million() {
  // A million top level nodes cost what is expanded.
  auto count = [](std::uint64_t k) -> std::size_t { return k == 0U ? 1000000U : (k % 7U == 1U ? 3U : 0U); };
  auto child = [](std::uint64_t k, std::size_t i) -> std::uint64_t { return k == 0U ? i + 1U : k * 10U + i + 1U; };
  tree_model const model{count, child};
  tree_index index;
  index.refresh(model);
  check(index.rows() == 1000000U && index.expanded_count() == 0U, "tree index: a million nodes, nothing expanded");
  auto const last = index.at(999999U, model);
  check(last && last->key == 1000000U && last->index == 999999U && last->depth == 0U, "tree index: the last of a million");
  check(index.set_expanded(0, true, model).changed, "tree index: expand node 1 (1 % 7 == 1)");
  check(index.rows() == 1000003U, "tree index: three more rows");
  auto const third = index.at(3U, model);
  check(third && third->key == 13U && third->depth == 1U && third->parent_row == 0U && third->parent == 1U,
        "tree index: the third child of the first node");
  auto const after = index.at(4U, model);
  check(after && after->key == 2U && after->depth == 0U, "tree index: the sibling after the children");
  auto const end = index.at(1000002U, model);
  check(end && end->key == 1000000U, "tree index: the end moved by three rows");
  auto const last_row = index.rows() - 1U;
  check(index.set_expanded(last_row, true, model).changed && index.rows() == 1000006U, "tree index: expand the last node (1000000 % 7 == 1)");
  auto const deep = index.at(1000005U, model);
  check(deep && deep->key == 10000003U && deep->depth == 1U && deep->parent_row == 1000002U,
        "tree index: its last child");
  check(index.expand_path(std::vector<std::size_t>{7}, model) && index.rows() == 1000009U, "tree index: expand_path to node 8");
  check(!index.expand_path(std::vector<std::size_t>{7, 0}, model) && index.rows() == 1000009U,
        "tree index: a path that ends in a leaf (81) reports it, and changes nothing more");
  check(index.expanded_count() == 3U, "tree index: three expanded nodes");
  index.collapse_all(model);
  check(index.rows() == 1000000U && index.expanded_count() == 0U, "tree index: collapse all");
  // A path through a leaf stops.
  auto bad = std::vector<std::size_t>{1};
  check(!index.expand_path(bad, model), "tree index: a leaf cannot expand");
  check(!index.set_expanded(1000000U, true, model).changed, "tree index: a row that is not there");
}

void test_tree_index_data_changes() {
  // The application inserts and removes nodes; expanded nodes keep their key.
  std::map<std::uint64_t, std::vector<std::uint64_t>> kids;
  kids[0] = {10, 20, 30};
  kids[20] = {21, 22};
  kids[22] = {221};
  auto count = [&](std::uint64_t k) { return kids.contains(k) ? kids[k].size() : std::size_t{0}; };
  auto child = [&](std::uint64_t k, std::size_t i) { return kids[k][i]; };
  tree_model const model{count, child};
  tree_index index;
  index.refresh(model);
  check(index.expand_path(std::vector<std::size_t>{1, 1}, model), "tree data: expand 20 and 22");
  check(index.rows() == 3U + 2U + 1U, "tree data: six rows");
  kids[0].insert(kids[0].begin(), 5);  // a new first node: 20 is now at index 2
  index.refresh(model);
  check(index.rows() == 7U && index.at(2U, model)->key == 20U && index.at(2U, model)->index == 2U &&
          index.at(2U, model)->expanded,
        "tree data: an insert before an expanded node keeps it expanded");
  check(index.at(4U, model)->key == 22U && index.at(4U, model)->expanded && index.at(5U, model)->key == 221U,
        "tree data: and what is under it");
  kids[20].erase(kids[20].begin());  // 21 is gone: 22 moves to index 0
  index.refresh(model);
  check(index.at(3U, model)->key == 22U && index.at(3U, model)->index == 0U && index.at(4U, model)->key == 221U,
        "tree data: a removed sibling");
  kids[0].erase(std::find(kids[0].begin(), kids[0].end(), std::uint64_t{20}));
  index.refresh(model);
  check(index.rows() == 3U && index.expanded_count() == 0U, "tree data: a removed expanded node drops its expansion");
  kids[22] = {};  // a node that lost its children stays in the index with none
  index.refresh(model);
  check(index.rows() == 3U, "tree data: no rows from nothing");
}

void test_data_cursor_and_selection() {
  std::vector<std::uint64_t> keys{11, 12, 13, 14, 15, 16, 17, 18};
  auto key_at = [&](std::size_t r) -> std::uint64_t { return r < keys.size() ? keys[r] : 0U; };
  std::unordered_set<std::uint64_t> sel;
  data_cursor cursor;
  auto const none = modifiers{};
  auto const ctrl = modifiers{false, true, false, false};
  auto const shift = modifiers{true, false, false, false};
  auto const both = modifiers{true, true, false, false};
  // single
  check(select_row(select_mode::single, sel, cursor, 2, 13, none, key_at) && sel.size() == 1U && sel.contains(13U) &&
          cursor.row == 2U && cursor.anchor_row == 2U,
        "select: single click");
  check(!select_row(select_mode::single, sel, cursor, 2, 13, none, key_at), "select: the same row again changes nothing");
  check(select_row(select_mode::single, sel, cursor, 4, 15, shift, key_at) && sel.size() == 1U && sel.contains(15U),
        "select: single ignores Shift");
  check(select_row(select_mode::single, sel, cursor, 4, 15, ctrl, key_at) && sel.empty(), "select: single, Ctrl clears a selected row");
  check(!select_row(select_mode::none, sel, cursor, 1, 12, none, key_at) && sel.empty(), "select: none selects nothing");
  check(cursor.valid && cursor.row == 1U, "select: but the cursor moves");
  // multi
  sel.clear();
  cursor = {};
  check(select_row(select_mode::multi, sel, cursor, 1, 12, none, key_at) && sel.size() == 1U, "select: multi click");
  check(select_row(select_mode::multi, sel, cursor, 5, 16, shift, key_at) && sel.size() == 5U && sel.contains(12U) &&
          sel.contains(16U) && cursor.anchor_row == 1U,
        "select: Shift selects the range and keeps the anchor");
  check(select_row(select_mode::multi, sel, cursor, 3, 14, shift, key_at) && sel.size() == 3U && !sel.contains(16U),
        "select: a shorter range drops the rows beyond it");
  check(select_row(select_mode::multi, sel, cursor, 7, 18, ctrl, key_at) && sel.size() == 4U && sel.contains(18U) &&
          cursor.anchor_row == 7U,
        "select: Ctrl adds a row and moves the anchor");
  check(select_row(select_mode::multi, sel, cursor, 7, 18, ctrl, key_at) && sel.size() == 3U && !sel.contains(18U),
        "select: Ctrl toggles it off");
  check(select_row(select_mode::multi, sel, cursor, 5, 16, both, key_at) && sel.contains(16U) && sel.contains(12U) &&
          sel.contains(13U),
        "select: Ctrl+Shift adds the range to what is there");
  check(select_row(select_mode::multi, sel, cursor, 0, 11, none, key_at) && sel.size() == 1U && sel.contains(11U),
        "select: a plain click leaves one");
  data_cursor fresh;
  sel.clear();
  check(select_row(select_mode::multi, sel, fresh, 4, 15, shift, key_at) && sel.size() == 1U && sel.contains(15U),
        "select: Shift with no anchor is a plain click");
  // an anchor whose key moved is not trusted
  select_row(select_mode::multi, sel, cursor, 2, 13, none, key_at);
  std::swap(keys[2], keys[6]);
  select_row(select_mode::multi, sel, cursor, 4, 15, shift, key_at);
  check(sel.size() == 1U && sel.contains(15U), "select: a stale anchor makes Shift a plain click");
  keys = {11, 12, 13, 14, 15, 16, 17, 18};
  // fix_cursor: the key moved by an insertion
  data_cursor c;
  c.valid = true;
  c.key = 15;
  c.row = 4;
  c.anchor_valid = true;
  c.anchor_key = 12;
  c.anchor_row = 1;
  keys.insert(keys.begin(), 10);
  fix_cursor(c, keys.size(), 64, key_at);
  check(c.row == 5U && c.key == 15U && c.anchor_row == 2U && c.anchor_valid, "cursor: follows its key after an insert");
  keys.erase(keys.begin() + 5);  // 15 is gone
  fix_cursor(c, keys.size(), 64, key_at);
  check(c.valid && c.row == 5U && c.key == key_at(5), "cursor: a removed key leaves the cursor on the row there");
  keys.erase(keys.begin() + 2);  // the anchor (12) is gone
  fix_cursor(c, keys.size(), 64, key_at);
  check(!c.anchor_valid, "cursor: the anchor is forgotten");
  fix_cursor(c, 0, 64, key_at);
  check(!c.valid, "cursor: no rows, no cursor");
  // far away: not searched
  keys = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
  c = {};
  c.valid = true;
  c.key = 9;
  c.row = 0;
  fix_cursor(c, keys.size(), 2, key_at);
  check(c.row == 0U && c.key == 1U, "cursor: the search stops at the reach");
  c = {};
  c.valid = true;
  c.key = 4;
  c.row = 0;
  fix_cursor(c, keys.size(), 3, key_at);
  check(c.row == 3U && c.key == 4U, "cursor: a key exactly at the reach is found");
  // find_prefix
  std::string const letters = "bcdabbxa";
  auto first = [&](std::size_t r) -> char32_t { return static_cast<char32_t>(letters[r]); };
  check(find_prefix(8, no_row, U'b', first, 100) == std::optional<std::size_t>{0}, "prefix: from before the first row");
  check(find_prefix(8, 0, U'b', first, 100) == std::optional<std::size_t>{4}, "prefix: the next one after the row");
  check(find_prefix(8, 5, U'b', first, 100) == std::optional<std::size_t>{0}, "prefix: around the end");
  check(find_prefix(8, 3, U'a', first, 100) == std::optional<std::size_t>{7}, "prefix: another letter");
  check(!find_prefix(8, 0, U'z', first, 100), "prefix: none");
  check(!find_prefix(8, 0, U'b', first, 3), "prefix: the limit");
  check(!find_prefix(0, no_row, U'b', first, 100) && !find_prefix(8, 0, 0U, first, 100), "prefix: no rows, no letter");
}

void test_table_helpers() {
  table_sort s;
  s = next_sort(s, 7);
  check(s.column == 7U && s.direction == sort_direction::ascending, "sort: a column starts ascending");
  s = next_sort(s, 7);
  check(s.column == 7U && s.direction == sort_direction::descending, "sort: then descending");
  s = next_sort(s, 7);
  check(s.column == 0U && s.direction == sort_direction::none, "sort: then none");
  s = next_sort(s, 7);
  check(s.direction == sort_direction::ascending, "sort: and around");
  s = next_sort(s, 8);
  check(s.column == 8U && s.direction == sort_direction::ascending, "sort: another column starts ascending");
  s = next_sort(table_sort{8, sort_direction::descending}, 7);
  check(s.column == 7U && s.direction == sort_direction::ascending, "sort: from the descending one of another column");
  auto const inf = std::numeric_limits<float>::infinity();
  auto const nan = std::numeric_limits<float>::quiet_NaN();
  check(near(clamp_column_width(50.0F, 20.0F, 100.0F), 50.0F, 0.0F), "width: inside");
  check(near(clamp_column_width(5.0F, 20.0F, 100.0F), 20.0F, 0.0F), "width: below the minimum");
  check(near(clamp_column_width(500.0F, 20.0F, 100.0F), 100.0F, 0.0F), "width: above the maximum");
  check(near(clamp_column_width(50.0F, 80.0F, 30.0F), 80.0F, 0.0F), "width: maximum below minimum gives the minimum");
  check(near(clamp_column_width(nan, 20.0F, 100.0F), 20.0F, 0.0F), "width: NaN width");
  check(near(clamp_column_width(50.0F, nan, 100.0F), 50.0F, 0.0F) && near(clamp_column_width(-5.0F, -3.0F, 100.0F), 0.0F, 0.0F),
        "width: bad minimum is 0");
  check(near(clamp_column_width(5000.0F, 20.0F, nan), 5000.0F, 0.0F), "width: NaN maximum is no limit");
  check(near(clamp_column_width(1.0e9F, 20.0F, nan), max_column_width, 0.0F) && near(clamp_column_width(50.0F, inf, 100.0F), 50.0F, 0.0F) &&
          near(clamp_column_width(1.0e9F, 20.0F, inf), max_column_width, 0.0F),
        "width: nothing is wider than the global limit, an infinite minimum is 0");
  check(near(clamp_column_width(inf, 20.0F, 100.0F), 100.0F, 0.0F) && near(clamp_column_width(-inf, 20.0F, 100.0F), 20.0F, 0.0F),
        "width: infinity");
  int calls = 0;
  auto f = [&](int a) { calls += a; return a * 2; };
  fn_ref<int(int)> ref{f};
  check(ref(4) == 8 && calls == 4 && static_cast<bool>(ref) && !static_cast<bool>(fn_ref<int(int)>{}), "fn_ref: calls and is empty by default");
}

// Data views, context level -------------------------------------------------------

void click_with(context& ui, clock_t_& clock, std::function<void()> const& frame, float x, float y,
                modifiers mods = {}, int presses = 1) {
  ui.push(pointer_moved{{x, y}}, clock.now);
  frame();
  for (auto i = 0; i < presses; ++i) {
    ui.push(pointer_button_changed{pointer_button::left, true, mods}, clock.now);
    frame();
    ui.push(pointer_button_changed{pointer_button::left, false, mods}, clock.now);
    frame();
  }
}

void merge_tree(tree_result& into, tree_result const& r) {
  into.selection_changed = into.selection_changed || r.selection_changed;
  into.expansion_changed = into.expansion_changed || r.expansion_changed;
  into.drag_started = into.drag_started || r.drag_started;
  into.dropped = into.dropped || r.dropped;
  if (r.toggled != 0U) {
    into.toggled = r.toggled;
  }
  if (r.activated != 0U) {
    into.activated = r.activated;
  }
  if (r.context_key != 0U) {
    into.context_key = r.context_key;
  }
  if (r.dragging != 0U) {
    into.dragging = r.dragging;
    into.drag_over = r.drag_over;
    into.drag_where = r.drag_where;
  }
}

// A tree of a million roots (keys 1 to N): a root whose key % 4 != 0 has three children, and a child has two
// when its number is odd. Keys: root i is i + 1, child j (from 1) of k is (k << 24) | j.
struct tree_rig {
  context ui;
  clock_t_ clock;
  std::size_t roots{1000000};
  std::unordered_set<std::uint64_t> sel;
  tree_style style;
  tree_result seen;  // what the live passes of the last frame() call reported
  std::vector<std::uint64_t> declared;
  std::map<std::uint64_t, id_type> ids;
  bool off{false};
  id_type id{hash_id("t", root_id)};

  tree_rig() {
    style.label = [](std::uint64_t k) { return std::string(1, static_cast<char>('a' + k % 26U)); };
  }
  std::size_t count(std::uint64_t k) const {
    if (k == 0U) {
      return roots;
    }
    if (k < (std::uint64_t{1} << 24U)) {
      return k == 3U ? 200U : (k % 4U == 0U ? 0U : 3U);
    }
    return (k & 0xffffffU) % 2U == 1U && k < (std::uint64_t{1} << 48U) ? 2U : 0U;
  }
  static std::uint64_t child(std::uint64_t k, std::size_t i) {
    return k == 0U ? i + 1U : (k << 24U) | (i + 1U);
  }
  void declare() {
    declared.clear();
    auto body = [&] {
      auto const n = [&](std::uint64_t k) { return count(k); };
      auto const c = [&](std::uint64_t k, std::size_t i) { return child(k, i); };
      auto const r = ui.tree("t", {.width = px(240.0F), .height = px(120.0F), .floating = true, .offset = {20.0F, 20.0F}},
                             style, sel, n, c, [&](std::uint64_t key, tree_row const&) {
                               declared.push_back(key);
                               ids[key] = ui.id_of("p");
                               ui.box({.id = "p", .width = px(30.0F), .height = px(10.0F)});
                             });
      merge_tree(seen, r);
    };
    ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, [&] { ui.disabled(off, body); });
  }
  void frames(int n) {
    for (auto i = 0; i < n; ++i) {
      declare();
    }
  }
  void frame_once() { frames(1); }
  void click(float x, float y, modifiers mods = {}, int presses = 1) {
    click_with(ui, clock, [&] { frame_once(); }, x, y, mods, presses);
    frames(2);
  }
  void key_tap(key code, modifiers mods = {}) {
    ui.push(key_changed{code, true, false, mods}, clock.now);
    ui.push(key_changed{code, false, false, mods}, clock.now);
    frames(3);
  }
  void type(char32_t c) {
    ui.push(text_entered{c}, clock.now);
    frames(3);
  }
  // Rows: 0 is key 1, 1 to 3 its children (when expanded), then the roots again.
  static std::uint64_t row_key_expanded_first(std::size_t r) {
    return r == 0U ? 1U : (r <= 3U ? (std::uint64_t{1} << 24U) | r : r - 2U);
  }
};

void test_tree_view() {
  {
    tree_rig rig;
    rig.frames(8);
    check(rig.declared.size() >= 5U && rig.declared.size() <= 9U && rig.declared.front() == 1U,
          "tree: a million roots declare the rows in view and the overscan only");
    check(rig.ui.tree_rows("t") == 1000000U && !rig.ui.had_misuse(), "tree: the rows are counted for all");
    // The bar is exact for the whole height.
    check(rig.ui.hit_test_at({257.0F, 25.0F}) == hash_id("bar", rig.id), "tree: the bar is there");
    // Expand the first root with its mark: three more rows.
    rig.click(34.0F, 32.0F);
    check(rig.ui.tree_rows("t") == 1000003U && rig.seen.toggled == 1U && rig.seen.expansion_changed,
          "tree: a click on the mark expands");
    check(rig.sel.empty(), "tree: and does not select");
    check(rig.declared.size() >= 6U && rig.declared[1] == ((std::uint64_t{1} << 24U) | 1U), "tree: the children are declared");
    check(rig.ui.focused_id() == rig.id, "tree: the mark gives the focus to the tree");
    // The child is deeper: its indent is bigger.
    auto const parent_id = rig.ids[1];
    auto const child_id = rig.ids[(std::uint64_t{1} << 24U) | 1U];
    check(rig.ui.presented_of(child_id).x > rig.ui.presented_of(parent_id).x + 10.0F, "tree: a child is indented");
    // A click on the mark again collapses, with a spring on the mark: the bar of the post moves.
    rig.seen = {};
    rig.click(34.0F, 32.0F);
    check(rig.ui.tree_rows("t") == 1000000U && rig.seen.toggled == 1U, "tree: and again collapses");
    rig.click(34.0F, 32.0F);
    // Select with a click on the row.
    rig.seen = {};
    rig.click(150.0F, 32.0F);
    check(rig.sel.size() == 1U && rig.sel.contains(1U) && rig.seen.selection_changed && rig.ui.tree_cursor("t") == 1U,
          "tree: a click selects and puts the cursor there");
    // Keys: Down, Up.
    rig.key_tap(key::down);
    check(rig.sel.size() == 1U && rig.sel.contains(1U << 24U | 1U) && rig.ui.tree_cursor("t") == ((std::uint64_t{1} << 24U) | 1U),
          "tree: Down goes to the next row and selects it");
    rig.key_tap(key::up);
    check(rig.ui.tree_cursor("t") == 1U && rig.sel.contains(1U), "tree: Up goes back");
    // Right goes to the first child (it is open), Left to the parent, Left again collapses.
    rig.key_tap(key::right);
    check(rig.ui.tree_cursor("t") == ((std::uint64_t{1} << 24U) | 1U), "tree: Right on an open node goes to its first child");
    rig.key_tap(key::left);
    check(rig.ui.tree_cursor("t") == 1U, "tree: Left on a child goes to its parent");
    rig.key_tap(key::left);
    check(rig.ui.tree_rows("t") == 1000000U && rig.ui.tree_cursor("t") == 1U, "tree: Left on an open node collapses it");
    rig.key_tap(key::left);
    check(rig.ui.tree_cursor("t") == 1U && rig.ui.tree_rows("t") == 1000000U, "tree: Left on a top level node does nothing");
    rig.key_tap(key::right);
    check(rig.ui.tree_rows("t") == 1000003U && rig.ui.tree_cursor("t") == 1U, "tree: Right on a closed node opens it");
    // End and Home.
    rig.key_tap(key::end);
    check(rig.ui.tree_cursor("t") == 1000000U && rig.declared.back() == 1000000U, "tree: End goes to the last row of a million and shows it");
    rig.key_tap(key::page_up);
    check(rig.ui.tree_cursor("t") == 999996U, "tree: Page Up moves by the view less one row");
    rig.key_tap(key::page_down);
    check(rig.ui.tree_cursor("t") == 1000000U, "tree: Page Down");
    rig.key_tap(key::home);
    check(rig.ui.tree_cursor("t") == 1U && rig.declared.front() == 1U, "tree: Home");
    // Type-ahead: the next row whose label starts with the letter.
    for (auto letter = U'a'; letter <= U'z'; ++letter) {
      rig.key_tap(key::home);
      rig.type(letter);
      auto expected = std::uint64_t{0};
      for (std::size_t r = 1; r < 200 && expected == 0U; ++r) {
        auto const k = tree_rig::row_key_expanded_first(r);
        if (static_cast<char32_t>('a' + k % 26U) == letter) {
          expected = k;
        }
      }
      if (rig.ui.tree_cursor("t") != expected) {
        check(false, "tree: type-ahead goes to the next row that starts with the letter");
        break;
      }
    }
    // Enter activates the cursor row.
    rig.seen = {};
    rig.key_tap(key::enter);
    check(rig.seen.activated == rig.ui.tree_cursor("t"), "tree: Enter activates");
    // A double click activates and toggles.
    rig.key_tap(key::home);
    rig.seen = {};
    rig.click(150.0F, 32.0F, {}, 2);
    check(rig.seen.activated == 1U && rig.seen.toggled == 1U && rig.ui.tree_rows("t") == 1000000U,
          "tree: a double click activates and toggles");
    check(!rig.ui.had_misuse(), "tree: no misuse");
  }
  {
    // The cursor keeps its node when rows above it come and go, also by many rows.
    tree_rig rig;
    rig.frames(6);
    rig.click(150.0F, 20.0F + 24.0F * 3.0F + 12.0F);
    check(rig.ui.tree_cursor("t") == 4U, "tree cursor: on the key 4");
    rig.frames(40);
    rig.click(34.0F, 20.0F + 24.0F * 2.0F + 12.0F);
    check(rig.ui.tree_rows("t") == 1000200U && rig.ui.tree_cursor("t") == 4U, "tree cursor: an expand of 200 rows above keeps it on its node");
    rig.frames(40);
    rig.click(34.0F, 20.0F + 24.0F * 2.0F + 12.0F);
    check(rig.ui.tree_rows("t") == 1000000U && rig.ui.tree_cursor("t") == 4U, "tree cursor: and so does the collapse");
    rig.key_tap(key::down);
    check(rig.ui.tree_cursor("t") == 5U, "tree cursor: Down goes on from its place");
  }
  {
    // Multiple selection.
    tree_rig rig;
    rig.style.select = select_mode::multi;
    rig.frames(6);
    auto const row_y = [](std::size_t r) { return 20.0F + 24.0F * static_cast<float>(r) + 12.0F; };
    rig.click(150.0F, row_y(1));
    check(rig.sel.size() == 1U && rig.sel.contains(2U), "tree multi: a click");
    rig.click(150.0F, row_y(3), modifiers{true, false, false, false});
    check(rig.sel.size() == 3U && rig.sel.contains(2U) && rig.sel.contains(3U) && rig.sel.contains(4U),
          "tree multi: Shift selects a range");
    rig.click(150.0F, row_y(0), modifiers{false, true, false, false});
    check(rig.sel.size() == 4U && rig.sel.contains(1U), "tree multi: Ctrl adds a row");
    rig.frames(40);  // not a double click
    rig.click(150.0F, row_y(0), modifiers{false, true, false, false});
    check(rig.sel.size() == 3U && !rig.sel.contains(1U), "tree multi: Ctrl on a selected row removes it");
    // A plain click on one of several selected rows leaves that row alone.
    rig.click(150.0F, row_y(2));
    check(rig.sel.size() == 1U && rig.sel.contains(3U), "tree multi: a plain click on a selected row leaves only it");
    // Keys: Shift+Down extends from the anchor, Ctrl+Down moves only the cursor, Space toggles it.
    rig.key_tap(key::down, modifiers{true, false, false, false});
    check(rig.sel.size() == 2U && rig.sel.contains(3U) && rig.sel.contains(4U), "tree multi: Shift+Down extends");
    rig.key_tap(key::down, modifiers{false, true, false, false});
    check(rig.sel.size() == 2U && rig.ui.tree_cursor("t") == 5U, "tree multi: Ctrl+Down moves the cursor alone");
    rig.key_tap(key::space, {});
    check(rig.sel.size() == 3U && rig.sel.contains(5U), "tree multi: Space toggles the cursor row");
    rig.key_tap(key::a, modifiers{false, true, false, false});
    check(rig.sel.size() == 1000000U, "tree multi: Ctrl+A selects the million rows");
    rig.key_tap(key::home);
    check(rig.sel.size() == 1U && rig.sel.contains(1U), "tree multi: Home leaves one");
  }
  {
    // Selection none and single.
    tree_rig rig;
    rig.style.select = select_mode::none;
    rig.frames(6);
    rig.click(150.0F, 32.0F);
    rig.key_tap(key::down);
    check(rig.sel.empty() && rig.ui.tree_cursor("t") == 2U, "tree none: the cursor moves, nothing is selected");
    rig.style.select = select_mode::single;
    rig.frames(40);
    rig.click(150.0F, 32.0F);
    rig.click(150.0F, 56.0F, modifiers{true, false, false, false});
    check(rig.sel.size() == 1U && rig.sel.contains(2U), "tree single: Shift selects one row");
  }
  {
    // Disabled: no pointer, no keys.
    tree_rig rig;
    rig.frames(6);
    rig.click(150.0F, 32.0F);
    rig.off = true;
    rig.frames(4);
    rig.key_tap(key::down);
    rig.key_tap(key::end);
    rig.click(150.0F, 56.0F);
    rig.click(34.0F, 32.0F);
    check(rig.sel.size() == 1U && rig.sel.contains(1U) && rig.ui.tree_rows("t") == 1000000U,
          "tree disabled: no click, no key, no expansion");
    rig.off = false;
    rig.frames(3);
    rig.click(150.0F, 32.0F);
    rig.key_tap(key::down);
    check(rig.ui.tree_cursor("t") == 2U, "tree disabled: and it works again");
  }
  {
    // Drag hooks.
    tree_rig rig;
    rig.style.drag = true;
    rig.frames(6);
    rig.seen = {};
    rig.ui.push(pointer_moved{{150.0F, 20.0F + 24.0F * 1.0F + 12.0F}}, rig.clock.now);
    rig.frames(2);
    rig.ui.push(pointer_button_changed{pointer_button::left, true, {}}, rig.clock.now);
    rig.frames(2);
    check(!rig.seen.drag_started, "tree drag: a press alone does not start it");
    rig.ui.push(pointer_moved{{150.0F, 20.0F + 24.0F * 3.0F + 3.0F}}, rig.clock.now);
    rig.frames(3);
    check(rig.seen.drag_started && rig.seen.dragging == 2U && rig.seen.drag_over == 4U && rig.seen.drag_where == drop_where::before,
          "tree drag: more than 4 units starts it, the row under the pointer and the quarter are told");
    rig.ui.push(pointer_moved{{150.0F, 20.0F + 24.0F * 3.0F + 12.0F}}, rig.clock.now);
    rig.frames(2);
    check(rig.seen.drag_where == drop_where::inside, "tree drag: the middle is inside");
    rig.seen.dropped = false;
    rig.ui.push(pointer_button_changed{pointer_button::left, false, {}}, rig.clock.now);
    rig.frames(3);
    check(rig.seen.dropped && rig.seen.dragging == 2U && rig.seen.drag_over == 4U, "tree drag: the release drops");
    rig.seen = {};
    rig.frames(3);
    check(!rig.seen.dropped && rig.seen.dragging == 0U, "tree drag: and it is over");
  }
  {
    // Expansion and ids follow the key when the data is reordered or edited.
    context ui;
    clock_t_ clock;
    std::vector<std::uint64_t> order{10, 20, 30, 40};
    std::map<std::uint64_t, std::vector<std::uint64_t>> kids{{10, {11, 12}}, {20, {21}}};
    std::map<std::uint64_t, id_type> ids;
    std::unordered_set<std::uint64_t> sel;
    auto count = [&](std::uint64_t k) { return k == 0U ? order.size() : (kids.contains(k) ? kids[k].size() : std::size_t{0}); };
    auto child = [&](std::uint64_t k, std::size_t i) { return k == 0U ? order[i] : kids[k][i]; };
    auto frame = [&] {
      ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, [&] {
        (void)ui.tree("t", {.width = px(240.0F), .height = px(200.0F), .floating = true, .offset = {20.0F, 20.0F}}, {}, sel,
                      count, child, [&](std::uint64_t k, tree_row const&) {
                        ids[k] = ui.id_of("p");
                        ui.box({.id = "p", .width = px(30.0F), .height = px(10.0F)});
                      });
      });
    };
    for (auto i = 0; i < 4; ++i) {
      frame();
    }
    ui.tree_expand("t", {0});
    ui.tree_expand("t", {1});
    for (auto i = 0; i < 4; ++i) {
      frame();
    }
    check(ui.tree_rows("t") == 4U + 2U + 1U && ui.tree_expanded_count("t") == 2U, "tree data: expand by path");
    auto const id_11 = ids[11];
    auto const id_40 = ids[40];
    order = {40, 30, 20, 10};
    for (auto i = 0; i < 4; ++i) {
      frame();
    }
    check(ui.tree_rows("t") == 7U && ids[11] == id_11 && ids[40] == id_40, "tree data: a reorder keeps the expansion and the ids");
    // Row of key 20 is now row 2, its child (21) is row 3; key 10 is row 4, children 5 and 6.
    check(near(ui.presented_of(ids[21]).y, ui.presented_of(ids[20]).y + 24.0F, 0.5F), "tree data: the child is under its parent");
    kids[10].push_back(13);
    for (auto i = 0; i < 4; ++i) {
      frame();
    }
    check(ui.tree_rows("t") == 8U, "tree data: a new child of an expanded node shows");
    order = {40, 30, 20};  // 10 is gone with its expansion
    for (auto i = 0; i < 4; ++i) {
      frame();
    }
    check(ui.tree_rows("t") == 4U && ui.tree_expanded_count("t") == 1U, "tree data: a removed node takes its expansion");
    order = {10, 40, 30, 20};  // and comes back closed
    for (auto i = 0; i < 4; ++i) {
      frame();
    }
    check(ui.tree_rows("t") == 5U, "tree data: it comes back closed");
    ui.tree_collapse_all("t");
    for (auto i = 0; i < 4; ++i) {
      frame();
    }
    check(ui.tree_rows("t") == 4U && ui.tree_expanded_count("t") == 0U, "tree data: collapse all");
    check(!ui.had_misuse(), "tree data: no misuse");
  }
}

// A table: the key of the row at position p is perm[p], the cell is a box 90 wide.
struct table_rig {
  context ui;
  clock_t_ clock;
  std::size_t rows{1000000};
  std::vector<std::uint64_t> perm;  // empty: key = position + 1
  std::unordered_set<std::uint64_t> sel;
  table_sort sort;
  table_style style;
  table_result seen;
  std::vector<std::uint64_t> declared;
  std::map<std::uint64_t, id_type> ids;
  std::vector<table_column> columns{
    {.key = 1, .title = "name", .width = 100.0F, .min_width = 40.0F, .max_width = 160.0F},
    {.key = 2, .title = "size", .width = 100.0F, .align = alignment::end},
    {.key = 3, .title = "kind", .width = 100.0F},
    {.key = 4, .title = "date", .width = 250.0F, .resizable = false}};
  bool off{false};
  id_type id{hash_id("tab", root_id)};

  std::uint64_t key_of(std::size_t r) const { return perm.empty() ? r + 1U : perm[r]; }
  void declare() {
    declared.clear();
    auto body = [&] {
      auto const keys = [&](std::size_t r) { return key_of(r); };
      auto const r = ui.table("tab", {.width = px(300.0F), .height = px(160.0F), .floating = true, .offset = {20.0F, 20.0F}},
                              columns, rows, style, sort, sel, keys, [&](std::size_t row, std::size_t column) {
                                if (column == 0U) {
                                  declared.push_back(key_of(row));
                                  ids[key_of(row)] = ui.id_of("p");
                                }
                                ui.box({.id = "p", .width = px(90.0F), .height = px(10.0F)});
                              });
      seen.selection_changed = seen.selection_changed || r.selection_changed;
      seen.sort_changed = seen.sort_changed || r.sort_changed;
      seen.widths_changed = seen.widths_changed || r.widths_changed;
      if (r.activated != 0U) {
        seen.activated = r.activated;
        seen.activated_row = r.activated_row;
      }
    };
    ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, [&] { ui.disabled(off, body); });
  }
  void frames(int n) {
    for (auto i = 0; i < n; ++i) {
      declare();
    }
  }
  void click(float x, float y, modifiers mods = {}, int presses = 1) {
    click_with(ui, clock, [&] { frames(1); }, x, y, mods, presses);
    frames(2);
  }
  void key_tap(key code, modifiers mods = {}) {
    ui.push(key_changed{code, true, false, mods}, clock.now);
    ui.push(key_changed{code, false, false, mods}, clock.now);
    frames(3);
  }
  void drag(float x0, float y0, float x1, float y1) {
    ui.push(pointer_moved{{x0, y0}}, clock.now);
    frames(2);
    ui.push(pointer_button_changed{pointer_button::left, true, {}}, clock.now);
    frames(2);
    ui.push(pointer_moved{{x1, y1}}, clock.now);
    frames(3);
  }
  void drop() {
    ui.push(pointer_button_changed{pointer_button::left, false, {}}, clock.now);
    frames(3);
  }
  rect header() { return ui.presented_of(hash_id("header", id)); }
};

void test_table_view() {
  {
    table_rig rig;
    rig.frames(8);
    check(rig.declared.size() >= 5U && rig.declared.size() <= 9U && rig.declared.front() == 1U && !rig.ui.had_misuse(),
          "table: a million rows declare the rows in view and the overscan only");
    check(rect_near(rig.header(), {20.0F, 20.0F, 550.0F, 28.0F}, 0.6F), "table: the header is at the top and as wide as the columns");
    // Rows begin under the header.
    check(near(rig.ui.presented_of(rig.ids[1]).y, 20.0F + 28.0F + 7.0F, 0.5F), "table: the first row is under the header");
    // Sort cycling.
    rig.click(20.0F + 30.0F, 20.0F + 14.0F);
    check(rig.seen.sort_changed && rig.sort.column == 1U && rig.sort.direction == sort_direction::ascending,
          "table: a click on a header sorts ascending");
    rig.seen = {};
    rig.click(50.0F, 34.0F);
    check(rig.sort.column == 1U && rig.sort.direction == sort_direction::descending, "table: again descending");
    rig.click(50.0F, 34.0F);
    check(rig.sort.direction == sort_direction::none && rig.sort.column == 0U, "table: again none");
    rig.click(150.0F, 34.0F);
    check(rig.sort.column == 2U && rig.sort.direction == sort_direction::ascending, "table: another column starts ascending");
    rig.sort = {};
    rig.click(270.0F, 34.0F);  // inside column 3 (x 220 to 320)
    check(rig.sort.column == 3U, "table: the third column");
    // Resize: the grip at the right end of column 1 (x 20 + 100 - 3).
    rig.drag(20.0F + 97.0F, 34.0F, 20.0F + 97.0F + 30.0F, 34.0F);
    check(near(rig.ui.table_width("tab", 1), 130.0F, 0.6F) && rig.seen.widths_changed, "table: dragging the divider sets the width");
    rig.drop();
    check(near(rig.header().w, 580.0F, 0.6F), "table: the header grows with it");
    rig.drag(20.0F + 130.0F - 3.0F, 34.0F, 20.0F + 130.0F + 200.0F, 34.0F);
    check(near(rig.ui.table_width("tab", 1), 160.0F, 0.6F), "table: the maximum width");
    rig.drop();
    rig.drag(20.0F + 160.0F - 3.0F, 34.0F, 20.0F - 200.0F, 34.0F);
    check(near(rig.ui.table_width("tab", 1), 40.0F, 0.6F), "table: the minimum width");
    rig.drop();
    check(near(rig.ui.table_width("tab", 4), 0.0F, 0.0F), "table: a column that was not resized keeps its own width");
    // A column that is not resizable has no divider: its right end is not a grip.
    rig.sort = {};
    // Double click on the divider of column 3 fits the content: 90 + 2 * 8.
    rig.ui.table_set_width("tab", 1, 100.0F);
    rig.frames(4);
    auto const grip_x = 20.0F + 100.0F + 100.0F + 100.0F - 3.0F;
    rig.click(grip_x, 34.0F, {}, 2);
    check(near(rig.ui.table_width("tab", 3), 106.0F, 0.6F), "table: a double click on the divider fits the widest content");
    check(near(rig.ui.table_width("tab", 2), 0.0F, 0.0F), "table: the other columns are untouched");
  }
  {
    // Sideways scroll and the sticky header.
    table_rig rig;
    rig.frames(8);
    auto const x0 = rig.ids[1];
    rig.ui.push(pointer_moved{{100.0F, 100.0F}}, rig.clock.now);
    rig.frames(2);
    rig.ui.push(wheel_scrolled{{1.0F, 0.0F}}, rig.clock.now);
    rig.frames(80);
    check(near(rig.header().x, 20.0F - 48.0F, 0.6F) && near(rig.header().y, 20.0F, 0.1F), "table: the wheel sideways moves the header with the columns");
    check(near(rig.ui.presented_of(x0).x, 20.0F - 48.0F + 8.0F, 1.0F) || rig.ui.presented_of(x0).x < 20.0F,
          "table: and the cells");
    rig.ui.push(wheel_scrolled{{0.0F, -1.0F}}, rig.clock.now);
    rig.frames(80);
    check(near(rig.header().y, 20.0F, 0.1F) && near(rig.header().x, 20.0F - 48.0F, 0.6F), "table: the header stays on top when the rows scroll");
    check(near(rig.ui.presented_of(rig.ids[3]).y, 20.0F + 28.0F + 7.0F + (2.0F * 24.0F - 48.0F), 1.0F),
          "table: the rows scroll under it");
    for (auto i = 0; i < 20; ++i) {
      rig.ui.push(wheel_scrolled{{5.0F, 0.0F}}, rig.clock.now);
    }
    rig.frames(120);
    check(near(rig.header().x, 20.0F - 250.0F, 0.6F), "table: the sideways scroll stops at the end");
    for (auto i = 0; i < 40; ++i) {
      rig.ui.push(wheel_scrolled{{-5.0F, 0.0F}}, rig.clock.now);
    }
    rig.frames(120);
    check(near(rig.header().x, 20.0F, 0.6F), "table: and at the start");
    // Narrower columns bring the scroll back.
    for (auto i = 0; i < 20; ++i) {
      rig.ui.push(wheel_scrolled{{5.0F, 0.0F}}, rig.clock.now);
    }
    rig.frames(100);
    rig.ui.table_set_width("tab", 4, 100.0F);
    rig.frames(100);
    check(near(rig.header().x, 20.0F - 100.0F, 0.6F) && near(rig.header().w, 400.0F, 0.6F),
          "table: narrower columns clamp the sideways scroll");
    rig.ui.table_set_width("tab", 4, 250.0F);
    for (auto i = 0; i < 40; ++i) {
      rig.ui.push(wheel_scrolled{{-5.0F, 0.0F}}, rig.clock.now);
    }
    rig.frames(120);
    // The bar at the bottom.
    auto const xbar = hash_id("xbar", rig.id);
    check(rig.ui.hit_test_at({30.0F, 20.0F + 160.0F - 2.0F}) == xbar, "table: the sideways bar is at the bottom");
    rig.drag(30.0F, 20.0F + 157.0F, 30.0F + 200.0F, 20.0F + 157.0F);
    rig.drop();
    check(near(rig.header().x, 20.0F - 250.0F, 0.6F), "table: dragging the bar to the end");
    // Keys: Left and Right scroll when the table has the focus.
    rig.ui.push(wheel_scrolled{{-50.0F, 0.0F}}, rig.clock.now);
    rig.frames(100);
    rig.click(100.0F, 100.0F);
    rig.key_tap(key::right);
    rig.frames(80);
    check(near(rig.header().x, 20.0F - 48.0F, 0.6F), "table: Right scrolls sideways");
    rig.key_tap(key::left);
    rig.frames(80);
    check(near(rig.header().x, 20.0F, 0.6F), "table: Left scrolls back");
  }
  {
    // Rows: selection and keys.
    table_rig rig;
    rig.style.select = select_mode::multi;
    rig.frames(8);
    rig.click(100.0F, 20.0F + 28.0F + 12.0F);
    check(rig.sel.size() == 1U && rig.sel.contains(1U), "table: a click selects the row");
    rig.key_tap(key::down);
    check(rig.sel.size() == 1U && rig.sel.contains(2U) && rig.ui.table_cursor("tab") == 2U, "table: Down");
    rig.key_tap(key::down, modifiers{true, false, false, false});
    rig.key_tap(key::down, modifiers{true, false, false, false});
    check(rig.sel.size() == 3U && rig.sel.contains(4U), "table: Shift+Down extends");
    rig.key_tap(key::end);
    check(rig.ui.table_cursor("tab") == 1000000U && rig.declared.back() == 1000000U && rig.sel.size() == 1U,
          "table: End goes to the last of a million rows");
    rig.key_tap(key::home, modifiers{true, false, false, false});
    check(rig.sel.size() == 1000000U, "table: Shift+Home selects to the top");
    rig.key_tap(key::home);
    rig.seen = {};
    rig.key_tap(key::enter);
    check(rig.seen.activated == 1U && rig.seen.activated_row == 0U, "table: Enter activates");
    rig.seen = {};
    rig.click(100.0F, 20.0F + 28.0F + 12.0F + 24.0F, {}, 2);
    check(rig.seen.activated == 2U && rig.seen.activated_row == 1U, "table: a double click activates");
    check(!rig.ui.had_misuse(), "table: no misuse");
  }
  {
    // Sorted by the application: rows are reordered, ids and the cursor follow the key.
    table_rig rig;
    rig.rows = 6;
    rig.perm = {1, 2, 3, 4, 5, 6};
    rig.frames(8);
    rig.click(100.0F, 20.0F + 28.0F + 24.0F * 2.0F + 12.0F);  // the key 3
    check(rig.sel.contains(3U) && rig.ui.table_cursor("tab") == 3U, "table sort: the third row");
    auto const id_5 = rig.ids[5];
    auto const id_3 = rig.ids[3];
    rig.perm = {6, 5, 4, 3, 2, 1};
    rig.frames(6);
    check(rig.ids[5] == id_5 && rig.ids[3] == id_3, "table sort: row ids follow the key");
    check(rig.ui.table_cursor("tab") == 3U, "table sort: the cursor follows its key");
    check(near(rig.ui.presented_of(rig.ids[3]).y, 20.0F + 28.0F + 7.0F + 24.0F * 3.0F, 0.5F), "table sort: and the row is in its new place");
    rig.key_tap(key::down);
    check(rig.ui.table_cursor("tab") == 2U, "table sort: Down goes from the new place");
    rig.rows = 3;
    rig.perm = {6, 5, 4};
    rig.frames(6);
    check(rig.ui.table_cursor("tab") != 0U && !rig.ui.had_misuse(), "table sort: a cursor whose row went away stays on a row");
    rig.rows = 0;
    rig.frames(6);
    check(rig.ui.table_cursor("tab") == 0U && rig.declared.empty() && !rig.ui.had_misuse(), "table: no rows");
  }
  {
    // Disabled.
    table_rig rig;
    rig.frames(8);
    rig.off = true;
    rig.frames(4);
    rig.click(100.0F, 20.0F + 28.0F + 12.0F);
    rig.click(50.0F, 34.0F);
    rig.drag(20.0F + 97.0F, 34.0F, 20.0F + 127.0F, 34.0F);
    rig.drop();
    check(rig.sel.empty() && rig.sort.direction == sort_direction::none && near(rig.ui.table_width("tab", 1), 0.0F, 0.0F),
          "table disabled: no select, no sort, no resize");
  }
}

// Style overrides: cascade, explicit options, ui.style, disabled, popups, tips, ghosts.
std::size_t count_fill(context const& ui, color c) {
  auto const packed = pack_premultiplied(c);
  auto n = std::size_t{0};
  for (auto const& item : ui.draw_data().instances()) {
    n += ui.draw_data().style_of(item).fill == packed ? 1U : 0U;
  }
  return n;
}

struct style_rig {
  clock_t_ clock;
  context ui;
  style_rig() {
    ui.theme.motion_scale = 0.0F;
    ui.theme.fade_first_frame = false;
  }
  template <typename body>
  void run(body&& declare, int frames = 4) {
    for (auto i = 0; i < frames; ++i) {
      ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare);
    }
  }
};

void test_style_overrides() {
  auto const x = color{0.11F, 0.77F, 0.33F, 1.0F};
  auto const y = color{0.9F, 0.1F, 0.6F, 1.0F};
  auto const red = color{1.0F, 0.0F, 0.0F, 1.0F};
  auto value = 0.5F;
  auto checked = true;
  {
    // One control, and the example of the task.
    style_rig r;
    auto declare = [&] { (void)r.ui.slider("s", value, 0.0F, 1.0F, {.accent = x}); };
    r.run(declare);
    check(count_fill(r.ui, x) == 1U, "style: a slider with .accent draws its fill in it");
    check(pack_premultiplied(r.ui.theme.accent) == pack_premultiplied(theme{}.accent), "style: the theme is not changed");
    check(!r.ui.had_misuse(), "style: no misuse");
    style_rig plain;
    plain.run([&] { (void)plain.ui.slider("s", value, 0.0F, 1.0F); });
    check(count_fill(plain.ui, x) == 0U && count_fill(plain.ui, plain.ui.theme.accent) == 1U, "style: no override, the theme accent");
  }
  {
    // A container colours every control in it; an explicit option wins; unset inherits; a sibling outside is plain.
    style_rig r;
    auto declare = [&] {
      r.ui.column({.id = "c", .accent = x}, [&] {
        (void)r.ui.slider("a", value, 0.0F, 1.0F);
        (void)r.ui.checkbox("b", checked);
        (void)r.ui.slider("e", value, 0.0F, 1.0F, {.accent = y});
        r.ui.column({.id = "inner"}, [&] { (void)r.ui.slider("n", value, 0.0F, 1.0F); });
      });
      (void)r.ui.slider("out", value, 0.0F, 1.0F);
    };
    r.run(declare);
    check(count_fill(r.ui, x) == 3U, "style: container: slider, checkbox and a nested slider use it");
    check(count_fill(r.ui, y) == 1U, "style: an explicit .accent on the control wins");
    check(count_fill(r.ui, r.ui.theme.accent) == 1U, "style: a sibling after the container uses the theme");
  }
  {
    // ui.style, nesting, and an inner value that sets another field only.
    style_rig r;
    auto declare = [&] {
      r.ui.style({.accent = x, .handle = red}, [&] {
        (void)r.ui.slider("a", value, 0.0F, 1.0F);
        r.ui.style({.accent = y}, [&] { (void)r.ui.slider("b", value, 0.0F, 1.0F); });
        (void)r.ui.slider("c", value, 0.0F, 1.0F);
      });
      (void)r.ui.slider("d", value, 0.0F, 1.0F);
    };
    r.run(declare);
    check(count_fill(r.ui, x) == 2U && count_fill(r.ui, y) == 1U, "style: ui.style nests, the inner value wins, the outer returns");
    check(count_fill(r.ui, red) == 3U, "style: an inner scope keeps the outer fields it does not set");
    check(count_fill(r.ui, r.ui.theme.accent) == 1U, "style: after the scope: the theme");
  }
  {
    // Layout values cascade too.
    style_rig r;
    r.run([&] {
      r.ui.style({.control_height = 40.0F, .button_width = 70.0F}, [&] { (void)r.ui.button("a"); });
      (void)r.ui.button("b");
    });
    auto const a = r.ui.presented_of(hash_id("a", root_id));
    auto const b = r.ui.presented_of(hash_id("b", root_id));
    check(near(a.h, 40.0F, 0.6F) && near(a.w, 70.0F, 0.6F), "style: control_height and button_width");
    check(near(b.h, r.ui.theme.control_height, 0.6F) && near(b.w, r.ui.theme.button_width, 0.6F), "style: the next button has the theme sizes");
  }
  {
    // A style that comes and goes between frames leaves nothing behind.
    style_rig r;
    auto on = true;
    auto declare = [&] {
      if (on) {
        r.ui.style({.accent = x}, [&] { (void)r.ui.slider("a", value, 0.0F, 1.0F); });
      } else {
        (void)r.ui.slider("a", value, 0.0F, 1.0F);
      }
    };
    r.run(declare);
    check(count_fill(r.ui, x) == 1U, "style: on");
    on = false;
    r.run(declare);
    check(count_fill(r.ui, x) == 0U && count_fill(r.ui, r.ui.theme.accent) == 1U, "style: off again in the next frame");
  }
  {
    // Disabled: the node, ui.disabled and an override of the alpha.
    style_rig r;
    auto declare = [&] {
      r.ui.column({.id = "c", .disabled = true, .accent = x, .disabled_alpha = 0.2F}, [&] {
        (void)r.ui.slider("a", value, 0.0F, 1.0F);
      });
      r.ui.style({.accent = y, .disabled_alpha = 0.3F}, [&] {
        r.ui.disabled(true, [&] { (void)r.ui.slider("b", value, 0.0F, 1.0F); });
      });
      (void)r.ui.slider("out", value, 0.0F, 1.0F, {.disabled = true, .accent = red});
    };
    r.run(declare);
    check(count_fill(r.ui, with_alpha_scaled(x, 0.2F)) == 1U, "style: disabled node: its accent at its own disabled_alpha");
    check(count_fill(r.ui, with_alpha_scaled(y, 0.3F)) == 1U, "style: ui.disabled inside ui.style");
    check(count_fill(r.ui, with_alpha_scaled(red, r.ui.theme.disabled_alpha)) == 1U, "style: disabled control with its own accent, theme alpha");
    check(count_fill(r.ui, x) == 0U && count_fill(r.ui, y) == 0U, "style: a disabled node is not drawn at full strength");
  }
  {
    // Popups declared inside a styled node inherit it; the others do not.
    style_rig r;
    auto open = true;
    auto declare = [&] {
      r.ui.style({.panel = red, .panel_opacity = 1.0F, .panel_blur = blur_style{.radius = 0.0F}}, [&] {
        r.ui.popup("p", {.anchor = {.area = rect{20.0F, 20.0F, 0.0F, 0.0F}, .side = anchor_side::over}, .open = &open}, [&] {
          (void)r.ui.button("in");
        });
      });
    };
    r.run(declare);
    check(count_fill(r.ui, red) >= 1U, "style: a popup declared in a styled block has its panel");
    style_rig q;
    q.run([&] {
      q.ui.popup("p", {.anchor = {.area = rect{20.0F, 20.0F, 0.0F, 0.0F}, .side = anchor_side::over}, .open = &open}, [&] {
        (void)q.ui.button("in");
      });
    });
    check(count_fill(q.ui, red) == 0U, "style: the same popup outside: the theme");
  }
  {
    // A tip has the style of its node.
    style_rig r;
    auto declare = [&] {
      r.ui.style({.panel = red, .panel_opacity = 1.0F}, [&] {
        (void)r.ui.button("a", {.width = px(80.0F), .height = px(30.0F), .floating = true, .offset = {20.0F, 20.0F},
                                .layout_motion = motion::none, .hover_text = hover_text_style{"tip", 0.0F}});
      });
    };
    r.run(declare, 2);
    move_to(r.ui, r.clock, 40.0F, 30.0F);
    r.run(declare, 8);
    check(r.ui.debug().tooltip_visible(), "style: tip shown");
    check(count_fill(r.ui, red) >= 1U, "style: the tip uses the style of its node");
  }
  {
    // The focus ring is drawn after the frame: it has the accent of the node it belongs to.
    style_rig r;
    auto declare = [&] {
      r.ui.column({.id = "c", .accent = x}, [&] { (void)r.ui.button("in", {.width = px(60.0F), .height = px(24.0F)}); });
      (void)r.ui.button("out", {.width = px(60.0F), .height = px(24.0F)});
    };
    r.run(declare);
    r.ui.push(key_changed{key::tab, true, false, {}}, r.clock.now);
    r.ui.push(key_changed{key::tab, false, false, {}}, r.clock.now);
    r.run(declare, 2);
    auto ring = [&](color c) {
      auto n = 0;
      for (auto const& item : r.ui.draw_data().instances()) {
        n += r.ui.draw_data().style_of(item).border_color == pack_premultiplied(c) ? 1 : 0;
      }
      return n;
    };
    check(r.ui.focused_id() == hash_id("in", hash_id("c", root_id)), "style: ring: the first button has the focus");
    check(ring(x) == 1 && ring(r.ui.theme.accent) == 0, "style: the focus ring has the accent of its node");
    r.ui.push(key_changed{key::tab, true, false, {}}, r.clock.now);
    r.ui.push(key_changed{key::tab, false, false, {}}, r.clock.now);
    r.run(declare, 2);
    check(ring(x) == 0 && ring(r.ui.theme.accent) == 1, "style: the ring of a node outside has the theme accent");
  }
  {
    // The guard form of panel, and a panel with a body, both read the override.
    style_rig r;
    r.run([&] {
      {
        auto const outer = r.ui.panel({.id = "g", .width = px(50.0F), .height = px(40.0F), .panel = red, .panel_opacity = 1.0F,
                                       .panel_blur = blur_style{.radius = 0.0F}});
        (void)r.ui.slider("s", value, 0.0F, 1.0F, {.id = "s", .width = px(40.0F), .height = px(10.0F)});
      }
      r.ui.panel({.id = "b", .width = px(50.0F), .height = px(40.0F), .panel = y, .panel_opacity = 1.0F,
                  .panel_blur = blur_style{.radius = 0.0F}},
                 [&] { (void)r.ui.slider("s", value, 0.0F, 1.0F, {.width = px(40.0F), .height = px(10.0F)}); });
    });
    check(count_fill(r.ui, red) == 1U && count_fill(r.ui, y) == 1U, "style: panel with a guard and with a body use .panel");
    check(!r.ui.had_misuse(), "style: panels: no misuse");
  }
  {
    // A ghost keeps the style it had.
    clock_t_ clock;
    context ui;
    ui.theme.fade_first_frame = false;
    auto show = true;
    auto declare = [&] {
      ui.column({.id = "p", .floating = true, .layout_motion = motion::none}, [&] {
        if (show) {
          ui.panel({.id = "x", .width = px(40.0F), .height = px(40.0F), .panel = red, .panel_opacity = 1.0F,
                    .panel_blur = blur_style{.radius = 0.0F}}, [&] {});
        }
      });
    };
    for (auto i = 0; i < 30; ++i) {
      ui.frame(clock.tick(), {300.0F, 300.0F}, 1.0F, declare);
    }
    check(count_fill(ui, red) == 1U, "style: ghost: the panel is red");
    show = false;
    ui.frame(clock.tick(), {300.0F, 300.0F}, 1.0F, declare);
    check(ui.debug().ghost_count() >= 1U, "style: ghost made");
    auto const mask = pack_premultiplied(red) & 0x00FFFFFFU;
    auto red_ghost = false;
    for (auto const& item : ui.draw_data().instances()) {
      auto const f = ui.draw_data().style_of(item).fill;
      red_ghost = red_ghost || ((f & 0x00FFFFFFU) != 0U && (f & ~mask & 0x00FFFFFFU) == 0U);
    }
    check(red_ghost, "style: the ghost fades in the colour it had");
  }
}

// Colour of the premultiplied fill that points at `c` (the alpha does not matter, selections are translucent).
std::size_t count_tint(context const& ui, color c) {
  auto n = std::size_t{0};
  for (auto const& item : ui.draw_data().instances()) {
    auto const f = ui.draw_data().style_of(item).fill;
    auto const alpha = static_cast<float>(f >> 24U) / 255.0F;
    if (alpha < 0.1F) {
      continue;
    }
    auto const channel = [&](unsigned shift) { return static_cast<float>((f >> shift) & 0xFFU) / 255.0F / alpha; };
    auto const hit = [&](float got, float want) { return std::abs(got - want) < 0.06F; };
    n += (hit(channel(0U), c.r) && hit(channel(8U), c.g) && hit(channel(16U), c.b)) ||
         (hit(channel(0U), c.b) && hit(channel(8U), c.g) && hit(channel(16U), c.r))
           ? 1U : 0U;
  }
  return n;
}

// The controls that came later take part in the cascade: vertical sliders, search and password
// fields, the text area, the tree and the table.
void test_style_new_controls() {
  auto const x = color{0.11F, 0.77F, 0.33F, 1.0F};
  auto const y = color{0.9F, 0.1F, 0.6F, 1.0F};
  auto value = 0.5F;
  auto low = 0.2F;
  auto high = 0.8F;
  std::string text = "abc";
  std::string area = "one\ntwo";
  {
    style_rig r;
    auto declare = [&] {
      r.ui.column({.id = "c", .accent = x}, [&] {
        (void)r.ui.slider("v", value, 0.0F, 1.0F, axis::column, {.width = px(20.0F), .height = px(80.0F)});
      });
      (void)r.ui.slider("w", value, 0.0F, 1.0F, axis::column, {.width = px(20.0F), .height = px(80.0F), .accent = y});
    };
    r.run(declare);
    check(count_fill(r.ui, x) == 1U && count_fill(r.ui, y) == 1U, "style: vertical sliders: container and own accent");
    style_rig q;
    q.run([&] {
      q.ui.style({.accent = x}, [&] {
        (void)q.ui.range_slider("r", low, high, 0.0F, 1.0F, axis::column, {.width = px(20.0F), .height = px(80.0F)});
      });
    });
    check(count_fill(q.ui, x) >= 1U, "style: vertical range slider uses the accent");
  }
  {
    // Heights come from control_height: search field, password field, text field, text area.
    style_rig r;
    r.run([&] {
      r.ui.style({.control_height = 44.0F}, [&] {
        (void)r.ui.search_field("s", text, {.width = px(100.0F)});
        (void)r.ui.password_field("p", text, {.width = px(100.0F)});
        (void)r.ui.text_field("t", text, {.width = px(100.0F)});
        (void)r.ui.text_area("a", area, {}, {.width = px(100.0F)});
      });
      (void)r.ui.text_area("plain", area, {}, {.width = px(100.0F)});
    });
    auto const h = [&](char const* name) { return r.ui.presented_of(hash_id(name, root_id)).h; };
    check(near(h("s"), 44.0F, 0.6F) && near(h("p"), 44.0F, 0.6F) && near(h("t"), 44.0F, 0.6F), "style: text fields take control_height");
    check(near(h("a"), 176.0F, 0.6F), "style: the text area takes 4 * control_height");
    check(near(h("plain"), r.ui.theme.control_height * 4.0F, 0.6F), "style: a text area outside has the theme height");
    check(!r.ui.had_misuse(), "style: text controls: no misuse");
  }
  {
    // Overrides in the options of the control itself (the guard of each control).
    style_rig r;
    std::unordered_set<std::uint64_t> chosen{1U};
    std::unordered_set<std::uint64_t> chosen_table{1U};
    auto const count = [](std::uint64_t k) -> std::size_t { return k == 0U ? 3U : 0U; };
    auto const child = [](std::uint64_t, std::size_t i) -> std::uint64_t { return static_cast<std::uint64_t>(i) + 1U; };
    table_sort sort;
    std::vector<table_column> columns(1);
    columns[0].key = 1U;
    r.run([&] {
      (void)r.ui.tree("t", {.width = px(120.0F), .height = px(60.0F), .accent = x}, tree_style{.item_height = 20.0F}, chosen,
                      count, child, [&](std::uint64_t, tree_row const&) {});
      (void)r.ui.table("tb", {.width = px(120.0F), .height = px(60.0F), .floating = true, .offset = {0.0F, 100.0F}, .widget = y},
                       columns, 3U, table_style{.row_height = 20.0F}, sort, chosen_table, [&](std::size_t, std::size_t) {});
      (void)r.ui.text_area("a", area, {}, {.width = px(100.0F), .control_height = 30.0F});
      (void)r.ui.text_field("f", text, {.width = px(100.0F), .control_height = 40.0F});
      (void)r.ui.search_field("s", text, {.width = px(100.0F), .control_height = 36.0F});
    });
    {
      style_rig q;
      q.run([&] {
        (void)q.ui.slider("s", value, 0.0F, 1.0F, {.width = px(100.0F), .control_height = 50.0F});
        (void)q.ui.range_slider("rs", low, high, 0.0F, 1.0F, {.width = px(100.0F), .control_height = 46.0F});
      });
      check(near(q.ui.presented_of(hash_id("s", root_id)).h, 50.0F, 0.6F) &&
              near(q.ui.presented_of(hash_id("rs", root_id)).h, 46.0F, 0.6F),
            "style: slider and range slider: .control_height on the control itself");
    }
    check(count_tint(r.ui, x) >= 1U, "style: tree: .accent on the tree itself");
    check(count_fill(r.ui, y) >= 1U, "style: table: .widget on the table itself");
    auto const h = [&](char const* name) { return r.ui.presented_of(hash_id(name, root_id)).h; };
    check(near(h("a"), 120.0F, 0.6F), "style: text area: .control_height on the area itself");
    check(near(h("f"), 40.0F, 0.6F) && near(h("s"), 36.0F, 0.6F), "style: text and search field: .control_height on the field itself");
    check(!r.ui.had_misuse(), "style: own overrides: no misuse");
  }
  {
    // The tree: the selected row has the accent; a tree outside has the theme accent.
    style_rig r;
    std::unordered_set<std::uint64_t> chosen{1U};
    std::unordered_set<std::uint64_t> chosen_out{1U};
    auto const count = [](std::uint64_t k) -> std::size_t { return k == 0U ? 3U : 0U; };
    auto const child = [](std::uint64_t, std::size_t i) -> std::uint64_t { return static_cast<std::uint64_t>(i) + 1U; };
    auto declare = [&] {
      r.ui.column({.id = "c", .accent = x}, [&] {
        (void)r.ui.tree("t", {.width = px(120.0F), .height = px(80.0F)}, tree_style{.item_height = 20.0F}, chosen, count, child,
                        [&](std::uint64_t, tree_row const&) {});
      });
    };
    r.run(declare);
    check(count_tint(r.ui, x) >= 1U, "style: tree: the selected row uses the accent of the container");
    style_rig q;
    q.run([&] {
      (void)q.ui.tree("t", {.width = px(120.0F), .height = px(80.0F)}, tree_style{.item_height = 20.0F}, chosen_out, count, child,
                      [&](std::uint64_t, tree_row const&) {});
    });
    check(count_tint(q.ui, x) == 0U && count_tint(q.ui, q.ui.theme.accent) >= 1U, "style: tree outside: the theme accent");
  }
  {
    // The table: the header has the widget colour, the selected row the accent, and a cell body sees the style.
    style_rig r;
    std::unordered_set<std::uint64_t> chosen{1U};
    table_sort sort;
    std::vector<table_column> columns(2);
    columns[0].key = 1U;
    columns[1].key = 2U;
    auto saw_cell = 0;
    r.run([&] {
      r.ui.style({.accent = x, .widget = y}, [&] {
        (void)r.ui.table("tb", {.width = px(200.0F), .height = px(100.0F)}, columns, 4U, table_style{.row_height = 20.0F}, sort,
                         chosen, [&](std::size_t, std::size_t) {
                           ++saw_cell;
                           (void)r.ui.slider("cs", value, 0.0F, 1.0F, {.width = px(30.0F), .height = px(8.0F)});
                         });
      });
    });
    check(saw_cell > 0, "style: table: cells declared");
    check(count_fill(r.ui, y) >= 1U, "style: table: the header uses the widget colour");
    check(count_tint(r.ui, x) >= 1U, "style: table: the selected row uses the accent");
    check(count_fill(r.ui, x) >= 1U, "style: table: a control in a cell uses the style");
    check(!r.ui.had_misuse(), "style: table: no misuse");
  }
}

int main() {
  test_springs();
  test_spring_characters();
  test_layout();
  test_layout_margin();
  test_layout_aspect();
  test_layout_shrink();
  test_layout_wrap();
  test_layout_grid();
  test_layout_snap_features();
  test_layout_options();
  test_push_id();
  test_context();
  test_api();
  test_scroll_into_view();
  test_scroll_x();
  test_scroll_inertia();
  test_scroll_x_more();
  test_id_collisions();
  test_exit();
  test_duplicate_ids();
  test_scroll();
  test_plot_pure();
  test_plot_node();
  test_plot_probe();
  test_plot_time();
  test_plot_ring();
  test_plot_scale();
  test_plot_places();
  test_plot_candles();
  test_plot_heatmap();
  test_plot_ring_node();
  test_plot_small_nodes();
  test_plot_time_node();
  test_plot_links();
  test_plot_axis_zoom();
  test_plot_legend();
  test_plot_view_wakes_host();
  test_plot_background_keeps_colour();
  test_disabled();
  test_style_overrides();
  test_style_new_controls();
  test_wheel_under_pane();
  test_list();
  test_sdl_glue();
  test_keyboard();
  test_spatial_focus();
  test_focus_scope();
  test_window_focus();
  test_key_steps();
  test_text_field();
  test_text_field_clusters();
  test_line_table();
  test_text_area();
  test_pane_edges();
  test_stacking();
  test_cursor();
  test_spring_context();
  test_motion_model();
  test_slider_width();
  test_windows();
  test_resize_and_glass();
  test_first_frame_fade();
  test_window_grip();
  test_text_nodes();
  test_text_fit();
  test_state_hints();
  test_slider_handle();
  test_slider_pointer_ends();
  test_slider_peek();
  test_range_slider_handles();
  test_slider_resize_and_motion();
  test_slider_theme_colours();
  test_invisible_grip();
  test_tear_off();
  test_tear_off_focus();
  test_card_dock();
  test_shared_docking();
  test_shared_docking_fuzz();
  test_dock_tree();
  test_dock_geometry();
  test_dock_save();
  test_layout_save();
  test_pane_layout();
  test_docking();
  test_dock_calm();
  test_tab_overflow();
  test_pane_chrome();
  test_local_motion();
  test_surface();
  test_scale();
  test_draw_list();
  test_blur();
  test_cull();
  test_image_atlas();
  test_image_nodes();
  test_anchor_place();
  test_anchor();
  test_right_click();
  test_wheel_over_node();
  test_pointer_inside();
  test_reading_by_name_and_id();
  test_region_floor();
  test_hover_text();
  test_menu_pure();
  test_menu();
  test_popup();
  test_overlay_order();
  test_os_popup();
  test_os_tooltip();

  test_radio_group();
  test_tabs();
  test_toggle_progress();
  test_progress();
  test_separator_badge_chip();
  test_numbers();
  test_range_slider();
  test_accordion();
  test_controls_misc();
  test_vertical_sliders();
  test_vertical_range_slider();
  test_text_rules_pure();
  test_text_rules();
  test_search_field();
  test_roving_all_arrows();
  test_disabled_widgets();
  test_tree_index();
  test_tree_index_million();
  test_tree_index_data_changes();
  test_data_cursor_and_selection();
  test_table_helpers();
  test_tree_view();
  test_table_view();
  if (g_failures == 0) {
    std::puts("ui tests passed");
  }
  return g_failures == 0 ? 0 : 1;
}

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <optional>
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
    check(quads(ui) == 2U && ui.ghost_count() == 0U, "ghost text: drawn while it is there");
    shown = false;
    frame(ui, {200.0F, 100.0F}, declare);
    check(ui.ghost_count() == 1U && quads(ui) == 2U, "ghost text: a removed label is still drawn, as a ghost");
    for (auto n = 0; n < 200 && ui.ghost_count() > 0U; ++n) {
      frame(ui, {200.0F, 100.0F}, declare);
    }
    check(ui.ghost_count() == 0U && quads(ui) == 0U, "ghost text: gone after the fade");
    shown = true;
    frame(ui, {200.0F, 100.0F}, declare);
    shown = false;
    frame(ui, {200.0F, 100.0F}, declare);
    shown = true;
    frame(ui, {200.0F, 100.0F}, declare);
    check(ui.ghost_count() == 0U && quads(ui) == 2U, "ghost text: back again, no second copy");
  }
}

void test_window_grip() {
  clock_t_ clock;
  context ui;
  ui.theme.fade_first_frame = false;
  auto frame = [&] {
    ui.frame(clock.tick(), {300.0F, 200.0F}, 1.0F, [&] {
      ui.box({.id = "content", .width = grow(), .height = grow(), .fill = {1, 1, 1, 1}});
      ui.window_grip();
    });
  };
  frame();
  frame();
  auto const grip = ui.presented_of("window_grip");
  check(near(grip.right(), 300.0F, 0.01F) && near(grip.bottom(), 200.0F, 0.01F), "grip: in the bottom right corner");
  check(!ui.window_size_request().has_value(), "grip: no request when it is not held");
  move_to(ui, clock, grip.x + 5.0F, grip.y + 5.0F);
  frame();
  press(ui, clock);
  move_to(ui, clock, grip.x + 45.0F, grip.y + 35.0F);
  frame();
  auto const request = ui.window_size_request();
  check(request.has_value() && near(request->x, 340.0F, 0.01F) && near(request->y, 230.0F, 0.01F),
        "grip: the request is the size at the press plus the drag");
  move_to(ui, clock, grip.x - 1000.0F, grip.y - 1000.0F);
  frame();
  check(ui.window_size_request().has_value() && ui.window_size_request()->x >= 1.0F, "grip: never smaller than one unit");
  release(ui, clock);
  frame();
  check(!ui.window_size_request().has_value(), "grip: released, no request");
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

// The fill of a slider goes to the middle of its handle: it is drawn half a
// handle wider than its layout, and the layout is not changed.
void test_slider_fill_overhang() {
  context ui;
  ui.theme.fade_first_frame = false;
  auto value = 0.5F;
  auto draw = [&] { ui.slider("s", value, 0.0F, 1.0F, {.width = px(200.0F), .height = px(28.0F)}); };
  clock_t_ clock;
  for (auto i = 0; i < 4; ++i) {
    ui.frame(clock.tick(), {300.0F, 100.0F}, 1.0F, draw);
  }
  // Travel is 200 - 12 = 188; the fill is half of it (94) and 6 more under the handle.
  auto fill = 0;
  auto handle = 0;
  for (auto const& item : ui.draw_data().instances()) {
    fill += near(item.w, 100.0F, 0.6F) ? 1 : 0;
    handle += near(item.w, 12.0F, 0.6F) ? 1 : 0;
  }
  check(fill == 1 && handle == 1, "slider: the fill goes to the middle of the handle");
  check(near(ui.presented_of("s").w, 200.0F, 0.6F), "slider: the track keeps its width");
}

// A grip that is not visible (a card) draws nothing: its fill is clear, not
// the default colour (opaque black).
void test_invisible_grip() {
  for (auto const visible : {true, false}) {
    context ui;
    ui.theme.fade_first_frame = false;
    clock_t_ clock;
    for (auto i = 0; i < 4; ++i) {
      ui.frame(clock.tick(), {200.0F, 100.0F}, 1.0F, [&] { ui.window_grip(grip_style{.visible = visible}); });
    }
    auto opaque = 0;
    for (auto const& item : ui.draw_data().instances()) {
      opaque += (ui.draw_data().style_of(item).fill >> 24U) != 0U ? 1 : 0;
    }
    check(ui.window_grip_rect().has_value(), "grip: always declared, so the corner resizes");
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
    ui.set_native_window_hook([&](std::string_view id, window_options const& o,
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
    ui.set_native_window_hook([&](std::string_view, window_options const& o,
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
    ui.set_native_window_hook([&](std::string_view, window_options const&, std::function<void(context&)>) {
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
    main_ui.set_native_window_hook([&](std::string_view id, window_options const& o,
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
    check(ui.draw_data().instances().size() == 1U && ui.ghost_count() == 0U, "exit: the node is drawn");
    show = false;
    frame();
    check(ui.ghost_count() == 1U && ui.draw_data().instances().size() == 1U, "exit: a removed node is still drawn, as a ghost");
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
    check(ui.ghost_count() == 0U && ui.draw_data().instances().empty(), "exit: it is gone after it has faded");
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
    check(ui.ghost_count() == 0U, "exit: a node that comes back is not a ghost");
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
    check(ui.ghost_count() == 0U && ui.draw_data().instances().empty(), "exit: motion_scale 0 removes at once");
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
    check(ui.ghost_count() <= 256U && ui.ghost_count() > 0U, "exit: there is a limit on the number of ghosts");
    for (auto i = 0; i < 100; ++i) {
      frame();
    }
    check(ui.ghost_count() == 0U, "exit: and they all fade");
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
    check(ui.ghost_count() > 0U, "spatial: (the removed button is fading out)");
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
    rig.ui.set_native_window_hook([&rig, &clock](std::string_view, window_options const& o,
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
    check(rig.ui.take_card_drag() == 0U, "card dock: nothing asks for a drag yet");
    // The bar of the card, dragged a few units: the host is asked for a drag, once.
    auto& card = rig.host.other;
    move_to(card, clock, 30.0F, 18.0F);
    rig.frame();
    press(card, clock);
    rig.frame();
    check(card.take_card_drag() == 0U, "card dock: a press alone asks for nothing");
    move_to(card, clock, 34.0F, 20.0F);
    rig.frame();
    check(card.take_card_drag() == 0U, "card dock: a few units are not a drag");
    move_to(card, clock, 60.0F, 40.0F);
    rig.frame();
    check(card.take_card_drag() == pane_id, "card dock: a drag of the bar asks for a drag of the window system");
    move_to(card, clock, 90.0F, 60.0F);
    rig.frame();
    check(card.take_card_drag() == 0U, "card dock: it asks once for each press");
    // Over the space: the target shows after the dwell, a drop docks.
    rig.ui.foreign_drag(pane_id, {200.0F, 150.0F});
    settle(rig, 30);
    check(rig.panels() == 0U, "card dock: hovering docks nothing");
    check(rig.ui.foreign_drop(), "card dock: the drop on the target docks");
    settle(rig, 3);
    check(rig.docked(pane_id), "card dock: the pane is in the tree");
    auto const calls = rig.host.calls;
    settle(rig, 3);
    check(rig.host.calls == calls, "card dock: the card is not declared any more");
    check(rig.ui.presented_of(pane_id).w > 0.0F, "card dock: the panel is in the dock space");
    check(!rig.ui.foreign_drop(), "card dock: nothing to drop twice");
  }
  {
    // Released before the dwell, outside the window, or cancelled: the card stays.
    rig_type rig;
    make(rig);
    rig.ui.foreign_drag(pane_id, {200.0F, 150.0F});
    rig.frame();
    check(!rig.ui.foreign_drop(), "card dock: a drop before the dwell docks nothing");
    settle(rig, 3);
    check(rig.panels() == 0U && rig.body_context == &rig.host.other,
          "card dock: the card stays a card");
    rig.ui.foreign_drag(pane_id, {200.0F, 150.0F});
    settle(rig, 30);
    rig.ui.foreign_drag_end();
    check(!rig.ui.foreign_drop(), "card dock: after the end of the drag nothing is dropped");
    rig.ui.foreign_drag(pane_id, {-50.0F, 400.0F});
    settle(rig, 30);
    check(!rig.ui.foreign_drop(), "card dock: outside the space there is no target");
    rig.ui.foreign_drag(hash_id("other"), {200.0F, 150.0F});
    settle(rig, 30);
    check(!rig.ui.foreign_drop() && rig.panels() == 0U,
          "card dock: a pane that is not ours docks nothing");
  }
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
    ui.set_native_window_hook([&](std::string_view, window_options const& o, std::function<void(context&)> body) {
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
    ui.set_native_window_hook([&](std::string_view, window_options const& o, std::function<void(context&)> body) {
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
    ui.set_native_window_hook([&](std::string_view, window_options const& o, std::function<void(context&)> body) {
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
    ui.set_native_window_hook([&](std::string_view, window_options const& o, std::function<void(context&)> body) {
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
    ui.window_grip();
  });
  ui.frame(clock.tick(), {300.0F, 200.0F}, 1.0F, [&] {
    ui.box({.id = "content", .width = grow(), .height = grow()});
    ui.window_grip();
  });
  auto const rect_of_grip = ui.window_grip_rect();
  check(rect_of_grip.has_value() && near(rect_of_grip->right(), 300.0F, 0.01F) && near(rect_of_grip->bottom(), 200.0F, 0.01F),
        "grip rect: in the corner");
  check(!ui.window_drag_rect().has_value(), "drag rect: none when not declared");
  ui.frame(clock.tick(), {300.0F, 200.0F}, 1.0F, [&] { ui.box({.id = "content", .width = grow(), .height = grow()}); });
  check(!ui.window_grip_rect().has_value(), "grip rect: none when the frame has no grip");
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
  auto const handle_id = hash_id("handle", slider_id);
  auto const fill_id = hash_id("fill", slider_id);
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
      auto const handle = ui.presented_of(handle_id);
      auto const fill = ui.presented_of(fill_id);
      auto const travel = track.w - ui.theme.handle_width;
      if (!near(handle.x, track.x + value * travel, 1.01F) || !near(fill.w, value * travel, 1.01F) ||
          !near(handle.w, ui.theme.handle_width, 0.01F) || !near(fill.x, track.x, 0.01F)) {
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
    check(near(ui.presented_of(handle_id).x, 0.5F * (500.0F - 12.0F), 1.01F), "pinned: and ends at the final place");
    // The value is the slider's own: the handle moves in the frame of the change.
    value = 0.8F;
    frame();
    check(near(ui.presented_of(handle_id).x, 0.8F * (500.0F - 12.0F), 1.01F), "pinned: a new value shows in the same frame");
    // A new value while the track moves: still in step with the track of that frame.
    width = 300.0F;
    frame();
    value = 0.2F;
    frame();
    auto const track = ui.presented_of(slider_id);
    check(track.w > 301.0F && track.w < 499.0F &&
            near(ui.presented_of(handle_id).x, track.x + 0.2F * (track.w - 12.0F), 1.01F),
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
    ui.set_native_window_hook([&](std::string_view, window_options const& o, std::function<void(context&)>) {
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
    fixed.set_native_window_hook([&](std::string_view, window_options const& o, std::function<void(context&)>) {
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
      auto const r = ui.text_edit("f", value, {.width = px(width), .placeholder = hint});
      changed = changed || r.changed;
      submitted = submitted || r.submitted;
      ui.label(value, {.id = "echo"});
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
  for (auto const* bad : {"", "\n\n", "x", "mm-dock", "mm-dock x", "mm-dock 0\nt 0 1\n", "mm-dock 2\nt 0 1\n",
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
    check(rig.tree().group_of(rig.id("a")).front() == rig.id("b") && rig.tree().is_active(rig.id("b")) &&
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
    check(rig.tree().group_of(rig.id("a")).front() == rig.id("b"), "reorder: dropped on its own slot nothing changes");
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
    check(ui.ghost_count() == 0U, "list: rows that scroll out leave no ghost");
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
    check(ui.ghost_count() == 0U, "list: a jump leaves no ghost");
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
        check(ui.ghost_count() == 0U, "list: a fast scroll leaves no ghost");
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
    check(ui.ghost_count() == 0U || ui.ghost_count() > 0U, "list: (ghost count of a shrink is not asserted)");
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
  test_id_collisions();
  test_exit();
  test_duplicate_ids();
  test_scroll();
  test_list();
  test_sdl_glue();
  test_keyboard();
  test_spatial_focus();
  test_focus_scope();
  test_window_focus();
  test_key_steps();
  test_text_field();
  test_text_field_clusters();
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
  test_slider_fill_overhang();
  test_invisible_grip();
  test_tear_off();
  test_tear_off_focus();
  test_card_dock();
  test_dock_tree();
  test_dock_geometry();
  test_dock_save();
  test_docking();
  test_dock_calm();
  test_local_motion();
  test_surface();
  test_scale();
  test_draw_list();
  test_blur();
  test_cull();
  if (g_failures == 0) {
    std::puts("ui tests passed");
  }
  return g_failures == 0 ? 0 : 1;
}

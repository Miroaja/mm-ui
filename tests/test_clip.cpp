// Rounded clip and gradients: the draw list (commands, instances), the
// context (what a node with clip and radius emits), and a software reference.
// The reference has two sides. One is a port of the fragment shader that works
// only from what the draw list holds (`expand`, the command). The other works
// from the inputs of the call, with its own formulas. They must agree.

#include <algorithm>
#include <cmath>
#include <cstdio>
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

constexpr color none{0.0F, 0.0F, 0.0F, 0.0F};

bool is(float a, float b) { return detail::same_bits(a, b); }
bool same_bits(rect a, rect b) { return detail::same_bits(a, b); }

struct rng {
  std::uint64_t state{0x9e3779b97f4a7c15ULL};
  std::uint64_t next() {
    state ^= state << 13U;
    state ^= state >> 7U;
    state ^= state << 17U;
    return state;
  }
  int below(int n) { return static_cast<int>(next() % static_cast<std::uint64_t>(n)); }
  float unit() { return static_cast<float>(next() >> 40U) / 16777216.0F; }
};

// ---- Port of the fragment shader (box path), from the draw list data only.

struct rgba {
  float r{0.0F};
  float g{0.0F};
  float b{0.0F};
  float a{0.0F};
};

rgba unpack(std::uint32_t packed) {
  auto const c = [&](unsigned shift) { return static_cast<float>((packed >> shift) & 0xFFU) / 255.0F; };
  return {c(0U), c(8U), c(16U), c(24U)};
}

rgba mix(rgba a, rgba b, float t) {
  return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t};
}

float sdf_box(vec2 p, vec2 half, float radius) {
  auto const qx = std::abs(p.x) - half.x + radius;
  auto const qy = std::abs(p.y) - half.y + radius;
  return std::hypot(std::max(qx, 0.0F), std::max(qy, 0.0F)) + std::min(std::max(qx, qy), 0.0F) - radius;
}

// The colour of the shape at `local` (relative to its centre), without the
// edge coverage: the fill, or the gradient.
rgba fill_at(vertex const& v, vec2 local) {
  auto fill = unpack(v.fill);
  if (!v.gradient.on || !(v.gradient.inv_length > 0.0F)) {
    return fill;
  }
  auto const t = std::clamp((local.x * v.gradient.direction.x + local.y * v.gradient.direction.y) * v.gradient.inv_length + 0.5F,
                            0.0F, 1.0F);
  if (!v.gradient.has_mid) {
    return mix(fill, unpack(v.gradient.end_color), t);
  }
  auto const m = std::clamp(v.gradient.mid_at, 1.0e-4F, 1.0F - 1.0e-4F);
  return t < m ? mix(fill, unpack(v.gradient.mid_color), t / m)
               : mix(unpack(v.gradient.mid_color), unpack(v.gradient.end_color), (t - m) / (1.0F - m));
}

// The clip cover of a command at a pixel (pixel centre in pixels).
float clip_cover(draw_command const& command, vec2 pixel, float scale) {
  if (!(command.round_radius > 0.0F)) {
    return 1.0F;
  }
  auto const cx = (command.round_box.x + command.round_box.w * 0.5F) * scale;
  auto const cy = (command.round_box.y + command.round_box.h * 0.5F) * scale;
  auto const d = sdf_box({pixel.x - cx, pixel.y - cy}, {command.round_box.w * 0.5F * scale, command.round_box.h * 0.5F * scale},
                         command.round_radius * scale);
  return std::clamp(0.5F - d, 0.0F, 1.0F);
}

// ---- Reference from the inputs, with its own formulas.

// Exact distance from p to a rounded rectangle (negative inside), by cases.
float exact_distance(rect r, float radius, vec2 p) {
  auto const rr = std::max(0.0F, std::min(radius, std::max(0.0F, std::min(r.w, r.h)) * 0.5F));
  auto const x0 = r.x + rr;
  auto const x1 = std::max(x0, r.x + r.w - rr);
  auto const y0 = r.y + rr;
  auto const y1 = std::max(y0, r.y + r.h - rr);
  auto const nx = std::clamp(p.x, x0, x1);
  auto const ny = std::clamp(p.y, y0, y1);
  auto const to_core = std::hypot(p.x - nx, p.y - ny);
  if (to_core > 0.0F) {
    return to_core - rr;
  }
  // Inside the core cross: the distance to the nearest side.
  return -std::min({p.x - r.x, r.x + r.w - p.x, p.y - r.y, r.y + r.h - p.y});
}

rgba premultiplied(color c) { return {c.r * c.a, c.g * c.a, c.b * c.a, c.a}; }

rgba gradient_expected(gradient_style const& g, rect area, vec2 p) {
  auto const dx = std::cos(g.angle);
  auto const dy = std::sin(g.angle);
  auto const length = area.w * std::abs(dx) + area.h * std::abs(dy);
  auto const centre = vec2{area.x + area.w * 0.5F, area.y + area.h * 0.5F};
  auto const t = std::clamp(((p.x - centre.x) * dx + (p.y - centre.y) * dy) / length + 0.5F, 0.0F, 1.0F);
  auto const a = premultiplied(g.from);
  auto const b = premultiplied(g.to);
  if (!g.mid) {
    return mix(a, b, t);
  }
  auto const m = static_cast<float>(std::lround(std::clamp(g.mid_at, 0.0F, 1.0F) * 255.0F)) / 255.0F;
  auto const c = premultiplied(*g.mid);
  return t < m ? mix(a, c, t / m) : mix(c, b, (t - m) / (1.0F - m));
}

bool near(rgba a, rgba b, float tolerance) {
  return std::abs(a.r - b.r) <= tolerance && std::abs(a.g - b.g) <= tolerance && std::abs(a.b - b.b) <= tolerance &&
         std::abs(a.a - b.a) <= tolerance;
}

// ---- Draw list cases.

void test_clip_commands() {
  draw_list d;
  d.push_clip({10, 10, 100, 60}, 12.0F);
  d.add_shape({0, 0, 200, 200}, {1, 0, 0, 1}, none, 0.0F, 0.0F);
  check(d.commands().size() == 1U && is(d.commands()[0].round_radius, 12.0F) && same_bits(d.commands()[0].round_box, rect{10, 10, 100, 60}),
        "round clip: the command carries the box and the radius");
  check(same_bits(d.commands()[0].clip, rect{10, 10, 100, 60}), "round clip: the scissor is the rectangle");
  d.add_shape({20, 20, 5, 5}, {0, 1, 0, 1}, none, 0.0F, 0.0F);
  check(d.commands().size() == 1U, "round clip: the same clip merges");
  d.push_clip({30, 20, 40, 40});
  d.add_shape({0, 0, 200, 200}, {0, 0, 1, 1}, none, 0.0F, 0.0F);
  check(d.commands().size() == 2U && is(d.commands()[1].round_radius, 12.0F) && same_bits(d.commands()[1].clip, rect{30, 20, 40, 40}),
        "round clip: a plain clip inside keeps the rounded one");
  d.push_clip({35, 25, 20, 20}, 4.0F);
  d.add_shape({0, 0, 200, 200}, {0, 0, 1, 1}, none, 0.0F, 0.0F);
  check(d.commands().size() == 3U && is(d.commands()[2].round_radius, 4.0F), "round clip: a rounded clip inside replaces it");
  d.pop_clip();
  d.add_shape({0, 0, 200, 200}, {1, 1, 1, 1}, none, 0.0F, 0.0F);
  check(d.commands().size() == 4U && is(d.commands()[3].round_radius, 12.0F), "round clip: pop returns to the outer rounded clip");
  d.pop_clip();
  d.pop_clip();
  d.add_shape({0, 0, 20, 20}, {1, 1, 1, 1}, none, 0.0F, 0.0F);
  check(is(d.commands().back().round_radius, 0.0F) && is(d.round_clip_radius(), 0.0F), "round clip: no clip, no radius");
  d.clear();
  d.push_clip({0, 0, 10, 10}, 3.0F);
  d.clear();
  check(is(d.round_clip_radius(), 0.0F) && d.commands().empty(), "round clip: clear forgets it");
  {
    // Same scissor, other rounded shape: another command.
    draw_list e;
    e.push_clip({0, 0, 50, 50});
    e.push_clip({-20, -20, 200, 200}, 10.0F);
    e.add_shape({0, 0, 100, 100}, {1, 0, 0, 1}, none, 0.0F, 0.0F);
    e.pop_clip();
    e.push_clip({-20, -20, 200, 200}, 12.0F);
    e.add_shape({0, 0, 100, 100}, {1, 0, 0, 1}, none, 0.0F, 0.0F);
    e.pop_clip();
    e.push_clip({-30, -20, 200, 200}, 12.0F);
    e.add_shape({0, 0, 100, 100}, {1, 0, 0, 1}, none, 0.0F, 0.0F);
    e.pop_clip();
    e.push_clip({-30, -20, 200, 200});
    e.add_shape({0, 0, 100, 100}, {1, 0, 0, 1}, none, 0.0F, 0.0F);
    check(e.commands().size() == 4U, "round clip: another radius, another box, or none: a new command each time");
  }
  draw_list c;
  c.push_clip({0, 0, 40, 20}, 100.0F);
  check(is(c.round_clip_radius(), 10.0F), "round clip: the radius is at most half of the smaller side");
  c.pop_clip();
  c.push_clip({0, 0, 40, 20}, -3.0F);
  check(is(c.round_clip_radius(), 0.0F), "round clip: a negative radius is a plain clip");
  c.pop_clip();
  c.push_clip({0, 0, 40, 20}, std::numeric_limits<float>::quiet_NaN());
  check(is(c.round_clip_radius(), 0.0F), "round clip: a NaN radius is a plain clip");
  draw_list b;
  b.push_clip({0, 0, 100, 100}, 8.0F);
  b.add_blur({10, 10, 50, 50}, 4.0F, blur_style{.radius = 6.0F});
  b.end_blur();
  check(!b.commands().empty() && b.commands()[0].blur == 1U && is(b.commands()[0].round_radius, 8.0F), "round clip: a blur marker carries it");
}

void test_gradient_encoding() {
  draw_list d;
  d.add_gradient_shape({10, 20, 100, 50}, {.from = {1, 0, 0, 1}, .to = {0, 0, 1, 0.5F}, .angle = 0.0F}, none, 0.0F, 6.0F);
  check(d.instances().size() == 1U && sizeof(instance) == 32U && sizeof(style_record) == 16U, "gradient: one instance, sizes unchanged");
  auto const& item = d.instances()[0];
  check((item.reserved & gradient_flag) != 0U && (item.reserved & gradient_mid_flag) == 0U && (item.reserved & segment_flag) == 0U,
        "gradient: the flag, no middle stop");
  auto const corners = d.expand(item);
  auto const& v = corners[0];
  check(v.gradient.on && !v.gradient.has_mid, "gradient: the corners carry it");
  check(std::abs(v.gradient.direction.x - 1.0F) < 1.0e-6F && std::abs(v.gradient.direction.y) < 1.0e-6F, "gradient: angle 0 goes right");
  check(std::abs(v.gradient.inv_length - 1.0F / 100.0F) < 1.0e-6F, "gradient: the line is the width");
  check(v.fill == pack_premultiplied({1, 0, 0, 1}) && v.gradient.end_color == pack_premultiplied({0, 0, 1, 0.5F}),
        "gradient: premultiplied stops");
  for (auto const& c : corners) {
    check(c.gradient.on == v.gradient.on && c.gradient.end_color == v.gradient.end_color &&
            is(c.gradient.inv_length, v.gradient.inv_length),
          "gradient: flat across the four corners");
  }
  check(d.style_of(item).border_color == d.style_of(item).fill, "gradient: no border, the border colour is the fill");

  draw_list e;
  constexpr auto half_pi = std::numbers::pi_v<float> * 0.5F;
  e.add_gradient_shape({0, 0, 40, 80}, {.from = {1, 1, 1, 1}, .to = {0, 0, 0, 1}, .angle = half_pi, .mid = color{0, 1, 0, 1}, .mid_at = 0.25F},
                       none, 0.0F, 0.0F);
  auto const ev = e.expand(e.instances()[0])[0];
  check(ev.gradient.has_mid && std::abs(ev.gradient.mid_at - 64.0F / 255.0F) < 1.0e-6F, "gradient: middle stop at the unorm8 place");
  check(std::abs(ev.gradient.direction.y - 1.0F) < 1.0e-3F && std::abs(ev.gradient.inv_length - 1.0F / 80.0F) < 1.0e-5F,
        "gradient: pi / 2 goes down, the line is the height");

  draw_list f;
  f.add_gradient_shape({0, 0, 40, 40}, {.from = {1, 1, 1, 1}, .to = {0, 0, 0, 1}, .angle = std::numbers::pi_v<float> * 0.25F}, none, 0.0F, 0.0F);
  auto const fv = f.expand(f.instances()[0])[0];
  check(std::abs(fv.gradient.inv_length - 1.0F / (40.0F * std::sqrt(2.0F))) < 1.0e-4F, "gradient: the diagonal line reaches the corners");

  draw_list g;
  g.add_gradient_shape({0, 0, 40, 40}, {.from = {1, 1, 1, 1}, .to = {0, 0, 0, 1}, .angle = 0.0F}, {1, 0, 0, 1}, 2.0F, 4.0F);
  check(is(g.style_of(g.instances()[0]).border, 2.0F) && g.style_of(g.instances()[0]).border_color == pack_premultiplied({1, 0, 0, 1}),
        "gradient: a border keeps its colour");

  // The angle wraps, a bad angle is 0, an empty or clipped box adds nothing.
  draw_list h;
  h.add_gradient_shape({0, 0, 10, 10}, {.from = {1, 1, 1, 1}, .to = {0, 0, 0, 1}, .angle = 2.0F * std::numbers::pi_v<float> + half_pi}, none, 0.0F, 0.0F);
  h.add_gradient_shape({0, 0, 10, 10}, {.from = {1, 1, 1, 1}, .to = {0, 0, 0, 1}, .angle = std::numeric_limits<float>::quiet_NaN()}, none, 0.0F, 0.0F);
  h.add_gradient_shape({0, 0, 0, 10}, {.from = {1, 1, 1, 1}, .to = {0, 0, 0, 1}}, none, 0.0F, 0.0F);
  check(h.instances().size() == 2U, "gradient: an empty box adds nothing");
  auto const wrapped = h.expand(h.instances()[0])[0].gradient;
  check(std::abs(wrapped.direction.y - 1.0F) < 1.0e-3F, "gradient: the angle wraps");
  auto const bad = h.expand(h.instances()[1])[0].gradient;
  check(std::abs(bad.direction.x - 1.0F) < 1.0e-6F, "gradient: a NaN angle is 0");

  // A gradient box is not a segment and a segment is not a gradient.
  draw_list s;
  s.add_segment({0, 0}, {10, 10}, 2.0F, {1, 1, 1, 1});
  check(!s.expand(s.instances()[0])[0].gradient.on, "gradient: a segment has none");
  draw_list q;
  q.add_quad({0, 0, 10, 10}, {0, 0, 1, 1}, {1, 1, 1, 1}, 7U);
  check(!q.expand(q.instances()[0])[0].gradient.on, "gradient: a textured quad has none");
}

// ---- Raster comparison against the reference from the inputs.

void test_raster_reference() {
  rng r;
  auto const scales = std::array<float, 3>{1.0F, 1.5F, 2.0F};
  auto pixels = 0;
  auto edge_pixels = 0;
  for (auto round = 0; round < 400; ++round) {
    auto const scale = scales[static_cast<std::size_t>(round % 3)];
    rect const area{r.unit() * 20.0F, r.unit() * 20.0F, 10.0F + r.unit() * 60.0F, 10.0F + r.unit() * 40.0F};
    auto const radius = r.unit() * 14.0F;
    rect const clip{r.unit() * 30.0F, r.unit() * 30.0F, 20.0F + r.unit() * 60.0F, 20.0F + r.unit() * 40.0F};
    auto const clip_radius = r.below(4) == 0 ? 0.0F : r.unit() * 20.0F;
    gradient_style g{.from = {r.unit(), r.unit(), r.unit(), 0.3F + 0.7F * r.unit()},
                     .to = {r.unit(), r.unit(), r.unit(), 0.3F + 0.7F * r.unit()},
                     .angle = r.unit() * 6.4F - 0.1F,
                     .mid = r.below(2) == 0 ? std::optional<color>{color{r.unit(), r.unit(), r.unit(), 1.0F}} : std::nullopt,
                     .mid_at = 0.1F + 0.8F * r.unit()};
    draw_list d;
    d.push_clip(clip, clip_radius);
    d.add_gradient_shape(area, g, none, 0.0F, radius);
    d.pop_clip();
    if (d.instances().empty()) {
      continue;
    }
    auto const& command = d.commands()[0];
    auto const& item = d.instances()[0];
    auto const corner = d.expand(item)[0];
    auto const centre = vec2{area.x + area.w * 0.5F, area.y + area.h * 0.5F};
    auto const effective_clip_radius = std::min(clip_radius, std::min(clip.w, clip.h) * 0.5F);
    auto const effective_radius = std::min(radius, std::min(area.w, area.h) * 0.5F);
    for (auto py = 0; py < static_cast<int>(100.0F * scale); ++py) {
      for (auto px = 0; px < static_cast<int>(100.0F * scale); ++px) {
        vec2 const pixel{static_cast<float>(px) + 0.5F, static_cast<float>(py) + 0.5F};
        vec2 const p{pixel.x / scale, pixel.y / scale};
        // The clip cover against its own formula.
        auto const want_distance = effective_clip_radius > 0.0F ? exact_distance(clip, effective_clip_radius, p) * scale : 0.0F;
        auto const want_cover = effective_clip_radius > 0.0F ? std::clamp(0.5F - want_distance, 0.0F, 1.0F) : 1.0F;
        auto const got_cover = clip_cover(command, pixel, scale);
        ++pixels;
        if (std::abs(got_cover - want_cover) > 2.0e-3F) {
          check(false, "raster: clip cover differs from the exact distance");
          return;
        }
        edge_pixels += got_cover > 0.0F && got_cover < 1.0F ? 1 : 0;
        // The gradient colour inside the shape.
        auto const shape_distance = exact_distance(area, effective_radius, p) * scale;
        if (shape_distance < -1.5F) {
          auto const got = fill_at(corner, {p.x - centre.x, p.y - centre.y});
          auto const want = gradient_expected(g, area, p);
          if (!near(got, want, 3.0F / 255.0F)) {
            check(false, "raster: gradient colour differs from the reference");
            return;
          }
        }
      }
    }
  }
  check(edge_pixels > 2000, "raster: the test has many edge pixels");
  std::printf("raster reference: %d pixels, %d on a clip edge\n", pixels, edge_pixels);
}

void test_premultiplied() {
  // Red opaque to transparent blue: halfway is red at half alpha, not a dark
  // purple (straight-alpha mixing would give (0.5, 0, 0.5) at 0.5).
  draw_list d;
  d.add_gradient_shape({0, 0, 100, 20}, {.from = {1, 0, 0, 1}, .to = {0, 0, 1, 0}, .angle = 0.0F}, none, 0.0F, 0.0F);
  auto const v = d.expand(d.instances()[0])[0];
  auto const half = fill_at(v, {0.0F, 0.0F});
  check(std::abs(half.r - 0.5F) < 0.01F && std::abs(half.b) < 0.01F && std::abs(half.a - 0.5F) < 0.01F,
        "gradient: the mix is premultiplied (no dark fringe)");
  auto const start = fill_at(v, {-50.0F, 0.0F});
  auto const end = fill_at(v, {50.0F, 0.0F});
  check(near(start, {1, 0, 0, 1}, 0.01F) && near(end, {0, 0, 0, 0}, 0.01F), "gradient: the ends are the stops");
  auto const beyond = fill_at(v, {500.0F, 0.0F});
  check(near(beyond, end, 0.01F), "gradient: beyond the line the end colour");
}

// ---- The context.

struct clock_t_ {
  double now{0.0};
  double tick() {
    now += 1.0 / 60.0;
    return now;
  }
};

draw_command const* command_with_radius(draw_list const& d, float radius) {
  for (auto const& c : d.commands()) {
    if (is(c.round_radius, radius)) {
      return &c;
    }
  }
  return nullptr;
}

void test_context() {
  clock_t_ clock;
  {
    context ui;
    ui.theme.motion_scale = 0.0F;
    for (auto i = 0; i < 4; ++i) {
      ui.frame(clock.tick(), {200.0F, 150.0F}, 1.0F, [&] {
        ui.column({.id = "pane", .width = px(120.0F), .height = px(80.0F), .clip = true, .fill = {1, 1, 1, 1}, .radius = 14.0F}, [&] {
          ui.box({.id = "inner", .width = px(200.0F), .height = px(200.0F), .fill = {1, 0, 0, 1}});
        });
      });
    }
    auto const* round = command_with_radius(ui.draw_data(), 14.0F);
    check(round != nullptr, "context: a clip node with a radius clips round");
    check(round != nullptr && is(round->round_box.w, 120.0F) && is(round->round_box.h, 80.0F), "context: the box is the node");
  }
  {
    context ui;
    ui.theme.motion_scale = 0.0F;
    for (auto i = 0; i < 4; ++i) {
      ui.frame(clock.tick(), {200.0F, 150.0F}, 1.0F, [&] {
        ui.column({.id = "pane", .width = px(120.0F), .height = px(80.0F), .clip = true, .fill = {1, 1, 1, 1}}, [&] {
          ui.box({.id = "inner", .width = px(200.0F), .height = px(200.0F), .fill = {1, 0, 0, 1}});
        });
        ui.column({.id = "loose", .width = px(120.0F), .height = px(80.0F), .fill = {1, 1, 1, 1}, .radius = 9.0F}, [&] {
          ui.box({.id = "inner2", .width = px(200.0F), .height = px(200.0F), .fill = {1, 0, 0, 1}});
        });
      });
    }
    bool any = false;
    for (auto const& c : ui.draw_data().commands()) {
      any = any || c.round_radius > 0.0F;
    }
    check(!any, "context: no radius, or no clip, no rounded clip");
  }
  {
    context ui;
    ui.theme.motion_scale = 0.0F;
    for (auto i = 0; i < 4; ++i) {
      ui.frame(clock.tick(), {200.0F, 150.0F}, 1.0F, [&] {
        ui.box({.id = "g", .width = px(80.0F), .height = px(30.0F),
                .fill_gradient = gradient_style{.from = {1, 0, 0, 1}, .to = {0, 0, 1, 1}, .angle = 0.0F}, .radius = 6.0F});
        ui.box({.id = "plain", .width = px(80.0F), .height = px(30.0F), .fill = {0, 1, 0, 1}});
      });
    }
    auto gradients = 0;
    auto plain = 0;
    for (auto const& item : ui.draw_data().instances()) {
      ((item.reserved & gradient_flag) != 0U ? gradients : plain) += 1;
    }
    check(gradients == 1 && plain == 1, "context: fill_gradient makes a gradient box, a fill stays a plain box");
  }
  {
    // A hot gradient button moves toward the text colour.
    context ui;
    ui.theme.motion_scale = 0.0F;
    auto declare = [&] {
      ui.box({.id = "b", .width = px(80.0F), .height = px(30.0F),
              .fill_gradient = gradient_style{.from = {1, 1, 1, 1}, .to = {0.8F, 0.8F, 0.8F, 1}}, .radius = 6.0F,
              .interactive = true});
    };
    for (auto i = 0; i < 3; ++i) {
      ui.frame(clock.tick(), {200.0F, 150.0F}, 1.0F, declare);
    }
    auto const at_rest = ui.draw_data().instances().empty() ? 0U : ui.draw_data().expand(ui.draw_data().instances().back())[0].fill;
    ui.push(pointer_moved{{20.0F, 10.0F}}, clock.now);
    for (auto i = 0; i < 4; ++i) {
      ui.frame(clock.tick(), {200.0F, 150.0F}, 1.0F, declare);
    }
    auto const hot = ui.draw_data().instances().empty() ? 0U : ui.draw_data().expand(ui.draw_data().instances().back())[0].fill;
    check(at_rest != 0U && hot != 0U && unpack(hot).r < unpack(at_rest).r, "context: a hot gradient button moves toward the text colour");
  }
}

}  // namespace

int main() {
  test_clip_commands();
  test_gradient_encoding();
  test_raster_reference();
  test_premultiplied();
  test_context();
  if (g_failures == 0) {
    std::puts("clip tests passed");
  }
  return g_failures == 0 ? 0 : 1;
}

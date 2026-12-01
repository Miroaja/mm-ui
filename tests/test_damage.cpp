// Damage between two frames (fragments/damage.hpp). Cases, and a property test
// against a software reference: the pixels that differ between two frames
// drawn in painter's order must all lie in the damage.

#include <algorithm>
#include <cstdlib>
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

struct shape_spec {
  rect area;
  color fill;
  float radius{0.0F};
  bool shadow{false};
  rect clip{};  // empty: no clip
  float clip_radius{0.0F};
  bool gradient{false};
  float angle{0.0F};
};

draw_list build(std::vector<shape_spec> const& shapes) {
  draw_list list;
  for (auto const& s : shapes) {
    if (s.shadow) {
      list.add_shadow(s.area, {0.0F, 2.0F}, 6.0F, {0.0F, 0.0F, 0.0F, 0.4F}, s.radius);
    }
    if (!s.clip.empty()) {
      list.push_clip(s.clip, s.clip_radius);
    }
    if (s.gradient) {
      list.add_gradient_shape(s.area, {.from = s.fill, .to = {1.0F, 1.0F, 1.0F, 1.0F}, .angle = s.angle},
                              {0.0F, 0.0F, 0.0F, 0.0F}, 0.0F, s.radius);
    } else {
      list.add_shape(s.area, s.fill, {0.0F, 0.0F, 0.0F, 0.0F}, 0.0F, s.radius);
    }
    if (!s.clip.empty()) {
      list.pop_clip();
    }
  }
  return list;
}

constexpr vec2 window{200.0F, 100.0F};

damage_tracker::result feed(damage_tracker& t, draw_list const& list, float scale = 1.0F) {
  auto const w = static_cast<std::uint32_t>(std::ceil(window.x * scale));
  auto const h = static_cast<std::uint32_t>(std::ceil(window.y * scale));
  return t.update(list, window, scale, w, h, {0.0F, 0.0F, 0.0F, 1.0F});
}

bool inside(pixel_rect outer, pixel_rect inner) {
  return inner.x >= outer.x && inner.y >= outer.y && inner.x + inner.w <= outer.x + outer.w &&
         inner.y + inner.h <= outer.y + outer.h;
}

void test_cases() {
  std::vector<shape_spec> base{{{10, 10, 50, 20}, {1, 0, 0, 1}}, {{100, 40, 30, 30}, {0, 1, 0, 1}}, {{150, 5, 20, 20}, {0, 0, 1, 1}}};
  {
    damage_tracker t;
    auto const first = feed(t, build(base));
    check(first.full, "damage: the first frame is all of it");
    auto const same = feed(t, build(base));
    check(!same.full && same.none, "damage: the same frame, no damage");
  }
  {
    damage_tracker t;
    (void)feed(t, build(base));
    auto changed = base;
    changed[1].fill = {1, 1, 0, 1};
    auto const r = feed(t, build(changed));
    check(!r.full && !r.none && inside(r.box, {100, 40, 30, 30}) && r.box.w < 60 && r.box.h < 60,
          "damage: one shape changes colour: its rectangle, not the window");
  }
  {
    damage_tracker t;
    (void)feed(t, build(base));
    auto moved = base;
    moved[0].area.x = 60.0F;
    auto const r = feed(t, build(moved));
    check(!r.full && inside(r.box, {10, 10, 100, 20}), "damage: a moved shape: the old and the new place");
  }
  {
    damage_tracker t;
    (void)feed(t, build(base));
    auto inserted = base;
    inserted.insert(inserted.begin() + 1, shape_spec{{20, 60, 10, 10}, {1, 1, 1, 1}});
    auto const r = feed(t, build(inserted));
    check(!r.full && !r.none && inside(r.box, {20, 60, 10, 10}) && r.box.w < 40,
          "damage: a shape that comes: only where it is (the others keep their places)");
  }
  {
    damage_tracker t;
    (void)feed(t, build(base));
    auto removed = base;
    removed.erase(removed.begin());
    auto const r = feed(t, build(removed));
    check(!r.full && inside(r.box, {10, 10, 50, 20}) && r.box.w < 80, "damage: a shape that goes: where it was");
  }
  {
    damage_tracker t;
    std::vector<shape_spec> overlapping{{{10, 10, 60, 60}, {1, 0, 0, 1}}, {{30, 30, 60, 60}, {0, 1, 0, 1}}};
    (void)feed(t, build(overlapping));
    std::swap(overlapping[0], overlapping[1]);
    auto const r = feed(t, build(overlapping));
    check(!r.full && !r.none && inside(r.box, {10, 10, 80, 80}), "damage: the same shapes in another order are damage");
  }
  {
    damage_tracker t;
    (void)feed(t, build(base));
    auto const scaled = feed(t, build(base), 2.0F);
    check(scaled.full, "damage: a new scale is all of it");
    auto const again = feed(t, build(base), 2.0F);
    check(again.none, "damage: and then the same again, none");
    damage_tracker s;
    (void)s.update(build(base), window, 1.0F, 200U, 100U, {0, 0, 0, 1});
    check(s.update(build(base), window, 1.0F, 200U, 100U, {1, 0, 0, 1}).full, "damage: a new clear colour is all of it");
    check(s.update(build(base), {300.0F, 100.0F}, 1.0F, 300U, 100U, {1, 0, 0, 1}).full, "damage: a new size is all of it");
  }
  {
    damage_tracker t;
    (void)feed(t, build(base));
    draw_list blurred = build(base);
    blurred.add_blur({20, 20, 40, 40}, 4.0F, blur_style{.radius = 8.0F});
    blurred.end_blur();
    check(feed(t, blurred).full, "damage: a frame with a blur marker is all of it");
    check(feed(t, build(base)).full, "damage: and so is the frame after it");
    check(feed(t, build(base)).none, "damage: and then it is none again");
  }
  {
    damage_tracker t;
    draw_list a;
    a.push_clip({0, 0, 40, 40});
    a.add_shape({0, 0, 100, 100}, {1, 0, 0, 1}, {0, 0, 0, 0}, 0.0F, 0.0F);
    a.pop_clip();
    (void)feed(t, a);
    draw_list b;
    b.push_clip({0, 0, 40, 40});
    b.add_shape({0, 0, 100, 100}, {0, 1, 0, 1}, {0, 0, 0, 0}, 0.0F, 0.0F);
    b.pop_clip();
    auto const r = feed(t, b);
    check(!r.full && inside({0, 0, 44, 44}, r.box), "damage: cut to the clip of the shape");
  }
  {
    // The box is cut to the surface.
    damage_tracker t;
    std::vector<shape_spec> edge{{{190, 90, 40, 40}, {1, 0, 0, 1}}};
    (void)feed(t, build(edge));
    edge[0].fill = {0, 1, 0, 1};
    auto const r = feed(t, build(edge));
    check(!r.full && inside({0, 0, 200, 100}, r.box) && r.box.x + r.box.w == 200 && r.box.y + r.box.h == 100,
          "damage: cut to the surface");
  }
}

// Painter's order, a pixel holds the colour code of the last shape that covers it.
std::vector<std::uint64_t> raster(draw_list const& list, float scale, int width, int height) {
  std::vector<std::uint64_t> pixels(static_cast<std::size_t>(width) * static_cast<std::size_t>(height), 0U);
  auto const instances = list.instances();
  for (auto const& command : list.commands()) {
    for (auto k = command.first; k < command.first + command.count; ++k) {
      auto const& item = instances[k];
      auto const corners = list.expand(item);
      auto x0 = corners[0].position.x;
      auto y0 = corners[0].position.y;
      auto x1 = x0;
      auto y1 = y0;
      for (auto const& c : corners) {
        x0 = std::min(x0, c.position.x);
        y0 = std::min(y0, c.position.y);
        x1 = std::max(x1, c.position.x);
        y1 = std::max(y1, c.position.y);
      }
      auto const box = intersect(rect{x0, y0, x1 - x0, y1 - y0}, command.clip);
      if (!(box.w > 0.0F) || !(box.h > 0.0F)) {
        continue;
      }
      auto const& style = list.style_of(item);
      std::uint64_t code = 1469598103934665603ULL;
      for (auto const word : {style.fill, style.border_color, item.uv0, item.uv1, item.reserved,
                              static_cast<std::uint32_t>(command.texture),
                              std::bit_cast<std::uint32_t>(command.round_radius),
                              std::bit_cast<std::uint32_t>(command.round_box.x), std::bit_cast<std::uint32_t>(command.round_box.y),
                              std::bit_cast<std::uint32_t>(command.round_box.w), std::bit_cast<std::uint32_t>(command.round_box.h)}) {
        code = (code ^ word) * 1099511628211ULL;
      }
      code = (code ^ std::bit_cast<std::uint32_t>(style.radius)) * 1099511628211ULL;
      auto const px0 = std::max(0, static_cast<int>(std::floor(box.x * scale)));
      auto const py0 = std::max(0, static_cast<int>(std::floor(box.y * scale)));
      auto const px1 = std::min(width, static_cast<int>(std::ceil((box.x + box.w) * scale)));
      auto const py1 = std::min(height, static_cast<int>(std::ceil((box.y + box.h) * scale)));
      for (auto y = py0; y < py1; ++y) {
        for (auto x = px0; x < px1; ++x) {
          pixels[static_cast<std::size_t>(y) * static_cast<std::size_t>(width) + static_cast<std::size_t>(x)] = code;
        }
      }
    }
  }
  return pixels;
}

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

shape_spec random_shape(rng& r) {
  static constexpr color palette[] = {{1, 0, 0, 1}, {0, 1, 0, 1}, {0, 0, 1, 1}, {1, 1, 0, 1}, {0.5F, 0.5F, 0.5F, 0.5F}};
  shape_spec shape{{r.unit() * 180.0F, r.unit() * 80.0F, 2.0F + r.unit() * 60.0F, 2.0F + r.unit() * 40.0F}, palette[r.below(5)],
                   r.unit() * 6.0F, r.below(4) == 0};
  if (r.below(3) == 0) {
    shape.clip = {shape.area.x + r.unit() * 10.0F - 5.0F, shape.area.y + r.unit() * 10.0F - 5.0F, 8.0F + r.unit() * 50.0F,
                  8.0F + r.unit() * 30.0F};
    shape.clip_radius = r.below(3) == 0 ? 0.0F : 1.0F + r.unit() * 12.0F;
  }
  if (r.below(4) == 0) {
    shape.gradient = true;
    shape.angle = r.unit() * 6.0F;
  }
  return shape;
}

// Many random pairs of frames: every pixel that differs lies in the damage.
void test_segments() {
  damage_tracker t;
  draw_list a;
  a.add_segment({10.0F, 10.0F}, {100.0F, 10.0F}, 2.0F, {1, 0, 0, 1});
  (void)feed(t, a);
  draw_list same;
  same.add_segment({10.0F, 10.0F}, {100.0F, 10.0F}, 2.0F, {1, 0, 0, 1});
  check(feed(t, same).none, "damage: the same segment is no damage");
  draw_list moved;
  moved.add_segment({10.0F, 10.0F}, {100.0F, 60.0F}, 2.0F, {1, 0, 0, 1});
  auto const r = feed(t, moved);
  check(!r.none && !r.full && r.box.h >= 50 && r.box.w >= 90, "damage: a moved end point damages the old and the new box");
  draw_list thicker;
  thicker.add_segment({10.0F, 10.0F}, {100.0F, 60.0F}, 6.0F, {1, 0, 0, 1});
  check(!feed(t, thicker).none, "damage: a thicker segment is damage");
  draw_list recoloured;
  recoloured.add_segment({10.0F, 10.0F}, {100.0F, 60.0F}, 6.0F, {0, 1, 0, 1});
  check(!feed(t, recoloured).none, "damage: a colour change is damage");
}

void test_round_and_gradient() {
  auto frame = [](float clip_radius, float angle, bool gradient) {
    shape_spec spec{{20, 20, 60, 40}, {1, 0, 0, 1}, 4.0F, false, {10, 10, 80, 60}, clip_radius, gradient, angle};
    return build({spec});
  };
  {
    damage_tracker t;
    (void)feed(t, frame(0.0F, 0.0F, false));
    check(feed(t, frame(0.0F, 0.0F, false)).none, "damage: the same plain clip, none");
    auto const r = feed(t, frame(8.0F, 0.0F, false));
    check(!r.none && !r.full, "damage: a clip that becomes rounded is damage");
    check(feed(t, frame(8.0F, 0.0F, false)).none, "damage: the same rounded clip, none");
    check(!feed(t, frame(9.0F, 0.0F, false)).none, "damage: another clip radius is damage");
  }
  {
    damage_tracker t;
    (void)feed(t, frame(0.0F, 0.5F, true));
    check(feed(t, frame(0.0F, 0.5F, true)).none, "damage: the same gradient, none");
    check(!feed(t, frame(0.0F, 0.9F, true)).none, "damage: another gradient angle is damage");
    check(!feed(t, frame(0.0F, 0.9F, false)).none, "damage: a gradient that becomes a fill is damage");
  }
}

void test_round_box_inside_scissor() {
  // The scissor is the same (an outer clip), only the rounded box moves.
  auto frame = [](float x) {
    draw_list list;
    list.push_clip({0, 0, 60, 60});
    list.push_clip({x, -20, 200, 200}, 10.0F);
    list.add_shape({10, 10, 40, 40}, {1, 0, 0, 1}, {0, 0, 0, 0}, 0.0F, 0.0F);
    return list;
  };
  damage_tracker t;
  (void)feed(t, frame(-20.0F));
  check(feed(t, frame(-20.0F)).none, "damage: the same rounded box, none");
  check(!feed(t, frame(-10.0F)).none, "damage: another rounded box with the same scissor is damage");
}

void test_property() {
  rng r;
  auto const* scale_text = std::getenv("MM_UI_FUZZ_SCALE");
  auto const rounds = 3000 * std::max(1, scale_text != nullptr ? std::atoi(scale_text) : 1);
  if (auto const* offset_text = std::getenv("MM_UI_FUZZ_OFFSET"); offset_text != nullptr) {
    r.state ^= (std::strtoull(offset_text, nullptr, 10) + 1U) * 0xd1b54a32d192ed03ULL;
  }
  auto trials = 0;
  auto partial = 0;
  for (auto round = 0; round < rounds; ++round) {
    auto const scale = round % 3 == 0 ? 2.0F : (round % 3 == 1 ? 1.5F : 1.0F);
    auto const width = static_cast<int>(std::ceil(window.x * scale));
    auto const height = static_cast<int>(std::ceil(window.y * scale));
    std::vector<shape_spec> frame;
    for (auto i = r.below(12) + 1; i > 0; --i) {
      frame.push_back(random_shape(r));
    }
    damage_tracker tracker;
    auto before = build(frame);
    (void)tracker.update(before, window, scale, static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height),
                         {0, 0, 0, 1});
    for (auto step = 0; step < 4; ++step) {
      auto next = frame;
      switch (r.below(8)) {
        case 0: next[static_cast<std::size_t>(r.below(static_cast<int>(next.size())))] = random_shape(r); break;
        case 1: next.insert(next.begin() + r.below(static_cast<int>(next.size()) + 1), random_shape(r)); break;
        case 2:
          if (next.size() > 1U) next.erase(next.begin() + r.below(static_cast<int>(next.size())));
          break;
        case 3:
          if (next.size() > 1U) std::swap(next[static_cast<std::size_t>(r.below(static_cast<int>(next.size())))],
                                           next[static_cast<std::size_t>(r.below(static_cast<int>(next.size())))]);
          break;
        case 4: {
          auto& s = next[static_cast<std::size_t>(r.below(static_cast<int>(next.size())))];
          s.area.x += r.unit() * 20.0F - 10.0F;
          s.area.w = std::max(1.0F, s.area.w + r.unit() * 6.0F - 3.0F);
          break;
        }
        case 5: {
          auto& s = next[static_cast<std::size_t>(r.below(static_cast<int>(next.size())))];
          if (s.clip.empty()) {
            s.clip = {s.area.x + 2.0F, s.area.y + 2.0F, std::max(4.0F, s.area.w - 4.0F), std::max(4.0F, s.area.h - 4.0F)};
          }
          s.clip_radius = 1.0F + r.unit() * 12.0F;
          break;
        }
        case 6: {
          auto& s = next[static_cast<std::size_t>(r.below(static_cast<int>(next.size())))];
          s.gradient = true;
          s.angle = r.unit() * 6.0F;
          break;
        }
        default: break;  // no change
      }
      auto after = build(next);
      auto const result = tracker.update(after, window, scale, static_cast<std::uint32_t>(width),
                                         static_cast<std::uint32_t>(height), {0, 0, 0, 1});
      auto const a = raster(before, scale, width, height);
      auto const b = raster(after, scale, width, height);
      auto ok = true;
      for (auto y = 0; y < height && ok; ++y) {
        for (auto x = 0; x < width; ++x) {
          auto const i = static_cast<std::size_t>(y) * static_cast<std::size_t>(width) + static_cast<std::size_t>(x);
          if (a[i] != b[i] && !result.full &&
              !(x >= result.box.x && x < result.box.x + result.box.w && y >= result.box.y && y < result.box.y + result.box.h)) {
            ok = false;
            break;
          }
        }
      }
      ++trials;
      partial += result.full ? 0 : 1;
      if (!ok) {
        check(false, "damage property: a pixel that changed is outside the damage");
        return;
      }
      frame = std::move(next);
      before = std::move(after);
    }
  }
  check(trials == rounds * 4 && partial > rounds * 2, "damage property: most pairs have a partial damage (the test is not trivial)");
  std::printf("damage property: %d pairs, %d partial\n", trials, partial);
}

}  // namespace

int main() {
  test_cases();
  test_segments();
  test_round_and_gradient();
  test_round_box_inside_scissor();
  test_property();
  if (g_failures == 0) {
    std::puts("damage tests passed");
  }
  return g_failures == 0 ? 0 : 1;
}

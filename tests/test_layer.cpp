// The pure parts of the layer surfaces: the size to ask for, the input region,
// and the pointer regions of a context. The protocol side runs in
// tests/windows_test.sh (it needs a compositor).

#include <cmath>
#include <limits>
#include <cstdio>

#define MM_UI_LAYER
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

void test_request_size() {
  layer_options bar;
  bar.anchor = edge::top | edge::left | edge::right;
  auto size = layer::request_size(bar, {100.2F, 28.1F});
  check(size[0] == 0U && size[1] == 29U, "layer size: stretched along the anchors, the content on the other axis");
  bar.size = {300.0F, 40.0F};
  size = layer::request_size(bar, {10.0F, 10.0F});
  check(size[0] == 300U && size[1] == 40U, "layer size: a given size wins, also on a stretched axis");
  layer_options full;
  full.anchor = edge::top | edge::bottom | edge::left | edge::right;
  size = layer::request_size(full, {50.0F, 50.0F});
  check(size[0] == 0U && size[1] == 0U, "layer size: anchored on all edges, both axes stretch");
  layer_options corner;
  corner.anchor = edge::left;
  size = layer::request_size(corner, {0.0F, 0.0F});
  check(size[0] == 1U && size[1] == 1U, "layer size: never zero on an axis that is not stretched (the protocol refuses it)");
  corner.size = {0.0F, 99.5F};
  size = layer::request_size(corner, {20.5F, 5.0F});
  check(size[0] == 21U && size[1] == 100U, "layer size: sizes round up");
}

void test_slide() {
  using enum edge;
  check(layer::slide_edge(top | left | right) == top, "slide: a bar on the top and the sides slides off the top");
  check(layer::slide_edge(bottom) == bottom && layer::slide_edge(left) == left && layer::slide_edge(right | top) == top,
        "slide: one edge, vertical before horizontal");
  check(layer::slide_edge(top | bottom | left | right) == none && layer::slide_edge(top | bottom) == none &&
          layer::slide_edge(none) == none,
        "slide: no single edge, no slide");
  auto const edges_near = [](edges a, edges b) {
    return std::abs(a.top - b.top) < 1e-4F && std::abs(a.right - b.right) < 1e-4F &&
           std::abs(a.bottom - b.bottom) < 1e-4F && std::abs(a.left - b.left) < 1e-4F;
  };
  auto const make = [](float t, float r, float b, float l) {
    edges e;
    e.top = t;
    e.right = r;
    e.bottom = b;
    e.left = l;
    return e;
  };
  auto const margin = make(2.0F, 3.0F, 4.0F, 5.0F);
  check(edges_near(layer::slid_margin(margin, top | left | right, {1280U, 28U}, 1.0F), margin), "slide: in place, the margin as it is");
  check(edges_near(layer::slid_margin(margin, top | left | right, {1280U, 28U}, 0.0F), make(2.0F - 28.0F, 3.0F, 4.0F, 5.0F)),
        "slide: hidden, the top margin goes down by the height");
  check(edges_near(layer::slid_margin(margin, top | left | right, {1280U, 28U}, 0.25F), make(2.0F - 21.0F, 3.0F, 4.0F, 5.0F)),
        "slide: a quarter shown");
  check(edges_near(layer::slid_margin(margin, left, {300U, 800U}, 0.0F), make(2.0F, 3.0F, 4.0F, 5.0F - 300.0F)),
        "slide: a panel on the left goes by its width");
  check(edges_near(layer::slid_margin(margin, top | bottom, {300U, 800U}, 0.0F), margin) &&
          edges_near(layer::slid_margin(margin, top, {10U, 10U}, 7.0F), margin) &&
          edges_near(layer::slid_margin(margin, top, {10U, 10U}, -3.0F), make(2.0F - 10.0F, 3.0F, 4.0F, 5.0F)),
        "slide: no single edge nothing moves; the shown share is kept in 0..1");
  auto const same = [](float a, float b) { return std::abs(a - b) < 1e-4F; };
  check(same(layer::auto_zone(top | left | right, {1280U, 28U}), 28.0F) &&
          same(layer::auto_zone(left | top | bottom, {300U, 800U}), 300.0F) &&
          same(layer::auto_zone(top | bottom | left | right, {10U, 10U}), 0.0F) &&
          same(layer::auto_zone(left, {10U, 10U}), 10.0F) && same(layer::auto_zone(top | bottom, {10U, 10U}), 0.0F),
        "auto zone: the size across the one edge it sticks to, else none");
}

void test_region() {
  std::vector<rect> rects{{-5.0F, -5.0F, 20.0F, 20.0F}, {10.2F, 4.6F, 5.0F, 3.0F}, {0.0F, 0.0F, 0.0F, 9.0F},
                          {200.0F, 10.0F, 5.0F, 5.0F}, {90.0F, 40.0F, 30.0F, 30.0F}};
  auto const region = layer::region_of(rects, {100.0F, 50.0F});
  check(region.size() == 3U, "region: empty and outside rectangles are dropped");
  check(region.size() == 3U && region[0] == layer::int_rect{0, 0, 15, 15}, "region: cut to the surface at the top left");
  check(region.size() == 3U && region[1] == layer::int_rect{10, 4, 6, 4}, "region: rounded outward");
  check(region.size() == 3U && region[2] == layer::int_rect{90, 40, 10, 10}, "region: cut to the surface at the bottom right");
  check(layer::region_of({}, {100.0F, 50.0F}).empty(), "region: no rectangles, an empty region (the pointer goes through)");
}

void test_compositor_blur() {
  // A node with blur_mode::compositor draws nothing and adds no marker: its
  // visible rectangle is kept for the host to give to the compositor.
  context ui;
  ui.theme.fade_first_frame = false;
  ui.theme.panel_blur = std::nullopt;
  for (auto i = 0; i < 3; ++i) {
    ui.frame(0.1 * (i + 1), {200.0F, 100.0F}, 1.0F, [&] {
      ui.box({.id = "glass", .width = px(60.0F), .height = px(40.0F), .floating = true, .offset = {20.0F, 10.0F},
              .shadow = std::nullopt, .blur = blur_style{.mode = blur_mode::compositor}});
      ui.box({.id = "z", .width = px(30.0F), .height = px(30.0F), .floating = true, .offset = {100.0F, 10.0F},
              .shadow = std::nullopt, .blur = blur_style{.radius = 8.0F}});
    });
  }
  auto const& draw = ui.draw_data();
  check(draw.compositor_blurs().size() == 1U && draw.blurs().size() == 1U,
        "compositor blur: one rectangle kept, and only the other mode has a marker");
  check(draw.compositor_blurs().size() == 1U && std::abs(draw.compositor_blurs()[0].x - 20.0F) < 0.6F &&
          std::abs(draw.compositor_blurs()[0].w - 60.0F) < 0.6F,
        "compositor blur: the rectangle of the node");
  auto const region = layer::region_of(draw.compositor_blurs(), {200.0F, 100.0F});
  check(region.size() == 1U && region[0].w >= 60 && region[0].h >= 40, "compositor blur: it becomes a region of the surface");
}

void test_rounded_region() {
  std::vector<rect> const rects{{10.0F, 10.0F, 40.0F, 30.0F}};
  std::vector<float> const radii{10.0F};
  auto const region = layer::rounded_region_of(rects, radii, {100.0F, 100.0F});
  auto covered = [&](int x, int y) {
    for (auto const& r : region) {
      if (x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h) {
        return true;
      }
    }
    return false;
  };
  check(!covered(10, 10) && !covered(49, 10) && !covered(10, 39) && !covered(49, 39),
        "rounded region: the four corner pixels are outside");
  check(covered(30, 10) && covered(30, 39) && covered(10, 25) && covered(49, 25) && covered(30, 25),
        "rounded region: edges and the middle are inside");
  auto const plain = layer::rounded_region_of(rects, {}, {100.0F, 100.0F});
  check(plain.size() == 1U && plain[0] == layer::int_rect{10, 10, 40, 30}, "rounded region: radius 0 is the rectangle");
  long outside_hits = 0;
  for (int y = 10; y < 40; ++y) {
    for (int x = 10; x < 50; ++x) {
      auto const cx = std::clamp(static_cast<double>(x) + 0.5, 20.0, 40.0);
      auto const cy = std::clamp(static_cast<double>(y) + 0.5, 20.0, 30.0);
      auto const dx = static_cast<double>(x) + 0.5 - cx;
      auto const dy = static_cast<double>(y) + 0.5 - cy;
      if (dx * dx + dy * dy > 100.0 && covered(x, y)) {
        ++outside_hits;
      }
    }
  }
  check(outside_hits == 0, "rounded region: no pixel outside the corner circle is in it");
}

void test_layer_glass() {
  auto const panel_frames = [](context& ui, layer_options const& options, bool override_in_body) {
    ui.theme.fade_first_frame = false;
    for (auto i = 0; i < 3; ++i) {
      layer::apply_glass(ui.theme, options);
      ui.frame(0.1 * (i + 1), {200.0F, 100.0F}, 1.0F, [&] {
        if (override_in_body) {
          ui.theme.panel_blur = std::nullopt;
        }
        ui.panel({.id = "p", .width = px(80.0F), .height = px(40.0F)}, [] {});
      });
    }
  };
  {
    context plain;
    panel_frames(plain, layer_options{}, false);
    check(plain.draw_data().compositor_blurs().empty() && plain.draw_data().blurs().size() == 1U,
          "layer glass: no option, a panel keeps the in-surface blur");
  }
  {
    context glass;
    panel_frames(glass, layer_options{.blur = blur_style{.radius = 20.0F}, .panel_opacity = 0.4F}, false);
    check(glass.draw_data().compositor_blurs().size() == 1U && glass.draw_data().blurs().empty(),
          "layer glass: a panel asks the compositor, and has no in-surface blur");
    check(glass.theme.panel_blur && glass.theme.panel_blur->mode == blur_mode::compositor &&
            std::abs(glass.theme.panel_blur->radius - 20.0F) < 1e-6F,
          "layer glass: the mode is forced, the rest of the style is kept");
    check(std::abs(glass.theme.panel_opacity - 0.4F) < 1e-6F, "layer glass: the opacity");
  }
  {
    context forced;
    panel_frames(forced, layer_options{.blur = blur_style{.mode = blur_mode::z_order}}, false);
    check(forced.draw_data().compositor_blurs().size() == 1U, "layer glass: z_order in the option becomes compositor");
  }
  {
    theme t;
    auto const before = t.panel_opacity;
    layer::apply_glass(t, layer_options{.panel_opacity = std::numeric_limits<float>::quiet_NaN()});
    check(std::abs(t.panel_opacity - before) < 1e-9F, "layer glass: a NaN opacity is ignored");
    layer::apply_glass(t, layer_options{.panel_opacity = 7.0F});
    check(std::abs(t.panel_opacity - 1.0F) < 1e-9F, "layer glass: the opacity is clamped");
    layer::apply_glass(t, layer_options{.panel_opacity = -2.0F});
    check(std::abs(t.panel_opacity) < 1e-9F, "layer glass: the opacity is not below 0");
  }
  {
    context over;
    panel_frames(over, layer_options{.blur = blur_style{}}, true);
    check(over.draw_data().compositor_blurs().empty() && over.draw_data().blurs().empty(),
          "layer glass: the body can still change the theme");
  }
}

void test_pointer_regions() {
  context ui;
  ui.theme.fade_first_frame = false;
  for (auto i = 0; i < 3; ++i) {
    ui.frame(0.1 * (i + 1), {200.0F, 100.0F}, 1.0F, [&] {
      ui.row({.width = grow(), .height = px(40.0F), .gap = 10.0F}, [&] {
        ui.box({.width = px(30.0F), .height = px(20.0F), .fill = {1, 0, 0, 1}});
        ui.button("b", {.width = px(50.0F), .height = px(20.0F)});
      });
    });
  }
  std::vector<rect> regions;
  ui.host().pointer_regions(regions);
  check(regions.size() == 1U, "pointer regions: only the nodes that take the pointer");
  check(regions.size() == 1U && std::abs(regions[0].x - 40.0F) < 0.01F && std::abs(regions[0].w - 50.0F) < 0.01F &&
          std::abs(regions[0].h - 20.0F) < 0.01F,
        "pointer regions: the area of the button (after the box and the gap)");
}

}  // namespace

int main() {
  test_request_size();
  test_slide();
  test_region();
  test_compositor_blur();
  test_rounded_region();
  test_layer_glass();
  test_pointer_regions();
  if (g_failures == 0) {
    std::puts("layer tests passed");
  }
  return g_failures == 0 ? 0 : 1;
}

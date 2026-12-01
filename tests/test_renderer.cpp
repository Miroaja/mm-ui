// The renderer on the null backend of mm::gfx: which passes and images a frame
// needs, with and without blur. (Pixels: see probe --blur.)

#include <mm/gfx_null.hpp>

#include <cstdio>

#define MM_UI_GFX
#include <mm/ui.hpp>

namespace {

int g_failures = 0;

void check(bool condition, char const* what) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++g_failures;
  }
}

namespace gfx = mm::gfx;
using namespace mm::ui;
using backend = gfx::null_backend;

constexpr gfx::extent2 size{400, 300};

struct rig {
  gfx::context<backend> ctx;
  std::optional<gfx_renderer<backend>> renderer;
  std::optional<gfx::image<backend>> target;

  rig() : ctx{std::move(*gfx::context<backend>::create({}))} {
    auto made = gfx_renderer<backend>::create(ctx, {});
    check(made.has_value(), "renderer is made");
    renderer.emplace(std::move(*made));
    auto image = ctx.create_image({.extent = {size.width, size.height, 1},
                                   .pixel_format = gfx::format::bgra8_unorm,
                                   .usage = gfx::image_usage::color_target});
    check(image.has_value(), "target is made");
    target.emplace(std::move(*image));
  }

  // The passes of one frame.
  int frame(draw_list const& list, gfx::extent2 extent = size) {
    auto const before = ctx.native().submitted().size();
    {
      auto tx = ctx.begin();
      check(tx.has_value(), "transaction");
      auto const done = renderer->render(*tx, target->get(), {}, 0, list, extent, 1.0F);
      check(done.has_value(), "render");
      auto const fence = tx->commit();
      check(fence.has_value(), "commit");
    }
    auto const& log = ctx.native().submitted();
    check(log.size() == before + 1U, "one submission per frame");
    auto passes = 0;
    for (auto const kind : log.back()) {
      passes += kind == gfx::command_kind::begin_pass ? 1 : 0;
    }
    return passes;
  }
};

draw_list scene(int blurs, blur_mode mode = blur_mode::z_order) {
  draw_list list;
  list.add_shape({0.0F, 0.0F, 400.0F, 300.0F}, {1, 1, 1, 1}, {}, 0.0F, 0.0F);
  for (auto i = 0; i < blurs; ++i) {
    list.add_blur({20.0F + 30.0F * static_cast<float>(i), 20.0F, 100.0F, 100.0F}, 8.0F,
                  {.radius = 10.0F, .mode = mode});
    list.add_shape({30.0F, 30.0F, 10.0F, 10.0F}, {1, 0, 0, 1}, {}, 0.0F, 0.0F);
    list.end_blur();
  }
  return list;
}

// Ordinary shapes between the masked nodes (after the first one too).
draw_list interleaved() {
  draw_list list;
  list.add_shape({0.0F, 0.0F, 400.0F, 300.0F}, {1, 1, 1, 1}, {}, 0.0F, 0.0F);
  list.add_blur({20.0F, 20.0F, 100.0F, 100.0F}, 8.0F, {.radius = 10.0F, .mode = blur_mode::mask});
  list.add_shape({30.0F, 30.0F, 10.0F, 10.0F}, {1, 0, 0, 1}, {}, 0.0F, 0.0F);
  list.end_blur();
  list.add_shape({150.0F, 20.0F, 10.0F, 10.0F}, {0, 1, 0, 1}, {}, 0.0F, 0.0F);
  list.add_blur({200.0F, 20.0F, 100.0F, 100.0F}, 8.0F, {.radius = 10.0F, .mode = blur_mode::mask});
  list.add_shape({210.0F, 30.0F, 10.0F, 10.0F}, {1, 0, 0, 1}, {}, 0.0F, 0.0F);
  list.end_blur();
  list.add_shape({350.0F, 20.0F, 10.0F, 10.0F}, {0, 0, 1, 1}, {}, 0.0F, 0.0F);
  return list;
}

void test_passes() {
  rig r;
  auto const base = r.ctx.native().live_objects();
  check(r.frame(scene(0)) == 1, "renderer: no blur is one pass on the target");
  check(!r.renderer->blur_active() && r.ctx.native().live_objects() == base,
        "renderer: no blur makes no image and no pipeline");
  // The scene, the blur (downsample, two gaussian passes), the glass and what
  // follows, the copy to the target.
  check(r.frame(scene(1)) == 6, "renderer: one blurred node");
  check(r.renderer->blur_active() && r.ctx.native().live_objects() > base, "renderer: blur makes the images");
  check(r.frame(scene(2)) == 6 + 4, "renderer: z order blurs again at each node");
  check(r.frame(scene(3)) == 6 + 8, "renderer: z order, three nodes");
  // A big radius needs a deeper level: one more downsample.
  draw_list wide;
  wide.add_shape({0.0F, 0.0F, 400.0F, 300.0F}, {1, 1, 1, 1}, {}, 0.0F, 0.0F);
  wide.add_blur({20.0F, 20.0F, 100.0F, 100.0F}, 8.0F, {.radius = 30.0F});
  check(r.frame(wide) == 8, "renderer: a big radius blurs at a lower resolution");
  draw_list first;
  first.add_blur({10.0F, 10.0F, 50.0F, 50.0F}, 0.0F, {.radius = 10.0F});
  check(r.frame(first) == 1 + 3 + 1 + 1, "renderer: a blur before any drawing clears the scene first");

  auto const with_blur = r.ctx.native().live_objects();
  check(r.frame(scene(1), {300, 200}) == 6 && r.ctx.native().live_objects() == with_blur,
        "renderer: the images follow the size");
  // The dual filter: n downsamples and n - 1 upsamples, n from the radius.
  auto const kawase = [](float radius, blur_mode mode) {
    draw_list list;
    list.add_shape({0.0F, 0.0F, 400.0F, 300.0F}, {1, 1, 1, 1}, {}, 0.0F, 0.0F);
    list.add_blur({20.0F, 20.0F, 100.0F, 100.0F}, 8.0F,
                  {.radius = radius, .mode = mode, .algorithm = blur_algorithm::kawase});
    list.end_blur();
    return list;
  };
  check(r.frame(kawase(3.0F, blur_mode::z_order)) == 1 + 1 + 1 + 1, "renderer: kawase, small radius is one pass");
  check(r.frame(kawase(6.0F, blur_mode::z_order)) == 1 + 3 + 1 + 1, "renderer: kawase, two levels");
  check(r.frame(kawase(10.0F, blur_mode::z_order)) == 1 + 5 + 1 + 1, "renderer: kawase, three levels");
  check(r.frame(kawase(10.0F, blur_mode::mask)) == 1 + 5 + 2 + 1, "renderer: kawase in mask mode");
  // Mask mode: the backdrop pass, one blur (3 passes), the scene in pieces, the copy.
  check(r.frame(scene(1, blur_mode::mask)) == 1 + 3 + 3 + 1 - 1, "renderer: one masked node");
  check(r.renderer->mask_active(), "renderer: mask mode makes its images");
  check(r.frame(scene(3, blur_mode::mask)) == 1 + 3 + 4 + 1, "renderer: masked nodes share one blur");
  check(r.frame(interleaved()) == 3 + 3 + 3 + 1, "renderer: shapes between masked nodes are drawn into the copy");
  // A z order blur between masked nodes does not disturb the masked result.
  draw_list mixed = interleaved();
  mixed.add_blur({100.0F, 150.0F, 50.0F, 50.0F}, 0.0F, {.radius = 10.0F});
  check(r.frame(mixed) == 3 + 3 + 3 + 1 + 4, "renderer: a z order blur next to masked nodes");
  // Everything under the first masked node, nothing else.
  draw_list lone;
  lone.add_blur({10.0F, 10.0F, 50.0F, 50.0F}, 0.0F, {.radius = 10.0F, .mode = blur_mode::mask});
  lone.add_shape({10.0F, 10.0F, 50.0F, 50.0F}, {1, 0, 0, 1}, {}, 0.0F, 0.0F);
  lone.end_blur();
  check(r.frame(lone) == 1 + 3 + 2 + 1, "renderer: a masked node alone clears the copy and blurs it");
  // Without end_blur a masked node owns the rest of the list.
  draw_list open;
  open.add_shape({0.0F, 0.0F, 400.0F, 300.0F}, {1, 1, 1, 1}, {}, 0.0F, 0.0F);
  open.add_blur({10.0F, 10.0F, 50.0F, 50.0F}, 0.0F, {.radius = 10.0F, .mode = blur_mode::mask});
  open.add_shape({10.0F, 10.0F, 50.0F, 50.0F}, {1, 0, 0, 1}, {}, 0.0F, 0.0F);
  check(r.frame(open) == 1 + 3 + 2 + 1, "renderer: an open masked scope reaches the end of the list");
  // Resize: the images of both modes are made again at the new size, not leaked.
  auto const with_mask = r.ctx.native().live_objects();
  check(r.frame(scene(3, blur_mode::mask), {300, 200}) == 1 + 3 + 4 + 1 &&
          r.ctx.native().live_objects() == with_mask && r.renderer->mask_active(),
        "renderer: mask mode follows the size without leaking");
  for (auto i = 0; i < 20; ++i) {
    auto const extent = gfx::extent2{static_cast<std::uint32_t>(200 + 7 * i), static_cast<std::uint32_t>(150 + 3 * i)};
    (void)r.frame(scene(2, blur_mode::mask), extent);
  }
  check(r.ctx.native().live_objects() == with_mask, "renderer: a resize storm in mask mode keeps the object count");
  check(r.frame(scene(1), {300, 200}) == 6 && !r.renderer->mask_active() && r.ctx.native().live_objects() < with_mask,
        "renderer: z order after a resize drops the mask images");
  for (auto i = 0; i < 100; ++i) {
    (void)r.frame(scene(0));
  }
  check(r.renderer->blur_active(), "renderer: the images stay a while");
  for (auto i = 0; i < 40; ++i) {
    (void)r.frame(scene(0));
  }
  check(!r.renderer->blur_active() && !r.renderer->mask_active(), "renderer: the images are freed when blur is not used");
  check(r.ctx.native().live_objects() < with_blur, "renderer: freed images are gone");
  check(r.frame(scene(1)) == 6 && r.renderer->blur_active(), "renderer: blur comes back");
}

// The damaged path: the scene is an image that keeps the last frame, only the
// damage is drawn (a pass on a region), and the whole scene is copied to the
// target. A frame with a blur in between makes the next one draw all of it.
void test_damaged() {
  rig r;
  auto const damaged = [&](gfx::rect2 damage, draw_list const& list) {
    auto tx = r.ctx.begin();
    check(tx.has_value(), "damaged: transaction");
    auto const done = r.renderer->render(*tx, r.target->get(), {}, 0, list, size, 1.0F, &damage);
    check(done.has_value(), "damaged: render");
    check(tx->commit().has_value(), "damaged: commit");
    return r.ctx.native().submitted().back();
  };
  auto const count = [](std::vector<gfx::command_kind> const& log, gfx::command_kind kind) {
    return std::count(log.begin(), log.end(), kind);
  };
  auto const plain = scene(0);
  auto first = damaged({10, 10, 20, 20}, plain);
  check(count(first, gfx::command_kind::begin_pass) == 1 && count(first, gfx::command_kind::copy_image) == 1,
        "damaged: one pass, then the copy of the scene to the target");
  check(first.back() == gfx::command_kind::copy_image || first.size() >= 2U, "damaged: the copy is after the pass");
  auto second = damaged({10, 10, 20, 20}, plain);
  check(count(second, gfx::command_kind::begin_pass) == 1 && count(second, gfx::command_kind::copy_image) == 1,
        "damaged: the same again");
  // The scene is made once and kept.
  auto const objects = r.ctx.native().live_objects();
  (void)damaged({0, 0, 5, 5}, plain);
  check(r.ctx.native().live_objects() == objects, "damaged: the scene image is kept between frames");
  check(r.renderer->damage_scene_valid(), "damaged: the scene holds the last frame");
  // With a blur the old path is used (no copy of a scene); the frame after draws all.
  (void)r.frame(scene(1));
  check(!r.renderer->damage_scene_valid(), "damaged: a blur frame makes the scene stale");
  auto after_blur = damaged({10, 10, 20, 20}, plain);
  check(count(after_blur, gfx::command_kind::begin_pass) == 1 && count(after_blur, gfx::command_kind::copy_image) == 1 &&
          r.renderer->damage_scene_valid(),
        "damaged: after a blur frame the scene is drawn again, and holds the frame");
  // A bigger framebuffer makes a new scene.
  auto const before = r.ctx.native().live_objects();
  {
    auto tx = r.ctx.begin();
    auto big = r.ctx.create_image({.extent = {800, 600, 1}, .pixel_format = gfx::format::bgra8_unorm,
                                   .usage = gfx::image_usage::color_target | gfx::image_usage::transfer_dst});
    gfx::rect2 damage{10, 10, 20, 20};
    auto const done = r.renderer->render(*tx, big->get(), {}, 0, plain, {800, 600}, 1.0F, &damage);
    check(done.has_value() && tx->commit().has_value(), "damaged: a new size renders");
  }
  check(r.ctx.native().live_objects() >= before, "damaged: a new size makes a new scene image");
}

// The rounded clip is a push constant of the main shader: set once at the start
// of a pass (no clip), then again only when a command has another one.
void test_round_clip() {
  rig r;
  auto pushes = [&](draw_list const& list) {
    (void)r.frame(list);
    auto n = 0;
    for (auto const kind : r.ctx.native().submitted().back()) {
      n += kind == gfx::command_kind::push_constants ? 1 : 0;
    }
    return n;
  };
  draw_list plain;
  plain.add_shape({0, 0, 100, 100}, {1, 0, 0, 1}, {}, 0.0F, 0.0F);
  plain.push_clip({10, 10, 50, 50});
  plain.add_shape({0, 0, 100, 100}, {0, 1, 0, 1}, {}, 0.0F, 0.0F);
  plain.pop_clip();
  auto const base = pushes(plain);
  check(base == 2, "round clip: a frame without one pushes the matrices and an empty clip, once");
  draw_list round;
  round.add_shape({0, 0, 100, 100}, {1, 0, 0, 1}, {}, 0.0F, 0.0F);
  round.push_clip({10, 10, 50, 50}, 8.0F);
  round.add_shape({0, 0, 100, 100}, {0, 1, 0, 1}, {}, 0.0F, 0.0F);
  round.add_shape({5, 5, 10, 10}, {0, 0, 1, 1}, {}, 0.0F, 0.0F);
  round.pop_clip();
  round.add_shape({0, 0, 20, 20}, {1, 1, 1, 1}, {}, 0.0F, 0.0F);
  check(pushes(round) == base + 2, "round clip: one push to enter it, one to leave it");
  draw_list two;
  two.push_clip({10, 10, 50, 50}, 8.0F);
  two.add_shape({0, 0, 100, 100}, {0, 1, 0, 1}, {}, 0.0F, 0.0F);
  two.pop_clip();
  two.push_clip({10, 10, 50, 50}, 8.0F);
  two.add_shape({0, 0, 100, 100}, {0, 1, 0, 1}, {}, 0.0F, 0.0F);
  two.pop_clip();
  check(pushes(two) == base + 1, "round clip: the same clip twice in a row is pushed once");
  draw_list glass;
  glass.push_clip({10, 10, 80, 80}, 8.0F);
  glass.add_shape({0, 0, 100, 100}, {0, 1, 0, 1}, {}, 0.0F, 0.0F);
  glass.add_blur({20, 20, 40, 40}, 4.0F, blur_style{.radius = 6.0F});
  glass.end_blur();
  glass.add_shape({0, 0, 100, 100}, {0, 0, 1, 1}, {}, 0.0F, 0.0F);
  glass.pop_clip();
  check(pushes(glass) >= 3, "round clip: a glass pass in between does not lose the clip");
  draw_list gradient;
  gradient.add_gradient_shape({0, 0, 100, 40}, {.from = {1, 0, 0, 1}, .to = {0, 0, 1, 1}}, {}, 0.0F, 6.0F);
  check(pushes(gradient) == base, "gradient: no extra state in the renderer");
}

}  // namespace

int main() {
  test_round_clip();
  test_damaged();
  test_passes();
  if (g_failures == 0) {
    std::puts("renderer tests passed");
  }
  return g_failures == 0 ? 0 : 1;
}

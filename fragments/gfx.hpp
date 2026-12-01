#pragma once

// mm::ui renderer for mm::gfx. It works with any gfx backend. With MM_UI_GUI
// the Vulkan backend of <mm/gfx.hpp> is used. A test can include
// <mm/gfx_null.hpp> first and define MM_UI_GFX (internal, for tests).

#if !defined(MM_GFX_CORE_SPLICED)
#include <mm/gfx.hpp>
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <vector>

#include "draw.hpp"
#include "shaders.hpp"
#include "text.hpp"

namespace mm::ui {

// The GPU copy of a glyph atlas. One for the program: every window draws
// with it. sync() runs before the render pass (it records copies).
template <gfx::backend be> class atlas_texture {
public:
  template <class atlas_type>
  [[nodiscard]] gfx::result<void> sync(gfx::context<be>& ctx, gfx::transaction<be>& tx,
                                       atlas_type& atlas) {
    auto const width = static_cast<std::uint32_t>(atlas.width());
    auto const height = static_cast<std::uint32_t>(atlas.height());
    if (!_image.has_value() || atlas.generation() != _generation) {
      auto image = ctx.create_image({.extent = {width, height, 1},
                                     .pixel_format = gfx::format::rgba8_unorm,
                                     .usage = gfx::image_usage::sampled | gfx::image_usage::transfer_dst});
      if (!image) {
        return std::unexpected{image.error()};
      }
      _image.emplace(std::move(*image));  // gfx keeps the old image until the GPU is done with it
      _generation = atlas.generation();
      (void)atlas.take_dirty();
      tx.write_image({.dst = _image->get(), .extent = {width, height, 1}, .data = std::as_bytes(atlas.pixels())});
      return {};
    }
    auto const dirty = atlas.take_dirty();
    if (dirty.w <= 0 || dirty.h <= 0) {
      return {};
    }
    _rows.resize(static_cast<std::size_t>(dirty.w) * static_cast<std::size_t>(dirty.h) * 4U);
    for (auto row = 0; row < dirty.h; ++row) {
      auto const from = (static_cast<std::size_t>(dirty.y + row) * width + static_cast<std::size_t>(dirty.x)) * 4U;
      std::memcpy(_rows.data() + static_cast<std::size_t>(row) * static_cast<std::size_t>(dirty.w) * 4U,
                  atlas.pixels().data() + from, static_cast<std::size_t>(dirty.w) * 4U);
    }
    tx.write_image({.dst = _image->get(),
                    .image_offset = {dirty.x, dirty.y, 0},
                    .extent = {static_cast<std::uint32_t>(dirty.w), static_cast<std::uint32_t>(dirty.h), 1},
                    .data = std::as_bytes(std::span<std::uint8_t const>{_rows})});
    return {};
  }

  [[nodiscard]] typename be::image_handle handle() const {
    return _image.has_value() ? _image->get() : typename be::image_handle{};
  }

private:
  std::optional<gfx::image<be>> _image;
  std::uint64_t _generation{0};
  std::vector<std::uint8_t> _rows;
};

template <gfx::backend be> class gfx_renderer {
public:
  struct config {
    gfx::format target_format{gfx::format::bgra8_unorm};
    std::uint32_t frames_in_flight{2};
    std::uint32_t initial_instances{4096};
  };

  // What every renderer for one target format needs and never changes: the
  // pipeline, the white texel and its sampler. Windows share it (the buffers
  // that a frame writes stay with each renderer).
  struct resources {
    std::optional<gfx::image<be>> white;
    std::optional<gfx::sampler<be>> sampler;
    std::optional<gfx::graphics_pipeline<be>> pipeline;
    // Made when the first blurred node is drawn (see render()).
    std::optional<gfx::sampler<be>> linear;
    std::optional<gfx::graphics_pipeline<be>> blur_pipeline;
    std::optional<gfx::graphics_pipeline<be>> glass_pipeline;  // adds the glass
    std::optional<gfx::graphics_pipeline<be>> erase_pipeline;  // makes room for it
    std::optional<gfx::graphics_pipeline<be>> kawase_pipeline;  // made with the others
  };

  // The context must outlive the renderer and must not move.
  [[nodiscard]] static gfx::result<gfx_renderer> create(gfx::context<be>& ctx,
                                                        config const& cfg) {
    return create(ctx, nullptr, cfg);
  }

  // With `shared` from another renderer for the same target format, the
  // pipeline and the white texel are not made again. Null: make them.
  [[nodiscard]] static gfx::result<gfx_renderer> create(gfx::context<be>& ctx,
                                                        std::shared_ptr<resources> shared,
                                                        config const& cfg) {
    if (cfg.frames_in_flight == 0U || cfg.initial_instances == 0U ||
        cfg.target_format == gfx::format::undefined) {
      return gfx::fail(gfx::error_code::invalid_argument);
    }
    gfx_renderer self{ctx};
    self._format = cfg.target_format;
    auto const reuse = shared != nullptr;
    self._res = reuse ? std::move(shared) : std::make_shared<resources>();
    self._slots.resize(cfg.frames_in_flight);
    for (auto& slot : self._slots) {
      if (auto const grown = self._grow(slot, cfg.initial_instances, std::size_t{cfg.initial_instances} / 8U + 1U);
          !grown) {
        return std::unexpected{grown.error()};
      }
    }
    if (!reuse) {
      if (auto const white = self._create_white(); !white) {
        return std::unexpected{white.error()};
      }
      if (auto const pipeline = self._create_pipelines(cfg.target_format); !pipeline) {
        return std::unexpected{pipeline.error()};
      }
    }
    return self;
  }

  // For the next renderer of the same format.
  [[nodiscard]] std::shared_ptr<resources> shared_resources() const { return _res; }

  // Registers an image for draw commands. The caller keeps the image and the
  // sampler alive while the renderer uses them. The image must hold
  // premultiplied alpha. The result is a texture id for draw_list::add_quad.
  texture_id add_texture(typename be::image_handle image,
                         typename be::sampler_handle sampler) {
    _textures.push_back({image, sampler});
    return static_cast<texture_id>(_textures.size());
  }

  // The atlas image that `glyph_texture` quads sample (see atlas_texture).
  void set_glyph_image(typename be::image_handle image) { _glyph_image = image; }
  // The image atlas that `image_texture` quads sample.
  void set_image_image(typename be::image_handle image) { _image_image = image; }

  // Copies the draw list to the buffers of frame slot `slot` and records the
  // draws in `pass`. `slot` is the index from gfx::frame_ring::begin().
  // `framebuffer` is the target size in pixels. `scale` is pixels per
  // logical unit (the content scale of the window). Blur markers are
  // skipped (a pass cannot be split here): use render() for blur.
  [[nodiscard]] gfx::result<void> draw(gfx::render_pass<be>& pass,
                                       std::uint32_t slot, draw_list const& list,
                                       gfx::extent2 framebuffer, float scale) {
    if (slot >= _slots.size() || framebuffer.width == 0U ||
        framebuffer.height == 0U || !(scale > 0.0F)) {
      return gfx::fail(gfx::error_code::invalid_argument);
    }
    if (list.commands().empty()) {
      return {};
    }
    if (auto const uploaded = _upload(_slots[slot], list); !uploaded) {
      return uploaded;
    }
    return _record(pass, _slots[slot], list, 0U, list.commands().size(), framebuffer, scale, false);
  }

  // True when the scene of the damaged path holds the last frame (a frame
  // with a blur, or a new size, makes it false until the next whole redraw).
  [[nodiscard]] bool damage_scene_valid() const noexcept { return _damage_valid; }

  // One window frame: clears `target`, draws the list and presents nothing.
  // Without blur markers this is one pass on `target`. With them the scene is
  // drawn into an offscreen image of the window instead (made now, kept while
  // blur is used, freed after a while without it, and made again when the
  // framebuffer size changes). At each marker the pass ends, the scene so far
  // is blurred (downsampled, two gaussian passes) and drawn under the node,
  // cut to its shape, then the pass goes on. At the end the scene is copied
  // to `target`. The cost is only there while a node is blurred.
  [[nodiscard]] gfx::result<void> render(gfx::transaction<be>& tx, typename be::image_handle target,
                                         gfx::clear_color clear, std::uint32_t slot,
                                         draw_list const& list, gfx::extent2 framebuffer, float scale,
                                         gfx::rect2 const* damage = nullptr) {
    if (slot >= _slots.size() || framebuffer.width == 0U || framebuffer.height == 0U ||
        !(scale > 0.0F) || !gfx::detail::non_null(target)) {
      return gfx::fail(gfx::error_code::invalid_argument);
    }
    auto& s = _slots[slot];
    if (!list.commands().empty()) {
      if (auto const uploaded = _upload(s, list); !uploaded) {
        return uploaded;
      }
    }
    auto const commands = list.commands();
    if (list.blurs().empty()) {
      if (_targets.has_value() && ++_idle_frames > idle_limit) {
        _targets.reset();
      }
      _release_masks(false);
      if (damage != nullptr) {
        return _render_damaged(tx, target, clear, s, list, framebuffer, scale, *damage);
      }
      auto colors = std::array{gfx::color_attachment<be>{.target = target, .clear = clear}};
      auto pass = tx.begin_pass({.colors = colors, .area = framebuffer});
      if (commands.empty()) {
        return {};
      }
      return _record(pass, s, list, 0U, commands.size(), framebuffer, scale, false);
    }

    _idle_frames = 0;
    _damage_valid = false;  // the persistent scene of the damaged path is not drawn now
    if (auto const ready = _ensure_blur(framebuffer); !ready) {
      return ready;
    }
    auto const scene = _targets->scene->get();
    _blurred = {};
    _mask_blurred = {};
    if (auto const made = _prepare_masks(tx, s, list, clear, framebuffer, scale); !made) {
      return made;
    }
    auto first = true;
    std::size_t at = 0;
    if (commands.front().blur != 0U) {
      // Nothing is drawn before the first marker: the scene is the clear colour.
      auto colors = std::array{gfx::color_attachment<be>{.target = scene, .clear = clear}};
      auto const pass = tx.begin_pass({.colors = colors, .area = framebuffer});
      first = false;
    }
    while (at < commands.size()) {
      if (commands[at].blur != 0U) {
        auto const& blur = list.blurs()[commands[at].blur - 1U];
        if (blur.mode == blur_mode::z_order) {
          _blurred = _blur_scene(tx, blur.area, blur.radius, blur.algorithm, scene, _targets->level, _targets->temp, framebuffer, scale);
        }
      }
      auto end = at + 1U;
      while (end < commands.size() && commands[end].blur == 0U) {
        ++end;
      }
      auto colors = std::array{gfx::color_attachment<be>{
        .target = scene, .load = first ? gfx::load_op::clear : gfx::load_op::load, .clear = clear}};
      auto pass = tx.begin_pass({.colors = colors, .area = framebuffer});
      if (auto const done = _record(pass, s, list, at, end, framebuffer, scale, true); !done) {
        return done;
      }
      first = false;
      at = end;
    }
    _blit(tx, scene, target, framebuffer);
    return {};
  }

  // Memory of the blur: false while no blurred node was drawn lately.
  [[nodiscard]] bool blur_active() const noexcept { return _targets.has_value(); }
  // The same for the extra images of mask mode (the copy and its levels).
  [[nodiscard]] bool mask_active() const noexcept { return _mask.has_value(); }

private:
  struct push_data {
    std::array<float, 2> scale;
    std::array<float, 2> translate;
  };

  struct texture_entry {
    typename be::image_handle image;
    typename be::sampler_handle sampler;
  };

  struct slot_buffers {
    std::optional<gfx::buffer<be>> instances;  // storage buffer, slot 0
    std::optional<gfx::buffer<be>> styles;     // storage buffer, slot 1
    std::optional<gfx::mapping<be>> instance_map;
    std::optional<gfx::mapping<be>> style_map;
    std::size_t instance_capacity{0};
    std::size_t style_capacity{0};
  };

  // The rounded clip of the main fragment shader (push constant offset 32,
  // clear of the glass push): centre and half size in pixels, radius (0: none).
  struct clip_push {
    std::array<float, 4> box;
    float radius;
  };
  static constexpr std::uint32_t clip_push_offset = 32;

  struct glass_push {
    std::array<float, 2> scale;
    std::array<float, 2> translate;
    std::array<float, 2> inv_size;
  };

  struct blur_push {
    std::array<float, 2> step;
    float sigma;
    float taps;
  };

  // Pixels, half open.
  struct pixel_box {
    std::int32_t x0{0};
    std::int32_t y0{0};
    std::int32_t x1{0};
    std::int32_t y1{0};
  };

  static constexpr std::uint32_t max_levels = 6;  // the gaussian uses 3, the dual filter up to 6

  // The offscreen images of the blur: the scene, and per level (half, quarter
  // and eighth of the size) an image to downsample into and a second one for
  // the two gaussian passes.
  using level_images = std::array<std::optional<gfx::image<be>>, max_levels>;

  struct blur_targets {
    gfx::extent2 extent{};
    std::optional<gfx::image<be>> scene;
    level_images level;
    level_images temp;
  };

  // Mask mode: the scene without the masked nodes, and its own levels (a
  // z order blur between masked nodes must not overwrite the result).
  struct mask_targets {
    gfx::extent2 extent{};
    std::optional<gfx::image<be>> backdrop;
    level_images level;
    level_images temp;
  };

  struct scope {
    std::size_t begin;
    std::size_t end;
  };

  enum class blend_kind : std::uint8_t { none, over, add, erase };

  static constexpr std::uint32_t idle_limit = 120;  // frames without blur before the images go

  explicit gfx_renderer(gfx::context<be>& ctx) : _ctx{&ctx} {}

  [[nodiscard]] static gfx::extent2 level_extent(gfx::extent2 e, std::uint32_t level) {
    auto const shrink = [level](std::uint32_t v) { return std::max(1U, (v + (1U << level) - 1U) >> level); };
    return {shrink(e.width), shrink(e.height)};
  }

  gfx::result<void> _upload(slot_buffers& s, draw_list const& list) {
    if (auto const grown = _grow(s, list.instances().size(), list.styles().size()); !grown) {
      return grown;
    }
    std::memcpy(s.instance_map->bytes().data(), list.instances().data(), list.instances().size_bytes());
    std::memcpy(s.style_map->bytes().data(), list.styles().data(), list.styles().size_bytes());
    return {};
  }

  // Records commands [from, to). A blur marker draws the node shape with the
  // result of the last blur (`blurs` is true), or is skipped.
  // `region`: the pass draws only there (its render area): every scissor is
  // cut to it, the pass must not draw outside it.
  gfx::result<void> _record(gfx::render_pass<be>& pass, slot_buffers& s, draw_list const& list,
                            std::size_t from, std::size_t to, gfx::extent2 framebuffer, float scale,
                            bool blurs, gfx::rect2 const* region = nullptr) {
    auto const width = static_cast<float>(framebuffer.width);
    auto const height = static_cast<float>(framebuffer.height);
    push_data const constants{{2.0F * scale / width, 2.0F * scale / height}, {-1.0F, -1.0F}};
    auto const bind_main = [&] {
      pass.bind_pipeline(_res->pipeline->get())
        .bind_buffer({.slot = 0, .binding_type = gfx::binding_kind::storage_buffer, .buffer = s.instances->get(),
                      .size = list.instances().size_bytes()})
        .bind_buffer({.slot = 1, .binding_type = gfx::binding_kind::storage_buffer, .buffer = s.styles->get(),
                      .size = list.styles().size_bytes()})
        .set_viewport({.area = {.width = width, .height = height}})
        .push(constants)
        .push(clip_push{{0.0F, 0.0F, 0.0F, 0.0F}, 0.0F}, clip_push_offset);
    };
    bind_main();
    clip_push shown_clip{{0.0F, 0.0F, 0.0F, 0.0F}, 0.0F};
    auto glass_bound = false;
    for (auto n = from; n < to; ++n) {
      auto const& command = list.commands()[n];
      auto const left = region != nullptr ? static_cast<float>(region->x) : 0.0F;
      auto const top = region != nullptr ? static_cast<float>(region->y) : 0.0F;
      auto const right = region != nullptr ? static_cast<float>(region->x) + static_cast<float>(region->width) : width;
      auto const bottom = region != nullptr ? static_cast<float>(region->y) + static_cast<float>(region->height) : height;
      auto const x0 = std::clamp(std::floor(command.clip.x * scale), left, right);
      auto const y0 = std::clamp(std::floor(command.clip.y * scale), top, bottom);
      auto const x1 = std::clamp(std::ceil(command.clip.right() * scale), left, right);
      auto const y1 = std::clamp(std::ceil(command.clip.bottom() * scale), top, bottom);
      if (!(x1 > x0) || !(y1 > y0)) {
        continue;
      }
      auto const scissor = gfx::set_scissor_cmd{
        .area = {.x = static_cast<std::int32_t>(x0), .y = static_cast<std::int32_t>(y0),
                 .width = static_cast<std::uint32_t>(x1 - x0), .height = static_cast<std::uint32_t>(y1 - y0)}};
      if (command.blur != 0U) {
        auto const masked = list.blurs()[command.blur - 1U].mode == blur_mode::mask;
        auto const image = masked ? _mask_blurred : _blurred;
        if (!blurs || !_targets.has_value() || !gfx::detail::non_null(image)) {
          continue;
        }
        // The glass replaces what is under it: first the scene is cleared
        // where the glass covers it, then the glass is added. (Blending the
        // glass over the scene would leave the sharp scene in a transparent
        // window.)
        auto const glass = glass_push{constants.scale, constants.translate, {1.0F / width, 1.0F / height}};
        pass.bind_pipeline(_res->erase_pipeline->get())
          .push(glass)
          .set_scissor(scissor)
          .draw({.vertex_count = 6, .instance_count = command.count, .first_instance = command.first});
        pass.bind_pipeline(_res->glass_pipeline->get())
          .push(glass)
          .bind_image({.slot = 0, .image = image, .sampler = _res->linear->get()})
          .draw({.vertex_count = 6, .instance_count = command.count, .first_instance = command.first});
        glass_bound = true;
        continue;
      }
      if (glass_bound) {
        pass.bind_pipeline(_res->pipeline->get());
        glass_bound = false;
      }
      typename be::image_handle image{};
      typename be::sampler_handle sampler{};
      if (command.texture == white_texture) {
        image = _res->white->get();
        sampler = _res->sampler->get();
      } else if (command.texture == glyph_texture) {
        if (!gfx::detail::non_null(_glyph_image)) {
          continue;  // no atlas yet
        }
        image = _glyph_image;
        sampler = _res->sampler->get();
      } else if (command.texture == image_texture) {
        if (!gfx::detail::non_null(_image_image)) {
          continue;
        }
        image = _image_image;
        sampler = _res->sampler->get();
      } else if (command.texture <= _textures.size()) {
        auto const& entry = _textures[command.texture - 1U];
        image = entry.image;
        sampler = entry.sampler;
      } else {
        return gfx::fail(gfx::error_code::invalid_argument);
      }
      clip_push const wanted_clip =
        command.round_radius > 0.0F
          ? clip_push{{(command.round_box.x + command.round_box.w * 0.5F) * scale,
                       (command.round_box.y + command.round_box.h * 0.5F) * scale,
                       command.round_box.w * 0.5F * scale, command.round_box.h * 0.5F * scale},
                      command.round_radius * scale}
          : clip_push{{0.0F, 0.0F, 0.0F, 0.0F}, 0.0F};
      if (std::memcmp(&wanted_clip, &shown_clip, sizeof(clip_push)) != 0) {
        pass.push(wanted_clip, clip_push_offset);
        shown_clip = wanted_clip;
      }
      pass.set_scissor(scissor)
        .bind_image({.slot = 0, .image = image, .sampler = sampler})
        .draw({.vertex_count = 6, .instance_count = command.count, .first_instance = command.first});
    }
    return {};
  }

  // Draws only `damage` of the persistent scene (an image of the window that
  // keeps the last frame), then copies the whole scene to the target: the
  // images of a swapchain take turns, so each must hold the whole frame, and
  // only the presentation is told what changed. The scene is drawn whole when
  // it is new, or was not drawn in the last frame (a blur frame in between).
  gfx::result<void> _render_damaged(gfx::transaction<be>& tx, typename be::image_handle target,
                                    gfx::clear_color clear, slot_buffers& s, draw_list const& list,
                                    gfx::extent2 framebuffer, float scale, gfx::rect2 damage) {
    if (!_damage_scene.has_value() || _damage_extent.width != framebuffer.width ||
        _damage_extent.height != framebuffer.height) {
      auto image = _ctx->create_image({.extent = {framebuffer.width, framebuffer.height, 1},
                                       .pixel_format = _format,
                                       .usage = gfx::image_usage::color_target | gfx::image_usage::transfer_src});
      if (!image) {
        return std::unexpected{image.error()};
      }
      _damage_scene.emplace(std::move(*image));
      _damage_extent = framebuffer;
      _damage_valid = false;
    }
    auto const whole = gfx::rect2{0, 0, framebuffer.width, framebuffer.height};
    // Cut to the image; nothing left means the whole.
    auto const x0 = std::max(damage.x, 0);
    auto const y0 = std::max(damage.y, 0);
    auto const x1 = std::min<std::int64_t>(std::int64_t{damage.x} + damage.width, framebuffer.width);
    auto const y1 = std::min<std::int64_t>(std::int64_t{damage.y} + damage.height, framebuffer.height);
    auto region = whole;
    if (_damage_valid && x1 > x0 && y1 > y0) {
      region = {x0, y0, static_cast<std::uint32_t>(x1 - x0), static_cast<std::uint32_t>(y1 - y0)};
    }
    auto const partial = region.x != 0 || region.y != 0 || region.width != framebuffer.width ||
                         region.height != framebuffer.height;
    {
      auto colors = std::array{gfx::color_attachment<be>{.target = _damage_scene->get(), .clear = clear}};
      auto pass = tx.begin_pass({.colors = colors, .area = framebuffer,
                                 .region = partial ? std::optional<gfx::rect2>{region} : std::nullopt});
      if (!list.commands().empty()) {
        if (auto const done = _record(pass, s, list, 0U, list.commands().size(), framebuffer, scale, false,
                                      partial ? &region : nullptr);
            !done) {
          return done;
        }
      }
    }
    _damage_valid = true;
    tx.copy_image({.src = _damage_scene->get(), .dst = target, .extent = {framebuffer.width, framebuffer.height, 1}});
    return {};
  }

  gfx::result<void> _make_image(std::optional<gfx::image<be>>& out, gfx::extent2 extent) {
    auto image = _ctx->create_image({.extent = {extent.width, extent.height, 1},
                                     .pixel_format = _format,
                                     .usage = gfx::image_usage::color_target | gfx::image_usage::sampled});
    if (!image) {
      return std::unexpected{image.error()};
    }
    out.emplace(std::move(*image));
    return {};
  }

  gfx::result<void> _make_levels(level_images& levels, level_images& temps, gfx::extent2 framebuffer) {
    for (std::uint32_t level = 0; level < max_levels; ++level) {
      auto const size = level_extent(framebuffer, level + 1U);
      if (auto const made = _make_image(levels[level], size); !made) {
        return made;
      }
      if (auto const made = _make_image(temps[level], size); !made) {
        return made;
      }
    }
    return {};
  }

  // The pipelines and the images of the blur, made when a blurred node first
  // shows, and again when the size changes.
  gfx::result<void> _ensure_blur(gfx::extent2 framebuffer) {
    if (!_res->blur_pipeline.has_value()) {
      auto sampler = _ctx->create_sampler({.address_u = gfx::address_mode::clamp_to_edge,
                                           .address_v = gfx::address_mode::clamp_to_edge,
                                           .address_w = gfx::address_mode::clamp_to_edge});
      if (!sampler) {
        return std::unexpected{sampler.error()};
      }
      if (auto const made = _create_blur_pipelines(); !made) {
        return made;
      }
      _res->linear.emplace(std::move(*sampler));
    }
    if (_targets.has_value() && _targets->extent.width == framebuffer.width &&
        _targets->extent.height == framebuffer.height) {
      return {};
    }
    _targets.reset();
    _mask.reset();
    blur_targets targets;
    targets.extent = framebuffer;
    if (auto const made = _make_image(targets.scene, framebuffer); !made) {
      return made;
    }
    if (auto const made = _make_levels(targets.level, targets.temp, framebuffer); !made) {
      return made;
    }
    _targets.emplace(std::move(targets));
    _blurred = {};
    _mask_blurred = {};
    return {};
  }

  // Frees the images of mask mode after a while without a masked node
  // (`used`: this frame had one).
  void _release_masks(bool used) {
    if (used) {
      _mask_idle = 0;
    } else if (_mask.has_value() && ++_mask_idle > idle_limit) {
      _mask.reset();
    }
  }

  gfx::result<void> _ensure_mask(gfx::extent2 framebuffer) {
    if (_mask.has_value() && _mask->extent.width == framebuffer.width &&
        _mask->extent.height == framebuffer.height) {
      return {};
    }
    _mask.reset();
    mask_targets targets;
    targets.extent = framebuffer;
    if (auto const made = _make_image(targets.backdrop, framebuffer); !made) {
      return made;
    }
    if (auto const made = _make_levels(targets.level, targets.temp, framebuffer); !made) {
      return made;
    }
    _mask.emplace(std::move(targets));
    return {};
  }

  // Mask mode: draws the scene without the masked nodes into the backdrop
  // image and blurs it once, over the union of the masked nodes, with the
  // biggest masked radius. Nothing happens without a masked node.
  gfx::result<void> _prepare_masks(gfx::transaction<be>& tx, slot_buffers& s, draw_list const& list,
                                   gfx::clear_color clear, gfx::extent2 framebuffer, float scale) {
    _scopes.clear();
    auto const commands = list.commands();
    rect region{};
    auto radius = 0.0F;
    auto algorithm = blur_algorithm::gaussian;
    auto have_algorithm = false;
    auto skip_to = std::size_t{0};
    for (std::size_t n = 0; n < commands.size(); ++n) {
      if (commands[n].blur == 0U) {
        continue;
      }
      auto const& blur = list.blurs()[commands[n].blur - 1U];
      if (blur.mode != blur_mode::mask) {
        continue;
      }
      region = region.w > 0.0F ? unite(region, blur.area) : blur.area;
      radius = std::max(radius, blur.radius);
      if (!have_algorithm) {
        algorithm = blur.algorithm;
        have_algorithm = true;
      }
      if (n >= skip_to) {  // a masked node inside another one is in its scope
        skip_to = std::min<std::size_t>(blur.scope_end, commands.size());
        _scopes.push_back({n, skip_to});
      }
    }
    _release_masks(!_scopes.empty());
    if (_scopes.empty()) {
      return {};
    }
    if (auto const ready = _ensure_mask(framebuffer); !ready) {
      return ready;
    }
    auto const backdrop = _mask->backdrop->get();
    auto cursor = std::size_t{0};
    auto first = true;
    auto const draw_range = [&](std::size_t to) -> gfx::result<void> {
      if (!first && to <= cursor) {
        return {};
      }
      auto colors = std::array{gfx::color_attachment<be>{
        .target = backdrop, .load = first ? gfx::load_op::clear : gfx::load_op::load, .clear = clear}};
      auto pass = tx.begin_pass({.colors = colors, .area = framebuffer});
      first = false;
      if (to <= cursor) {
        return {};
      }
      return _record(pass, s, list, cursor, to, framebuffer, scale, false);
    };
    for (auto const& range : _scopes) {
      if (auto const done = draw_range(range.begin); !done) {
        return done;
      }
      cursor = range.end;
    }
    if (auto const done = draw_range(commands.size()); !done) {
      return done;
    }
    _mask_blurred = _blur_scene(tx, region, radius, algorithm, backdrop, _mask->level, _mask->temp, framebuffer, scale);
    return {};
  }

  // The pixels that a rectangle covers, inside the framebuffer.
  [[nodiscard]] static pixel_box node_box(rect area, gfx::extent2 fb, float scale) {
    auto const clamp_px = [](float v, std::uint32_t limit) {
      return static_cast<std::int32_t>(std::clamp(v, 0.0F, static_cast<float>(limit)));
    };
    return {clamp_px(std::floor(area.x * scale), fb.width), clamp_px(std::floor(area.y * scale), fb.height),
            clamp_px(std::ceil(area.right() * scale), fb.width), clamp_px(std::ceil(area.bottom() * scale), fb.height)};
  }

  [[nodiscard]] static pixel_box grow_box(pixel_box b, std::int32_t dx, std::int32_t dy, gfx::extent2 fb) {
    return {std::max(b.x0 - dx, 0), std::max(b.y0 - dy, 0),
            std::min(b.x1 + dx, static_cast<std::int32_t>(fb.width)),
            std::min(b.y1 + dy, static_cast<std::int32_t>(fb.height))};
  }

  // A pixel box scaled down to a level, grown by `pad` texels of that level.
  [[nodiscard]] static pixel_box to_level(pixel_box b, std::uint32_t level, std::int32_t pad, gfx::extent2 size) {
    auto const down = [level](std::int32_t v, bool up) {
      auto const unit = std::int32_t{1} << level;
      return up ? (v + unit - 1) / unit : v / unit;  // v is not negative here
    };
    return {std::clamp(down(b.x0, false) - pad, 0, static_cast<std::int32_t>(size.width)),
            std::clamp(down(b.y0, false) - pad, 0, static_cast<std::int32_t>(size.height)),
            std::clamp(down(b.x1, true) + pad, 0, static_cast<std::int32_t>(size.width)),
            std::clamp(down(b.y1, true) + pad, 0, static_cast<std::int32_t>(size.height))};
  }

  void _filter_pass(gfx::transaction<be>& tx, typename be::image_handle dst, gfx::extent2 dst_size,
                    typename be::image_handle src, pixel_box box, blur_push const& constants,
                    typename be::graphics_pipeline_handle pipeline = {}) {
    if (box.x1 <= box.x0 || box.y1 <= box.y0) {
      return;
    }
    auto colors = std::array{gfx::color_attachment<be>{
      .target = dst, .load = gfx::load_op::dont_care}};
    auto pass = tx.begin_pass({.colors = colors, .area = dst_size});
    pass.bind_pipeline(gfx::detail::non_null(pipeline) ? pipeline : _res->blur_pipeline->get())
      .set_viewport({.area = {.width = static_cast<float>(dst_size.width),
                              .height = static_cast<float>(dst_size.height)}})
      .set_scissor({.area = {.x = box.x0, .y = box.y0,
                             .width = static_cast<std::uint32_t>(box.x1 - box.x0),
                             .height = static_cast<std::uint32_t>(box.y1 - box.y0)}})
      .bind_image({.slot = 0, .image = src, .sampler = _res->linear->get()})
      .push(constants)
      .draw({.vertex_count = 3});
  }

  // Blurs `source` over `area` (downsample, two gaussian passes) with the
  // given level and temporary images. Returns the image that holds the result.
  typename be::image_handle _blur_scene(gfx::transaction<be>& tx, rect area, float radius,
                                        blur_algorithm algorithm, typename be::image_handle source, level_images& levels,
                                        level_images& temps, gfx::extent2 fb, float scale) {
    auto const sigma_px = std::min(radius * scale, 96.0F);
    if (algorithm == blur_algorithm::kawase) {
      return _kawase_scene(tx, area, sigma_px, source, levels, temps, fb, scale);
    }
    std::uint32_t level = 1;
    while (level < 3U && sigma_px / static_cast<float>(1U << level) > 6.0F) {
      ++level;
    }
    auto const sigma = std::max(sigma_px / static_cast<float>(1U << level), 0.3F);
    auto const taps = static_cast<std::int32_t>(std::ceil(sigma * 3.0F));
    auto const node = node_box(area, fb, scale);
    auto const reach = (taps + 2) << level;
    auto const grown = [&](std::int32_t dx, std::int32_t dy) { return grow_box(node, dx, dy, fb); };
    auto src = source;
    for (std::uint32_t k = 1; k <= level; ++k) {
      auto const size = level_extent(fb, k);
      auto const dst = levels[k - 1U]->get();
      _filter_pass(tx, dst, size, src, to_level(grown(reach, reach), k, 1, size), {{0.0F, 0.0F}, 1.0F, 0.0F});
      src = dst;
    }
    auto const size = level_extent(fb, level);
    auto const texel_x = 1.0F / static_cast<float>(size.width);
    auto const texel_y = 1.0F / static_cast<float>(size.height);
    auto const tap_count = static_cast<float>(taps);
    auto const temp = temps[level - 1U]->get();
    _filter_pass(tx, temp, size, src, to_level(grown(0, reach), level, 1, size),
                 {{texel_x, 0.0F}, sigma, tap_count});
    _filter_pass(tx, src, size, temp, to_level(node, level, 1, size), {{0.0F, texel_y}, sigma, tap_count});
    return src;
  }

  // Dual filter: n downsamples (half, quarter, ...) and n - 1 upsamples back
  // to the half size image. n is the nearest to sigma = 1.2 * 2^n pixels
  // (measured against the gaussian on stripes).
  typename be::image_handle _kawase_scene(gfx::transaction<be>& tx, rect area, float sigma_px,
                                          typename be::image_handle source, level_images& levels,
                                          level_images& temps, gfx::extent2 fb, float scale) {
    std::uint32_t n = 1;
    while (n < max_levels && sigma_px > 1.7F * static_cast<float>(1U << n)) {
      ++n;
    }
    auto const node = node_box(area, fb, scale);
    auto const grown = [&](std::int32_t d) { return grow_box(node, d, d, fb); };
    auto const reach = static_cast<std::int32_t>(3U << (n + 1U));
    auto src = source;
    auto src_size = fb;
    for (std::uint32_t k = 1; k <= n; ++k) {
      auto const size = level_extent(fb, k);
      auto const dst = levels[k - 1U]->get();
      _kawase_pass(tx, dst, size, src, src_size, to_level(grown(reach), k, 1, size), 0.0F);
      src = dst;
      src_size = size;
    }
    for (std::uint32_t k = n; k > 1U; --k) {
      auto const size = level_extent(fb, k - 1U);
      auto const dst = temps[k - 2U]->get();
      auto const box = to_level(k == 2U ? grown(0) : grown(reach >> (n - k + 1U)), k - 1U, 1, size);
      _kawase_pass(tx, dst, size, src, src_size, box, 1.0F);
      src = dst;
      src_size = size;
    }
    return src;
  }

  void _kawase_pass(gfx::transaction<be>& tx, typename be::image_handle dst, gfx::extent2 dst_size,
                    typename be::image_handle src, gfx::extent2 src_size, pixel_box box, float up) {
    _filter_pass(tx, dst, dst_size, src, box,
                 {{0.5F / static_cast<float>(src_size.width), 0.5F / static_cast<float>(src_size.height)}, 0.0F, up},
                 _res->kawase_pipeline->get());
  }

  // The scene to the target (same size, a plain copy through the filter shader).
  void _blit(gfx::transaction<be>& tx, typename be::image_handle scene, typename be::image_handle target,
             gfx::extent2 fb) {
    _filter_pass(tx, target, fb, scene,
                 {0, 0, static_cast<std::int32_t>(fb.width), static_cast<std::int32_t>(fb.height)},
                 {{0.0F, 0.0F}, 1.0F, 0.0F});
  }

  // Makes the buffers of one slot big enough. The old buffer is destroyed
  // when it is replaced. gfx delays the destruction until the GPU is done.
  gfx::result<void> _grow(slot_buffers& s, std::size_t instances, std::size_t styles) {
    auto const grow = [this](std::optional<gfx::buffer<be>>& buffer, std::optional<gfx::mapping<be>>& map,
                             std::size_t& capacity, std::size_t wanted, std::size_t item) -> gfx::result<void> {
      if (wanted <= capacity) {
        return {};
      }
      auto const bigger = std::max(wanted, capacity * 2U);
      auto created = _ctx->create_buffer({.size = bigger * item,
                                          .usage = gfx::buffer_usage::storage,
                                          .memory = gfx::memory_kind::host_visible});
      if (!created) {
        return std::unexpected{created.error()};
      }
      map.reset();
      buffer.reset();
      buffer.emplace(std::move(*created));
      auto mapped = _ctx->map(*buffer);
      if (!mapped) {
        return std::unexpected{mapped.error()};
      }
      map.emplace(std::move(*mapped));
      capacity = bigger;
      return {};
    };
    if (auto const made = grow(s.instances, s.instance_map, s.instance_capacity, instances, sizeof(instance)); !made) {
      return made;
    }
    return grow(s.styles, s.style_map, s.style_capacity, styles, sizeof(style_record));
  }

  gfx::result<void> _create_white() {
    auto image = _ctx->create_image({.extent = {1, 1, 1},
                                     .pixel_format = gfx::format::rgba8_unorm,
                                     .usage = gfx::image_usage::sampled |
                                              gfx::image_usage::transfer_dst});
    if (!image) {
      return std::unexpected{image.error()};
    }
    auto sampler = _ctx->create_sampler({.min_filter = gfx::filter::nearest,
                                         .mag_filter = gfx::filter::nearest,
                                         .mip_filter = gfx::filter::nearest,
                                         .address_u = gfx::address_mode::clamp_to_edge,
                                         .address_v = gfx::address_mode::clamp_to_edge,
                                         .address_w = gfx::address_mode::clamp_to_edge});
    if (!sampler) {
      return std::unexpected{sampler.error()};
    }
    auto tx = _ctx->begin();
    if (!tx) {
      return std::unexpected{tx.error()};
    }
    constexpr std::array<std::uint8_t, 4> texel{255, 255, 255, 255};
    tx->write_image({.dst = image->get(),
                     .extent = {1, 1, 1},
                     .data = std::as_bytes(std::span{texel})});
    auto fence = tx->commit();
    if (!fence) {
      return std::unexpected{fence.error()};
    }
    auto const waited = _ctx->wait(*fence, std::chrono::seconds{5});
    if (!waited) {
      return std::unexpected{waited.error()};
    }
    if (*waited != gfx::wait_status::signaled) {
      return gfx::fail(gfx::error_code::timeout);
    }
    _res->white.emplace(std::move(*image));
    _res->sampler.emplace(std::move(*sampler));
    return {};
  }

  // A pipeline without vertex attributes: the shape shader reads instances
  // and styles from storage buffers, the others make a full screen triangle.
  // Blending is premultiplied.
  gfx::result<gfx::graphics_pipeline<be>> _make_pipeline(std::span<std::uint32_t const> vertex_code,
                                                         std::span<std::uint32_t const> fragment_code,
                                                         blend_kind blend) {
    auto vertex_shader = _ctx->create_shader(
      {.stage = gfx::shader_stage::vertex, .code = std::as_bytes(vertex_code)});
    if (!vertex_shader) {
      return std::unexpected{vertex_shader.error()};
    }
    auto fragment_shader = _ctx->create_shader(
      {.stage = gfx::shader_stage::fragment, .code = std::as_bytes(fragment_code)});
    if (!fragment_shader) {
      return std::unexpected{fragment_shader.error()};
    }
    gfx::blend_state state{.enabled = blend != blend_kind::none,
                           .src_color = gfx::blend_factor::one,
                           .dst_color = gfx::blend_factor::one_minus_src_alpha,
                           .src_alpha = gfx::blend_factor::one,
                           .dst_alpha = gfx::blend_factor::one_minus_src_alpha};
    if (blend == blend_kind::add) {
      state.dst_color = state.dst_alpha = gfx::blend_factor::one;
    } else if (blend == blend_kind::erase) {
      state.src_color = state.src_alpha = gfx::blend_factor::zero;
    }
    auto const targets = std::array{gfx::color_target_desc{.pixel_format = _format, .blend = state}};
    return _ctx->create_graphics_pipeline(
      {.vertex_shader = vertex_shader->get(),
       .fragment_shader = fragment_shader->get(),
       .cull = gfx::cull_mode::none,
       .color_targets = targets});
  }

  gfx::result<void> _make_pipeline_into(std::optional<gfx::graphics_pipeline<be>>& out,
                                        std::span<std::uint32_t const> vertex_code,
                                        std::span<std::uint32_t const> fragment_code, blend_kind blend) {
    auto pipeline = _make_pipeline(vertex_code, fragment_code, blend);
    if (!pipeline) {
      return std::unexpected{pipeline.error()};
    }
    out.emplace(std::move(*pipeline));
    return {};
  }

  gfx::result<void> _create_pipelines(gfx::format target_format) {
    _format = target_format;
    return _make_pipeline_into(_res->pipeline, shaders::vertex_spirv, shaders::fragment_spirv, blend_kind::over);
  }

  // `blur_pipeline` goes last: it tells that all four exist.
  gfx::result<void> _create_blur_pipelines() {
    if (auto const made = _make_pipeline_into(_res->kawase_pipeline, shaders::fullscreen_vertex_spirv,
                                              shaders::kawase_fragment_spirv, blend_kind::none);
        !made) {
      return made;
    }
    if (auto const made = _make_pipeline_into(_res->erase_pipeline, shaders::vertex_spirv,
                                              shaders::glass_erase_fragment_spirv, blend_kind::erase);
        !made) {
      return made;
    }
    if (auto const made = _make_pipeline_into(_res->glass_pipeline, shaders::vertex_spirv,
                                              shaders::glass_fragment_spirv, blend_kind::add);
        !made) {
      return made;
    }
    return _make_pipeline_into(_res->blur_pipeline, shaders::fullscreen_vertex_spirv,
                               shaders::blur_fragment_spirv, blend_kind::none);
  }

  gfx::context<be>* _ctx;
  std::vector<slot_buffers> _slots;
  std::vector<texture_entry> _textures;
  std::shared_ptr<resources> _res;
  typename be::image_handle _glyph_image{};
  typename be::image_handle _image_image{};
  gfx::format _format{gfx::format::bgra8_unorm};
  std::optional<blur_targets> _targets;
  std::optional<gfx::image<be>> _damage_scene;  // the last frame, for the damaged path
  gfx::extent2 _damage_extent{};
  bool _damage_valid{false};  // _damage_scene holds the last frame
  std::uint32_t _idle_frames{0};
  typename be::image_handle _blurred{};  // the result of the last blur
  std::optional<mask_targets> _mask;
  std::uint32_t _mask_idle{0};
  typename be::image_handle _mask_blurred{};  // the one blur of the masked nodes
  std::vector<scope> _scopes;
};

}  // namespace mm::ui

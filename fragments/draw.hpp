#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <numbers>
#include <optional>
#include <span>
#include <vector>

#include "math.hpp"

namespace mm::ui {

// Shapes are instances. One instance is 32 bytes: a rectangle, an index into
// the style table of the draw list, and (textured quads) two texture
// coordinates. The vertex shader makes the six vertices of the quad from
// gl_VertexIndex and reads the instance and its style from storage buffers;
// `expand` below is the same computation on the CPU (tests, tools).
//   Shape (rounded box, shadow, blur marker): `area` is the box itself. The
//   quad is the box grown by the anti-aliasing margin (1 unit; a shadow grows
//   it by 1.2 times its blur distance). Radius and border come from the style.
//   Textured quad: `style.radius` < 0. `area` is the quad, `uv0` and `uv1`
//   are the texture coordinates of its top left and bottom right corner
//   (unorm16 pairs, so the range is 0 to 1), `style.fill` is the tint.
// A style is what many shapes share: most widgets of a row have the same one.
// The clip is not in the instance: it is the scissor of the command. A
// rounded clip is data of the command too (`draw_command::round_box`).
//   Gradient box: `reserved` has `gradient_flag`. `style.fill` is the colour at
//   the start, `uv0` the colour at the end (premultiplied RGBA8), `uv1` the
//   colour of the middle stop (`gradient_mid_flag`; its place is in bits 8 to
//   15 of `reserved`, unorm8), the angle is in bits 16 to 31 (unorm16 of a
//   turn). The colours are mixed premultiplied, so they stay correct.
// Colors are premultiplied RGBA8.
struct style_record {
  std::uint32_t fill{0};
  std::uint32_t border_color{0};
  float radius{0.0F};  // < 0: textured quad
  float border{0.0F};  // < 0: shadow (minus the blur distance)

  [[nodiscard]] bool operator==(style_record const& other) const noexcept;
};

#ifdef MM_UI_BODIES
MM_UI_INLINE bool style_record::operator==(style_record const& other) const noexcept {
  return std::memcmp(this, &other, sizeof(style_record)) == 0;
}
#endif
static_assert(sizeof(style_record) == 16U);

struct instance {
  float x{0.0F};
  float y{0.0F};
  float w{0.0F};
  float h{0.0F};
  std::uint32_t style{0};
  std::uint32_t uv0{0};  // u | v << 16, unorm16
  std::uint32_t uv1{0};
  std::uint32_t reserved{0};

  [[nodiscard]] bool operator==(instance const& other) const noexcept;
};

#ifdef MM_UI_BODIES
MM_UI_INLINE bool instance::operator==(instance const& other) const noexcept {
  return std::memcmp(this, &other, sizeof(instance)) == 0;
}
#endif
static_assert(sizeof(instance) == 32U);

// What the vertex shader makes of one corner (0 top left, 1 top right, 2 bottom
// right, 3 bottom left): the position, `local` (relative to the center of the
// shape, or the texture coordinate), the half size (-1, -1 for a textured
// quad), radius, border, fill and border color.
// The gradient of a box as the vertex shader hands it on (`on` is false for
// every other shape). `direction` is a unit vector, `inv_length` the inverse of
// the length of the gradient line (the line that reaches the corners).
struct vertex_gradient {
  bool on{false};
  bool has_mid{false};
  std::uint32_t end_color{0};
  std::uint32_t mid_color{0};
  vec2 direction;
  float inv_length{0.0F};
  float mid_at{0.0F};
};

struct vertex {
  vec2 position;
  vec2 local;
  vec2 half_size;
  float radius{0.0F};
  float border{0.0F};
  std::uint32_t fill{0};
  std::uint32_t border_color{0};
  vertex_gradient gradient{};
};

namespace detail {
[[nodiscard]] MM_UI_INLINE std::uint32_t unorm16(float v) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE std::uint32_t unorm16(float v) noexcept {
  return static_cast<std::uint32_t>(std::lround(std::clamp(v, 0.0F, 1.0F) * 65535.0F));
}
#endif
[[nodiscard]] MM_UI_INLINE std::uint32_t unorm8(float v) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE std::uint32_t unorm8(float v) noexcept {
  return static_cast<std::uint32_t>(std::lround(std::clamp(v, 0.0F, 1.0F) * 255.0F));
}
#endif
[[nodiscard]] MM_UI_INLINE std::uint32_t pack_uv(float u, float v) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE std::uint32_t pack_uv(float u, float v) noexcept {
  return unorm16(u) | (unorm16(v) << 16U);
}
#endif
[[nodiscard]] MM_UI_INLINE vec2 unpack_uv(std::uint32_t packed) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE vec2 unpack_uv(std::uint32_t packed) noexcept {
  return {static_cast<float>(packed & 0xFFFFU) / 65535.0F,
          static_cast<float>(packed >> 16U) / 65535.0F};
}
#endif
}  // namespace detail

using texture_id = std::uint64_t;
// Texture 0 is a solid white texel.
inline constexpr texture_id white_texture = 0;
// The glyph atlas of the font library (the renderer is given its image).
inline constexpr std::uint32_t segment_flag = 1U;  // instance::reserved: a line segment
inline constexpr std::uint32_t gradient_flag = 2U;  // instance::reserved: a gradient box
inline constexpr std::uint32_t gradient_mid_flag = 4U;  // with gradient_flag: a middle stop
inline constexpr texture_id glyph_texture = ~texture_id{0};
// The image atlas (image_atlas; the renderer is given its image).
inline constexpr texture_id image_texture = ~texture_id{0} - 1U;

// How a blurred node gets what is behind it.
//   z_order  The scene is blurred at the node, in stacking order: glass over
//            glass blurs the glass below. One blur per node.
//   mask     One blurred copy of the scene for all masked nodes (the cheap
//            form). The copy is the scene without the masked nodes: each
//            masked node and what it contains (up to end_blur) is left out
//            of it. Every masked node then shows that copy through its own
//            rounded shape, at its place in the stacking order, so ordinary
//            content declared before or after a masked node is right. Glass
//            over glass does not blur the glass below, and all masked nodes
//            share the biggest masked radius. Ordinary content that is above
//            a masked node in the stacking order is in the copy too (it
//            shows blurred under the glass as well as sharp above it).
// `compositor`: nothing is drawn or blurred by us. The rectangle of the node is
// kept (`draw_list::compositor_blurs`) for a host that asks the compositor to
// blur what is behind the surface (layer surfaces, ext-background-effect-v1).
enum class blur_mode : std::uint8_t { z_order, mask, compositor };

// The kernel. `gaussian`: two separable passes with weights from sigma
// (exact, cost grows with sigma until a lower level is used). `kawase`: a
// dual filter (downsample, upsample, 5 and 8 samples per pixel, 2n - 1 passes
// at n levels): cheaper for big radii, a little less smooth, and the radius
// is rounded to a power of two. In mask mode the first masked node chooses.
enum class blur_algorithm : std::uint8_t { gaussian, kawase };

// Backdrop blur of a node: what is behind it, blurred and drawn under it,
// cut to its rounded shape.
struct blur_style {
  float radius{16.0F};   // standard deviation of the gaussian, logical units
  color tint{0.0F, 0.0F, 0.0F, 0.0F};  // laid over the blur
  float strength{1.0F};  // 0 shows the scene, 1 shows the blur only
  blur_mode mode{blur_mode::z_order};
  blur_algorithm algorithm{blur_algorithm::gaussian};
};

// Colours of a box that change along a direction. `angle` is in radians: 0 goes
// from left to right, pi / 2 from top to bottom (the y axis points down). The
// line of the gradient is the one that reaches the corners of the box, so the
// first corner has `from` and the opposite one `to`. `mid` is an optional stop
// at `mid_at` (0 to 1, kept as unorm8) on that line.
struct gradient_style {
  color from;
  color to;
  float angle{std::numbers::pi_v<float> * 0.5F};
  std::optional<color> mid{};
  float mid_at{0.5F};
};

// A draw command is a run of instances (one quad each) with one clip and one
// texture, or (`blur` > 0) a blur marker: its one instance is the shape that
// shows the blur, and `blurs()[blur - 1]` says what to blur. The renderer
// must have the scene so far ready when it reaches a marker.
struct draw_command {
  rect clip;
  texture_id texture{white_texture};
  std::uint32_t first{0};  // first instance
  std::uint32_t count{0};  // number of instances
  std::uint32_t blur{0};
  // A rounded clip: the shader multiplies the commands's pixels by the cover of
  // this rounded box (`round_radius` > 0), also where the scissor allows more.
  rect round_box{};
  float round_radius{0.0F};
};

struct blur_command {
  rect area;     // the node, in logical units (not clipped)
  float radius{0.0F};
  blur_mode mode{blur_mode::z_order};
  blur_algorithm algorithm{blur_algorithm::gaussian};
  // Mask mode: the node owns commands [its marker, scope_end). Set by
  // end_blur; without it the node owns everything to the end of the list.
  std::uint32_t scope_end{~std::uint32_t{0}};
};

// Instances (one quad each) and a table of styles, grouped in commands. A new
// command starts when the clip rectangle or the texture changes.
class draw_list {
public:
  // Anti-aliasing margin around a shape, in logical units.
  static constexpr float margin = 1.0F;
  // A shadow reaches this many times its blur distance past its box.
  static constexpr float shadow_spread = 1.2F;

  void clear() noexcept;

  // The new clip is the intersection with the current clip. With a radius the
  // clip is the rounded box `area` (anti-aliased in the shader); the scissor
  // stays the rectangle. One rounded clip is carried: the innermost one that
  // is still open (a plain clip inside it leaves it, a rounded clip inside it
  // replaces it).
  void push_clip(rect area, float radius = 0.0F);
  void pop_clip() noexcept;
  [[nodiscard]] rect round_clip_box() const noexcept { return _round_box; }
  [[nodiscard]] float round_clip_radius() const noexcept { return _round_radius; }
  [[nodiscard]] rect clip() const noexcept { return _clip; }
  // The clip as it was before the innermost open `push_clip` (unbounded when none is open).
  [[nodiscard]] rect clip_below() const noexcept;

  // A rounded box. The radius is limited to half of the smaller side.
  void add_shape(rect area, color fill, color border_color, float border,
                 float radius);

  // A rounded box filled with a gradient. Same rules as add_shape; the border
  // has its own colour (without a border the gradient reaches the edge).
  void add_gradient_shape(rect area, gradient_style const& gradient, color border_color, float border,
                          float radius);

  // A soft shadow of a rounded box: `blur` is the distance over which it
  // fades, centered on the edge. Drawn under the box it belongs to.
  void add_shadow(rect area, vec2 offset, float blur, color shadow, float radius);

  // The blur of what is behind `area` (a rounded box), then the box that
  // shows it: from here on the renderer needs the scene as it is. Nothing is
  // added for a radius or strength of zero, or when the box is clipped away.
  // Returns whether a marker was added. A masked marker is open until
  // end_blur: call end_blur once for each marker that was added.
  bool add_blur(rect area, float corner_radius, blur_style const& style);

  // Closes the innermost open blur: what was added since its marker belongs
  // to the node. The next shape starts a new command, so the boundary is a
  // command boundary.
  void end_blur() noexcept;

  // uv.x, uv.y is the top left corner and uv.w, uv.h the size, in texture
  // coordinates (kept as unorm16: 0 to 1). The texture is expected to hold
  // premultiplied alpha.
  void add_quad(rect area, rect uv, color tint, texture_id texture);

  // A line segment with round caps (`thickness` in units). It is one instance:
  // `reserved` is segment_flag, the box is the bounding box of the end points
  // grown by half the thickness and the anti-aliasing margin, the end points are
  // the uv pairs (unorm16, relative to the box), style.radius is half the
  // thickness and style.fill the colour. A polyline of n points is n - 1 segments.
  void add_segment(vec2 a, vec2 b, float thickness, color tint);

  void add_polyline(std::span<vec2 const> points, float thickness, color tint);

  [[nodiscard]] std::span<instance const> instances() const noexcept;
  [[nodiscard]] std::span<style_record const> styles() const noexcept;
  [[nodiscard]] std::span<draw_command const> commands() const noexcept;
  // The visible rectangles of the nodes with `blur_mode::compositor`.
  [[nodiscard]] std::span<rect const> compositor_blurs() const noexcept;
  // The corner radius of each of those rectangles (0 where the node is clipped).
  [[nodiscard]] std::span<float const> compositor_blur_radii() const noexcept;

  [[nodiscard]] std::span<blur_command const> blurs() const noexcept;
  [[nodiscard]] style_record const& style_of(instance const& item) const noexcept {
    return _styles[item.style];
  }

  // The four corners of an instance, as the vertex shader makes them.
  [[nodiscard]] std::array<vertex, 4> expand(instance const& item) const noexcept;

  static constexpr rect unbounded{-1.0e9F, -1.0e9F, 2.0e9F, 2.0e9F};

private:
  static constexpr std::uint32_t no_style = ~std::uint32_t{0};

  // The index of an equal style: the last one used (a row of widgets), else
  // the one in a small direct mapped cache (a text next to its panel), else a
  // new one. A miss costs one entry, never correctness.
  std::uint32_t _style(style_record const& value);

  // One growth of the vector and one store (see the note in CLAUDE.md about
  // the inlining of push_back in the frame benchmark).
  void _push(instance const& item);

  void _begin_command(texture_id texture);

  static constexpr std::uint32_t cache_size = 64;

  std::vector<instance> _instances;
  std::vector<style_record> _styles;
  std::array<std::uint32_t, cache_size> _style_cache = [] {
    std::array<std::uint32_t, cache_size> a{};
    a.fill(no_style);
    return a;
  }();
  std::uint32_t _last_style{no_style};
  std::vector<draw_command> _commands;
  std::vector<blur_command> _blurs;
  std::vector<rect> _compositor_blurs;
  std::vector<float> _compositor_radii;
  std::vector<std::uint32_t> _open_blurs;
  bool _sealed{false};  // the last command must not take more (end of a blur scope)
  struct clip_state {
    rect clip;
    rect round_box;
    float round_radius{0.0F};
  };
  std::vector<clip_state> _clips;
  rect _clip{unbounded};
  rect _round_box{};
  float _round_radius{0.0F};
};

#ifdef MM_UI_BODIES
MM_UI_INLINE void draw_list::clear() noexcept {
  _instances.clear();
  _styles.clear();
  _style_cache.fill(no_style);
  _last_style = no_style;
  _commands.clear();
  _blurs.clear();
  _compositor_blurs.clear();
  _compositor_radii.clear();
  _open_blurs.clear();
  _sealed = false;
  _clips.clear();
  _clip = unbounded;
  _round_box = {};
  _round_radius = 0.0F;
}

MM_UI_INLINE void draw_list::push_clip(rect area, float radius) {
  _clips.push_back({_clip, _round_box, _round_radius});
  _clip = intersect(_clip, area);
  auto const r = std::clamp(radius, 0.0F, std::min(area.w, area.h) * 0.5F);
  if (r > 0.0F) {
    _round_box = area;
    _round_radius = r;
  }
}

MM_UI_INLINE void draw_list::pop_clip() noexcept {
  if (!_clips.empty()) {
    _clip = _clips.back().clip;
    _round_box = _clips.back().round_box;
    _round_radius = _clips.back().round_radius;
    _clips.pop_back();
  }
}

MM_UI_INLINE auto draw_list::clip_below() const noexcept -> rect { return _clips.empty() ? unbounded : _clips.back().clip; }

MM_UI_INLINE void draw_list::add_shape(rect area, color fill, color border_color, float border, float radius) {
  if (area.empty() || intersect(area, _clip).empty()) {
    return;
  }
  auto const half_min = std::min(area.w, area.h) * 0.5F;
  auto const r = std::clamp(radius, 0.0F, half_min);
  auto const b = std::clamp(border, 0.0F, half_min);
  auto const fill_packed = pack_premultiplied(fill);
  // Without a border the border color must equal the fill. The shader
  // always mixes the two colors at the edge.
  auto const border_packed = b > 0.0F ? pack_premultiplied(border_color) : fill_packed;
  _begin_command(white_texture);
  _push({area.x, area.y, area.w, area.h, _style({fill_packed, border_packed, r, b}), 0U, 0U, 0U});
}

MM_UI_INLINE void draw_list::add_gradient_shape(
    rect area,
    gradient_style const& gradient,
    color border_color,
    float border,
    float radius) {
  if (area.empty() || intersect(area, _clip).empty()) {
    return;
  }
  auto const half_min = std::min(area.w, area.h) * 0.5F;
  auto const r = std::clamp(radius, 0.0F, half_min);
  auto const b = std::clamp(border, 0.0F, half_min);
  auto const from = pack_premultiplied(gradient.from);
  auto const border_packed = b > 0.0F ? pack_premultiplied(border_color) : from;
  auto const turns = std::isfinite(gradient.angle) ? gradient.angle / (2.0F * std::numbers::pi_v<float>) : 0.0F;
  auto const wrapped = turns - std::floor(turns);
  auto flags = gradient_flag | (detail::unorm16(wrapped) << 16U);
  auto mid = std::uint32_t{0};
  if (gradient.mid) {
    mid = pack_premultiplied(*gradient.mid);
    flags |= gradient_mid_flag | (detail::unorm8(gradient.mid_at) << 8U);
  }
  _begin_command(white_texture);
  _push({area.x, area.y, area.w, area.h, _style({from, border_packed, r, b}),
         pack_premultiplied(gradient.to), mid, flags});
}

MM_UI_INLINE void draw_list::add_shadow(rect area, vec2 offset, float blur, color shadow, float radius) {
  if (area.empty() || !(blur > 0.0F) || !(shadow.a > 0.0F)) {
    return;
  }
  auto const spread = blur * shadow_spread;
  rect const outer{area.x + offset.x - spread, area.y + offset.y - spread,
                   area.w + 2.0F * spread, area.h + 2.0F * spread};
  if (intersect(outer, _clip).empty()) {
    return;
  }
  auto const r = std::clamp(radius, 0.0F, std::min(area.w, area.h) * 0.5F);
  auto const packed = pack_premultiplied(shadow);
  // The shader cuts the box out of its shadow, so a translucent box does not
  // show the shadow through itself. For that it needs the offset: it is in
  // the border color, as two bytes (units, with 128 as zero).
  auto const offset_byte = [](float v) {
    return static_cast<std::uint32_t>(std::clamp(std::round(v) + 128.0F, 0.0F, 255.0F));
  };
  auto const packed_offset = offset_byte(offset.x) | (offset_byte(offset.y) << 8U);
  _begin_command(white_texture);
  // A negative border width marks a shadow for the shader. The instance is
  // the box where the shadow is (moved by the offset).
  _push({area.x + offset.x, area.y + offset.y, area.w, area.h,
         _style({packed, packed_offset, r, -blur}), 0U, 0U, 0U});
}

MM_UI_INLINE bool draw_list::add_blur(rect area, float corner_radius, blur_style const& style) {
  if (area.empty() || !(style.radius > 0.0F) || !(style.strength > 0.0F) ||
      intersect(area, _clip).empty()) {
    return false;
  }
  auto const r = std::clamp(corner_radius, 0.0F, std::min(area.w, area.h) * 0.5F);
  if (style.mode == blur_mode::compositor) {
    auto const visible = intersect(area, _clip);
    auto const whole = detail::same_bits(visible, area);
    _compositor_blurs.push_back(visible);
    _compositor_radii.push_back(whole ? r : 0.0F);
    return false;
  }
  auto const tint = pack_premultiplied(style.tint);
  auto const strength = std::clamp(style.strength, 0.0F, 1.0F);
  _blurs.push_back({area, style.radius, style.mode, style.algorithm});
  _open_blurs.push_back(static_cast<std::uint32_t>(_blurs.size() - 1U));
  _sealed = false;
  _commands.push_back({_clip, white_texture, static_cast<std::uint32_t>(_instances.size()), 0U,
                       static_cast<std::uint32_t>(_blurs.size()), _round_box, _round_radius});
  _push({area.x, area.y, area.w, area.h, _style({tint, tint, r, strength}), 0U, 0U, 0U});
  return true;
}

MM_UI_INLINE void draw_list::end_blur() noexcept {
  if (_open_blurs.empty()) {
    return;
  }
  auto& blur = _blurs[_open_blurs.back()];
  blur.scope_end = static_cast<std::uint32_t>(_commands.size());
  _sealed = _sealed || blur.mode == blur_mode::mask;
  _open_blurs.pop_back();
}

MM_UI_INLINE void draw_list::add_quad(rect area, rect uv, color tint, texture_id texture) {
  if (area.empty() || intersect(area, _clip).empty()) {
    return;
  }
  _begin_command(texture);
  auto const packed = pack_premultiplied(tint);
  _push({area.x, area.y, area.w, area.h, _style({packed, packed, -1.0F, 0.0F}),
         detail::pack_uv(uv.x, uv.y), detail::pack_uv(uv.right(), uv.bottom()), 0U});
}

MM_UI_INLINE void draw_list::add_segment(vec2 a, vec2 b, float thickness, color tint) {
  if (!(thickness > 0.0F) || !std::isfinite(a.x) || !std::isfinite(a.y) || !std::isfinite(b.x) ||
      !std::isfinite(b.y) || !std::isfinite(thickness)) {
    return;
  }
  auto const half = thickness * 0.5F;
  auto const pad = half + margin;
  auto const box = rect{std::min(a.x, b.x) - pad, std::min(a.y, b.y) - pad,
                        std::abs(a.x - b.x) + 2.0F * pad, std::abs(a.y - b.y) + 2.0F * pad};
  if (intersect(box, _clip).empty()) {
    return;
  }
  _begin_command(white_texture);
  auto const packed = pack_premultiplied(tint);
  _push({box.x, box.y, box.w, box.h, _style({packed, packed, half, 0.0F}),
         detail::pack_uv((a.x - box.x) / box.w, (a.y - box.y) / box.h),
         detail::pack_uv((b.x - box.x) / box.w, (b.y - box.y) / box.h), segment_flag});
}

MM_UI_INLINE void draw_list::add_polyline(std::span<vec2 const> points, float thickness, color tint) {
  for (auto i = std::size_t{1}; i < points.size(); ++i) {
    add_segment(points[i - 1U], points[i], thickness, tint);
  }
}

MM_UI_INLINE auto draw_list::instances() const noexcept -> std::span<instance const> { return _instances; }

MM_UI_INLINE auto draw_list::styles() const noexcept -> std::span<style_record const> { return _styles; }

MM_UI_INLINE auto draw_list::commands() const noexcept -> std::span<draw_command const> {
  return _commands;
}

MM_UI_INLINE auto draw_list::compositor_blurs() const noexcept -> std::span<rect const> { return _compositor_blurs; }

MM_UI_INLINE auto draw_list::compositor_blur_radii() const noexcept -> std::span<float const> { return _compositor_radii; }

MM_UI_INLINE auto draw_list::blurs() const noexcept -> std::span<blur_command const> {
  return _blurs;
}

MM_UI_INLINE auto draw_list::expand(instance const& item) const noexcept -> std::array<vertex, 4> {
  auto const& st = _styles[item.style];
  auto const area = vec2{item.x, item.y};
  auto const size = vec2{item.w, item.h};
  auto const half = vec2{size.x * 0.5F, size.y * 0.5F};
  auto const center = vec2{area.x + half.x, area.y + half.y};
  if ((item.reserved & segment_flag) != 0U) {
    std::array<vertex, 4> seg{};
    for (auto n = 0U; n < 4U; ++n) {
      auto const cx = (n == 1U || n == 2U) ? 1.0F : 0.0F;
      auto const cy = n >= 2U ? 1.0F : 0.0F;
      seg[n] = vertex{{area.x + cx * size.x, area.y + cy * size.y}, {cx * size.x, cy * size.y},
                      {-2.0F, -2.0F}, st.radius, 0.0F, st.fill, st.border_color};
    }
    return seg;
  }
  auto const textured = st.radius < 0.0F;
  auto const grow = st.border < 0.0F ? -st.border * shadow_spread : margin;
  auto const m = textured ? 0.0F : grow;
  auto const uv0 = detail::unpack_uv(item.uv0);
  auto const uv1 = detail::unpack_uv(item.uv1);
  std::array<vertex, 4> out{};
  vertex_gradient gradient{};
  if ((item.reserved & gradient_flag) != 0U && !textured && st.border >= 0.0F) {
    auto const turn = static_cast<float>(item.reserved >> 16U) / 65535.0F;
    auto const angle = turn * 2.0F * std::numbers::pi_v<float>;
    gradient.on = true;
    gradient.has_mid = (item.reserved & gradient_mid_flag) != 0U;
    gradient.end_color = item.uv0;
    gradient.mid_color = item.uv1;
    gradient.direction = {std::cos(angle), std::sin(angle)};
    auto const length = 2.0F * (std::abs(half.x * gradient.direction.x) + std::abs(half.y * gradient.direction.y));
    gradient.inv_length = length > 0.0F ? 1.0F / length : 0.0F;
    gradient.mid_at = static_cast<float>((item.reserved >> 8U) & 0xFFU) / 255.0F;
  }
  for (auto n = 0U; n < 4U; ++n) {
    auto const cx = (n == 1U || n == 2U) ? 1.0F : 0.0F;
    auto const cy = n >= 2U ? 1.0F : 0.0F;
    auto const p = vec2{area.x - m + cx * (size.x + 2.0F * m), area.y - m + cy * (size.y + 2.0F * m)};
    out[n] = textured
               ? vertex{p, {uv0.x + (uv1.x - uv0.x) * cx, uv0.y + (uv1.y - uv0.y) * cy},
                        {-1.0F, -1.0F}, 0.0F, 0.0F, st.fill, st.border_color}
               : vertex{p, {p.x - center.x, p.y - center.y}, half, st.radius, st.border, st.fill,
                        st.border_color, gradient};
  }
  return out;
}

MM_UI_INLINE std::uint32_t draw_list::_style(style_record const& value) {
  if (_last_style != no_style && _styles[_last_style] == value) {
    return _last_style;
  }
  auto const hash = (value.fill * 0x9E3779B1U) ^ (value.border_color * 0x85EBCA77U) ^
                    (std::bit_cast<std::uint32_t>(value.radius) * 0xC2B2AE3DU) ^
                    (std::bit_cast<std::uint32_t>(value.border) * 0x27D4EB2FU);
  auto& slot = _style_cache[(hash ^ (hash >> 15U)) & (cache_size - 1U)];
  if (slot != no_style && _styles[slot] == value) {
    _last_style = slot;
    return slot;
  }
  slot = static_cast<std::uint32_t>(_styles.size());
  _styles.push_back(value);
  _last_style = slot;
  return slot;
}

MM_UI_INLINE void draw_list::_push(instance const& item) {
  auto const at = _instances.size();
  _instances.resize(at + 1U);
  _instances[at] = item;
  _commands.back().count += 1U;
}

MM_UI_INLINE void draw_list::_begin_command(texture_id texture) {
  if (!_commands.empty() && !_sealed) {
    auto const& last = _commands.back();
    if (last.blur == 0U && last.texture == texture && detail::same_bits(last.clip, _clip) &&
        detail::same_bits(last.round_radius, _round_radius) && detail::same_bits(last.round_box, _round_box)) {
      return;
    }
  }
  _sealed = false;
  _commands.push_back(
    {_clip, texture, static_cast<std::uint32_t>(_instances.size()), 0U, 0U, _round_box, _round_radius});
}
#endif

}  // namespace mm::ui

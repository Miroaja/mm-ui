#pragma once

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>

#include <mm/rational.hpp>

// MM_UI_HEADER_ONLY: every function is inline (no setup). MM_UI_IMPLEMENTATION in
// exactly one source file: that file holds the function bodies, all other files
// see declarations only. With neither macro the program does not link.
#if defined(MM_UI_HEADER_ONLY) && defined(MM_UI_IMPLEMENTATION)
#error "define MM_UI_HEADER_ONLY or MM_UI_IMPLEMENTATION, not both"
#endif
#if defined(MM_UI_HEADER_ONLY) || defined(MM_UI_IMPLEMENTATION)
#define MM_UI_BODIES
#endif
#if defined(MM_UI_HEADER_ONLY)
#define MM_UI_INLINE inline
#else
#define MM_UI_INLINE
#endif

namespace mm::ui {

inline constexpr float infinity = std::numeric_limits<float>::infinity();

struct vec2 {
  float x{0.0F};
  float y{0.0F};

  friend constexpr vec2 operator+(vec2 a, vec2 b) noexcept {
    return {a.x + b.x, a.y + b.y};
  }
  friend constexpr vec2 operator-(vec2 a, vec2 b) noexcept {
    return {a.x - b.x, a.y - b.y};
  }
  friend constexpr vec2 operator*(vec2 a, float s) noexcept {
    return {a.x * s, a.y * s};
  }
};

struct rect {
  float x{0.0F};
  float y{0.0F};
  float w{0.0F};
  float h{0.0F};

  [[nodiscard]] constexpr float right() const noexcept { return x + w; }
  [[nodiscard]] constexpr float bottom() const noexcept { return y + h; }
  [[nodiscard]] constexpr bool empty() const noexcept {
    return !(w > 0.0F && h > 0.0F);
  }
  // Half-open: left and top edges are inside, right and bottom edges are not.
  [[nodiscard]] constexpr bool contains(vec2 p) const noexcept {
    return p.x >= x && p.y >= y && p.x < right() && p.y < bottom();
  }
};

[[nodiscard]] constexpr rect intersect(rect a, rect b) noexcept {
  auto const x0 = std::max(a.x, b.x);
  auto const y0 = std::max(a.y, b.y);
  auto const x1 = std::min(a.right(), b.right());
  auto const y1 = std::min(a.bottom(), b.bottom());
  return {x0, y0, std::max(0.0F, x1 - x0), std::max(0.0F, y1 - y0)};
}

// The smallest rectangle that holds both.
[[nodiscard]] constexpr rect unite(rect a, rect b) noexcept {
  auto const x0 = std::min(a.x, b.x);
  auto const y0 = std::min(a.y, b.y);
  return {x0, y0, std::max(a.right(), b.right()) - x0, std::max(a.bottom(), b.bottom()) - y0};
}

[[nodiscard]] constexpr rect inset(rect r, float amount) noexcept {
  return {r.x + amount, r.y + amount, std::max(0.0F, r.w - 2.0F * amount),
          std::max(0.0F, r.h - 2.0F * amount)};
}

struct edges {
  float left{0.0F};
  float top{0.0F};
  float right{0.0F};
  float bottom{0.0F};

  constexpr edges() noexcept = default;
  constexpr edges(float all) noexcept
      : left{all}, top{all}, right{all}, bottom{all} {}
  constexpr edges(float horizontal_value, float vertical_value) noexcept
      : left{horizontal_value}, top{vertical_value}, right{horizontal_value},
        bottom{vertical_value} {}
  constexpr edges(float l, float t, float r, float b) noexcept
      : left{l}, top{t}, right{r}, bottom{b} {}

  [[nodiscard]] constexpr float horizontal() const noexcept {
    return left + right;
  }
  [[nodiscard]] constexpr float vertical() const noexcept {
    return top + bottom;
  }
};

// Straight (not premultiplied) alpha. Components in [0, 1].
struct color {
  float r{0.0F};
  float g{0.0F};
  float b{0.0F};
  float a{1.0F};
};

// 0xRRGGBB, as written in a palette.
[[nodiscard]] constexpr color rgb8(std::uint32_t value, float alpha = 1.0F) noexcept {
  return {static_cast<float>((value >> 16U) & 0xFFU) / 255.0F, static_cast<float>((value >> 8U) & 0xFFU) / 255.0F,
          static_cast<float>(value & 0xFFU) / 255.0F, alpha};
}

[[nodiscard]] constexpr float lerp(float a, float b, float t) noexcept {
  return a + (b - a) * t;
}

[[nodiscard]] constexpr color lerp(color a, color b, float t) noexcept {
  return {lerp(a.r, b.r, t), lerp(a.g, b.g, t), lerp(a.b, b.b, t),
          lerp(a.a, b.a, t)};
}

[[nodiscard]] constexpr color with_alpha_scaled(color c, float k) noexcept {
  return {c.r, c.g, c.b, c.a * k};
}

namespace detail {

[[nodiscard]] constexpr std::uint32_t to_byte(float value) noexcept {
  auto const clamped = std::clamp(value, 0.0F, 1.0F);
  return static_cast<std::uint32_t>(clamped * 255.0F + 0.5F);
}

[[nodiscard]] constexpr bool same_bits(float a, float b) noexcept {
  return std::bit_cast<std::uint32_t>(a) == std::bit_cast<std::uint32_t>(b);
}

[[nodiscard]] constexpr bool same_bits(double a, double b) noexcept {
  return std::bit_cast<std::uint64_t>(a) == std::bit_cast<std::uint64_t>(b);
}

[[nodiscard]] constexpr bool same_bits(rect a, rect b) noexcept {
  return same_bits(a.x, b.x) && same_bits(a.y, b.y) && same_bits(a.w, b.w) &&
         same_bits(a.h, b.h);
}

}  // namespace detail

// Premultiplied RGBA8, red in the lowest byte (matches format rgba8_unorm).
[[nodiscard]] constexpr std::uint32_t pack_premultiplied(color c) noexcept {
  auto const a = std::clamp(c.a, 0.0F, 1.0F);
  return detail::to_byte(c.r * a) | (detail::to_byte(c.g * a) << 8U) |
         (detail::to_byte(c.b * a) << 16U) | (detail::to_byte(a) << 24U);
}

// Display scale: physical pixels per logical unit, exactly. Wayland defines a
// fractional scale as N / 120 (wp_fractional_scale_v1), so 1.3333334 is
// exactly 4 / 3. A float ratio of two window sizes is not: it changes with
// every odd size, and the pixel grid of the whole UI moves with it.
using scale_factor = mm::rational<std::int32_t>;

// The nearest N / 120. A value that is not positive gives 1.
[[nodiscard]] inline scale_factor scale_from_float(float value) {
  auto const n = static_cast<std::int32_t>(std::lround(value * 120.0F));
  return n > 0 ? scale_factor{n, 120} : scale_factor{1};
}

[[nodiscard]] constexpr float to_float(scale_factor scale) noexcept {
  return static_cast<float>(scale.numerator) / static_cast<float>(scale.denominator);
}

// Physical size of a logical size, as a compositor computes the size of a
// buffer: the product rounded half up.
[[nodiscard]] constexpr std::int64_t physical_size(std::int32_t logical,
                                                   scale_factor scale) noexcept {
  auto const num = std::int64_t{scale.numerator};
  auto const den = std::int64_t{scale.denominator};
  return (2 * std::int64_t{logical} * num + den) / (2 * den);
}

}  // namespace mm::ui

#pragma once

// Damage: which part of a surface changed between two frames. Pure: it only
// looks at two draw lists. The host redraws only that part (and tells the
// compositor), when it can.
//
// A frame is a list of shapes in drawing order. Each shape is resolved to what
// it draws (rectangle, style, texture, clip), so two frames can be compared
// whatever the indices in the style table are. The clip includes its rounded
// part (box and radius): a change of it is a change of the shape. With the same number of shapes
// the damage is the old and the new rectangle of each shape that differs. With
// another number, the shapes that both frames have at the start and at the end
// are skipped, and all the shapes in between count (old and new).
//
// A frame with a blur marker is all damage (the blur reads the scene around the
// node, so a change next to it changes the node), and so is the frame after it.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

#include "draw.hpp"
#include "math.hpp"

namespace mm::ui {

// A rectangle of pixels.
struct pixel_rect {
  int x{0};
  int y{0};
  int w{0};
  int h{0};
  [[nodiscard]] bool operator==(pixel_rect const&) const noexcept = default;
};

class damage_tracker {
public:
  struct result {
    bool full{true};   // everything: draw all of it
    bool none{false};  // nothing changed (`box` is empty)
    pixel_rect box{};  // pixels, cut to the surface
  };

  // The next result is `full`.
  void reset() noexcept { _have = false; }

  // `size` is the logical size of the surface, `scale` the pixels per logical
  // unit, `width` and `height` the pixels, `clear` what the surface is cleared to.
  [[nodiscard]] result update(draw_list const& list, vec2 size, float scale, std::uint32_t width,
                              std::uint32_t height, color clear);

private:
  // What a shape draws. `bounds` is where (logical units), cut to its clip.
  struct item {
    float x{0.0F};
    float y{0.0F};
    float w{0.0F};
    float h{0.0F};
    std::uint32_t uv0{0};
    std::uint32_t uv1{0};
    std::uint32_t kind{0};  // instance::reserved
    std::uint32_t pad{0};   // keeps the struct free of padding bytes (memcmp)
    style_record style{};
    rect clip{};
    std::uint64_t texture{0};
    rect round_box{};  // the rounded clip of the command (radius 0: none)
    float round_radius{0.0F};
    std::uint32_t pad2{0};
    rect bounds{};

    [[nodiscard]] bool same_as(item const& other) const noexcept;
  };

  static bool same_color(color a, color b) noexcept;

  static rect rect_union(rect a, rect b) noexcept;

  // The shapes of this frame become `_cur`, the old `_cur` becomes `_prev`.
  void _swap_items(draw_list const& list);

  std::vector<item> _prev;
  std::vector<item> _cur;
  bool _have{false};
  bool _blurred{false};
  std::uint32_t _width{0};
  std::uint32_t _height{0};
  float _scale{1.0F};
  vec2 _size{};
  color _clear{};
};

#ifdef MM_UI_BODIES
MM_UI_INLINE auto damage_tracker::update(
    draw_list const& list,
    vec2 size,
    float scale,
    std::uint32_t width,
    std::uint32_t height,
    color clear) -> result {
  auto const blurred = !list.blurs().empty();
  _swap_items(list);
  auto const full_frame = pixel_rect{0, 0, static_cast<int>(width), static_cast<int>(height)};
  auto const same_surface = _have && width == _width && height == _height &&
                            detail::same_bits(scale, _scale) && detail::same_bits(size.x, _size.x) &&
                            detail::same_bits(size.y, _size.y) && same_color(clear, _clear);
  auto const was_blurred = _blurred;
  _have = true;
  _width = width;
  _height = height;
  _scale = scale;
  _size = size;
  _clear = clear;
  _blurred = blurred;
  if (!same_surface || blurred || was_blurred) {
    return {true, false, full_frame};
  }

  auto box = rect{};
  auto any = false;
  auto const add = [&](rect const& r) {
    if (!(r.w > 0.0F) || !(r.h > 0.0F)) {
      return;
    }
    box = any ? rect_union(box, r) : r;
    any = true;
  };
  if (_prev.size() == _cur.size()) {
    for (std::size_t i = 0; i < _cur.size(); ++i) {
      if (!_prev[i].same_as(_cur[i])) {
        add(_prev[i].bounds);
        add(_cur[i].bounds);
      }
    }
  } else {
    auto head = std::size_t{0};
    auto const most = std::min(_prev.size(), _cur.size());
    while (head < most && _prev[head].same_as(_cur[head])) {
      ++head;
    }
    auto tail = std::size_t{0};
    while (tail < most - head && _prev[_prev.size() - 1U - tail].same_as(_cur[_cur.size() - 1U - tail])) {
      ++tail;
    }
    for (auto i = head; i < _prev.size() - tail; ++i) {
      add(_prev[i].bounds);
    }
    for (auto i = head; i < _cur.size() - tail; ++i) {
      add(_cur[i].bounds);
    }
  }
  if (!any) {
    return {false, true, {}};
  }
  // To pixels, outward, with a margin for the edge of the anti-aliasing.
  constexpr auto margin = 2;
  auto const x0 = std::max(0, static_cast<int>(std::floor(box.x * scale)) - margin);
  auto const y0 = std::max(0, static_cast<int>(std::floor(box.y * scale)) - margin);
  auto const x1 = std::min(full_frame.w, static_cast<int>(std::ceil((box.x + box.w) * scale)) + margin);
  auto const y1 = std::min(full_frame.h, static_cast<int>(std::ceil((box.y + box.h) * scale)) + margin);
  if (x1 <= x0 || y1 <= y0) {
    return {false, true, {}};
  }
  return {false, false, {x0, y0, x1 - x0, y1 - y0}};
}

MM_UI_INLINE bool damage_tracker::item::same_as(item const& other) const noexcept {
  return std::memcmp(this, &other, offsetof(item, bounds)) == 0;
}

MM_UI_INLINE bool damage_tracker::same_color(color a, color b) noexcept {
  return detail::same_bits(a.r, b.r) && detail::same_bits(a.g, b.g) && detail::same_bits(a.b, b.b) &&
         detail::same_bits(a.a, b.a);
}

MM_UI_INLINE auto damage_tracker::rect_union(rect a, rect b) noexcept -> rect {
  auto const x0 = std::min(a.x, b.x);
  auto const y0 = std::min(a.y, b.y);
  auto const x1 = std::max(a.x + a.w, b.x + b.w);
  auto const y1 = std::max(a.y + a.h, b.y + b.h);
  return {x0, y0, x1 - x0, y1 - y0};
}

MM_UI_INLINE void damage_tracker::_swap_items(draw_list const& list) {
  _prev.swap(_cur);
  _cur.clear();
  auto const instances = list.instances();
  for (auto const& command : list.commands()) {
    if (command.blur != 0U) {
      continue;  // a blur marker: the frame is all damage anyway
    }
    for (auto k = command.first; k < command.first + command.count; ++k) {
      auto const& source = instances[k];
      item entry;
      entry.x = source.x;
      entry.y = source.y;
      entry.w = source.w;
      entry.h = source.h;
      entry.uv0 = source.uv0;
      entry.uv1 = source.uv1;
      entry.kind = source.reserved;
      entry.style = list.style_of(source);
      entry.clip = command.clip;
      entry.texture = command.texture;
      entry.round_box = command.round_box;
      entry.round_radius = command.round_radius;
      auto const corners = list.expand(source);
      auto x0 = corners[0].position.x;
      auto y0 = corners[0].position.y;
      auto x1 = x0;
      auto y1 = y0;
      for (auto const& corner : corners) {
        x0 = std::min(x0, corner.position.x);
        y0 = std::min(y0, corner.position.y);
        x1 = std::max(x1, corner.position.x);
        y1 = std::max(y1, corner.position.y);
      }
      entry.bounds = intersect(rect{x0, y0, x1 - x0, y1 - y0}, command.clip);
      _cur.push_back(entry);
    }
  }
}
#endif

}  // namespace mm::ui

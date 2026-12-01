#pragma once

// Images and icons for mm::ui, without any image library.
//   image_atlas   CPU side atlas of premultiplied RGBA8 images (a shelf
//                 packer, one pixel of edge copy around each image so the
//                 bilinear sampler never shows a neighbour). It grows and
//                 never clears: an id stays valid and its pixels stay put.
//                 The renderer uploads what changed (same interface as
//                 glyph_atlas: width, height, pixels, generation, take_dirty).
// An image is made from pixels the caller decoded (png::decode with
// MM_UI_COLOR_FONT, or anything else). An icon is an image made by add_mask:
// white with the coverage as alpha, so the tint of the node colours it.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace mm::ui {

using image_id = std::uint32_t;
inline constexpr image_id no_image = 0;

class image_atlas {
public:
  struct entry {
    int x{0};
    int y{0};
    int w{0};
    int h{0};
  };
  struct region {
    int x{0};
    int y{0};
    int w{0};
    int h{0};
  };

  explicit image_atlas(int initial = 256, int limit = 4096);

  [[nodiscard]] int width() const noexcept { return _size; }
  [[nodiscard]] int height() const noexcept { return _size; }
  [[nodiscard]] std::span<std::uint8_t const> pixels() const noexcept;
  // Changes when the size changes: the GPU copy must be made again in full.
  [[nodiscard]] std::uint64_t generation() const noexcept { return _generation; }
  [[nodiscard]] std::size_t count() const noexcept { return _entries.size(); }

  [[nodiscard]] region take_dirty() noexcept;

  // Premultiplied RGBA8, `w * h * 4` bytes. 0 (no_image) for a wrong size, an
  // empty image, or no room left at the limit of the atlas.
  [[nodiscard]] image_id add(int w, int h, std::span<std::uint8_t const> rgba);

  // Straight alpha RGBA8 (what a PNG decoder gives): premultiplied here.
  [[nodiscard]] image_id add_straight(int w, int h, std::span<std::uint8_t const> rgba);

  // An icon: `w * h` coverage bytes. White, with the coverage as alpha.
  [[nodiscard]] image_id add_mask(int w, int h, std::span<std::uint8_t const> coverage);

  // The place of an image in pixels; w == 0 for an unknown id.
  [[nodiscard]] entry get(image_id id) const noexcept;

private:
  [[nodiscard]] static std::size_t _bytes(int size) noexcept;

  // One pixel of gutter on each side of the image.
  [[nodiscard]] bool _place(int w, int h, entry& out);

  // Same pixels in a bigger atlas, at the same places.
  void _grow();

  void _write(entry const& e, std::span<std::uint8_t const> rgba);

  int _limit;
  int _size;
  int _x{0};
  int _y{0};
  int _shelf{0};
  std::uint64_t _generation{0};
  region _dirty{};
  std::vector<std::uint8_t> _pixels;
  std::vector<entry> _entries;
};

#ifdef MM_UI_BODIES
MM_UI_INLINE image_atlas::image_atlas(int initial, int limit) : _limit{std::max(limit, 16)}, _size{std::clamp(initial, 16, std::max(limit, 16))} {
  _pixels.assign(_bytes(_size), 0U);
}

MM_UI_INLINE std::span<std::uint8_t const> image_atlas::pixels() const noexcept { return _pixels; }

MM_UI_INLINE auto image_atlas::take_dirty() noexcept -> region {
  auto const out = _dirty;
  _dirty = {};
  return out;
}

MM_UI_INLINE auto image_atlas::add(int w, int h, std::span<std::uint8_t const> rgba) -> image_id {
  if (w <= 0 || h <= 0 || w > _limit - 2 || h > _limit - 2 ||
      rgba.size() != static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4U) {
    return no_image;
  }
  entry e;
  while (!_place(w, h, e)) {
    if (_size >= _limit) {
      return no_image;
    }
    _grow();
  }
  _write(e, rgba);
  _entries.push_back(e);
  return static_cast<image_id>(_entries.size());
}

MM_UI_INLINE auto image_atlas::add_straight(int w, int h, std::span<std::uint8_t const> rgba) -> image_id {
  std::vector<std::uint8_t> out(rgba.begin(), rgba.end());
  for (std::size_t i = 0; i + 3U < out.size(); i += 4U) {
    auto const a = static_cast<unsigned>(out[i + 3U]);
    for (std::size_t c = 0; c < 3U; ++c) {
      out[i + c] = static_cast<std::uint8_t>((static_cast<unsigned>(out[i + c]) * a + 127U) / 255U);
    }
  }
  return add(w, h, out);
}

MM_UI_INLINE auto image_atlas::add_mask(int w, int h, std::span<std::uint8_t const> coverage) -> image_id {
  if (w <= 0 || h <= 0 || coverage.size() != static_cast<std::size_t>(w) * static_cast<std::size_t>(h)) {
    return no_image;
  }
  std::vector<std::uint8_t> out(coverage.size() * 4U);
  for (std::size_t i = 0; i < coverage.size(); ++i) {
    out[i * 4U] = out[i * 4U + 1U] = out[i * 4U + 2U] = out[i * 4U + 3U] = coverage[i];
  }
  return add(w, h, out);
}

MM_UI_INLINE auto image_atlas::get(image_id id) const noexcept -> entry {
  if (id == no_image || id > _entries.size()) {
    return {};
  }
  return _entries[id - 1U];
}

MM_UI_INLINE std::size_t image_atlas::_bytes(int size) noexcept {
  return static_cast<std::size_t>(size) * static_cast<std::size_t>(size) * 4U;
}

MM_UI_INLINE bool image_atlas::_place(int w, int h, entry& out) {
  auto const pw = w + 2;
  auto const ph = h + 2;
  if (_x + pw > _size) {
    _y += _shelf;
    _x = 0;
    _shelf = 0;
  }
  if (_x + pw > _size || _y + ph > _size) {
    return false;
  }
  out = {_x + 1, _y + 1, w, h};
  _x += pw;
  _shelf = std::max(_shelf, ph);
  return true;
}

MM_UI_INLINE void image_atlas::_grow() {
  auto const old = _size;
  _size = std::min(_size * 2, _limit);
  std::vector<std::uint8_t> next(_bytes(_size), 0U);
  for (auto row = 0; row < old; ++row) {
    std::copy_n(_pixels.begin() + static_cast<std::ptrdiff_t>(row) * old * 4, static_cast<std::ptrdiff_t>(old) * 4,
                next.begin() + static_cast<std::ptrdiff_t>(row) * _size * 4);
  }
  _pixels = std::move(next);
  ++_generation;
  _dirty = {};
}

MM_UI_INLINE void image_atlas::_write(entry const& e, std::span<std::uint8_t const> rgba) {
  auto const at = [&](int x, int y) {
    return static_cast<std::size_t>(y) * static_cast<std::size_t>(_size) * 4U + static_cast<std::size_t>(x) * 4U;
  };
  for (auto row = -1; row <= e.h; ++row) {
    auto const sy = std::clamp(row, 0, e.h - 1);
    for (auto col = -1; col <= e.w; ++col) {
      auto const sx = std::clamp(col, 0, e.w - 1);
      auto const from = (static_cast<std::size_t>(sy) * static_cast<std::size_t>(e.w) + static_cast<std::size_t>(sx)) * 4U;
      auto const to = at(e.x + col, e.y + row);
      for (std::size_t c = 0; c < 4U; ++c) {
        _pixels[to + c] = rgba[from + c];
      }
    }
  }
  auto const x0 = e.x - 1;
  auto const y0 = e.y - 1;
  auto const x1 = e.x + e.w + 1;
  auto const y1 = e.y + e.h + 1;
  if (_dirty.w <= 0 || _dirty.h <= 0) {
    _dirty = {x0, y0, x1 - x0, y1 - y0};
  } else {
    auto const nx = std::min(_dirty.x, x0);
    auto const ny = std::min(_dirty.y, y0);
    auto const mx = std::max(_dirty.x + _dirty.w, x1);
    auto const my = std::max(_dirty.y + _dirty.h, y1);
    _dirty = {nx, ny, mx - nx, my - ny};
  }
}
#endif

}  // namespace mm::ui

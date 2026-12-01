#pragma once

// Colour emoji.
//   png::decode   a PNG decoder on stb_image (submodule third_party/stb, installed
//                 with the product and its licence). PNG only; garbage gives nothing.
//   color_font    a font_source for sfnt fonts with CBDT/CBLC bitmap strikes
//                 (Noto Color Emoji): PNG glyphs (formats 17, 18, 19), scaled
//                 from the nearest strike to the size asked, as premultiplied
//                 RGBA (glyph_format::color). cmap formats 4 and 12.
// Not done: COLR/CPAL layers, sbix, SVG glyphs.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#ifdef MM_UI_BODIES
#include <fstream>
#endif
#include <span>
#include <string>
#include <vector>

#include "text.hpp"

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#pragma GCC diagnostic ignored "-Wconversion"
#pragma GCC diagnostic ignored "-Wsign-conversion"
#pragma GCC diagnostic ignored "-Wold-style-cast"
#pragma GCC diagnostic ignored "-Wcast-align"
#pragma GCC diagnostic ignored "-Wshadow"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wnull-dereference"
#pragma GCC diagnostic ignored "-Wdouble-promotion"
#pragma GCC diagnostic ignored "-Wuseless-cast"
#pragma GCC diagnostic ignored "-Wfloat-equal"
#pragma GCC diagnostic ignored "-Wpedantic"
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_MAX_DIMENSIONS 4096
#include "../third_party/stb/stb_image.h"
#pragma GCC diagnostic pop

namespace mm::ui {

namespace png {

struct image {
  int width{0};
  int height{0};
  std::vector<std::uint8_t> rgba;  // straight alpha
};

namespace detail {

[[nodiscard]] MM_UI_INLINE std::uint32_t be32(std::span<std::uint8_t const> d, std::size_t at) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE std::uint32_t be32(std::span<std::uint8_t const> d, std::size_t at) noexcept {
  return at + 4U <= d.size() ? (static_cast<std::uint32_t>(d[at]) << 24U) | (static_cast<std::uint32_t>(d[at + 1U]) << 16U) |
                                   (static_cast<std::uint32_t>(d[at + 2U]) << 8U) | d[at + 3U]
                             : 0U;
}
#endif

}  // namespace detail

// Decodes a PNG to 8 bit RGBA, straight alpha (stb_image; any colour type and
// depth, interlaced too). Garbage gives nothing. Images over 4096 pixels on a
// side are refused (STBI_MAX_DIMENSIONS).
[[nodiscard]] MM_UI_INLINE std::optional<image> decode(std::span<std::uint8_t const> data);
#ifdef MM_UI_BODIES
MM_UI_INLINE std::optional<image> decode(std::span<std::uint8_t const> data) {
  if (data.empty() || data.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
    return std::nullopt;
  }
  int w = 0;
  int h = 0;
  int channels = 0;
  auto* const pixels = stbi_load_from_memory(data.data(), static_cast<int>(data.size()), &w, &h, &channels, 4);
  if (pixels == nullptr) {
    return std::nullopt;
  }
  image out;
  out.width = w;
  out.height = h;
  out.rgba.assign(pixels, pixels + static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4U);
  stbi_image_free(pixels);
  return out;
}
#endif

}  // namespace png

namespace detail {

[[nodiscard]] MM_UI_INLINE std::optional<std::vector<std::uint8_t>> read_file(std::string const& path);
#ifdef MM_UI_BODIES
MM_UI_INLINE std::optional<std::vector<std::uint8_t>> read_file(std::string const& path) {
  std::ifstream in{path, std::ios::binary};
  if (!in) {
    return std::nullopt;
  }
  return std::vector<std::uint8_t>{std::istreambuf_iterator<char>{in}, std::istreambuf_iterator<char>{}};
}
#endif

// One axis of a resample: for each destination pixel, the first source pixel
// and the weights (they sum to 1). Shrinking is a box (area) average, growing
// is linear.
struct axis_weights {
  std::vector<int> first;
  std::vector<std::size_t> offset;  // into `weight`, one more entry than pixels
  std::vector<float> weight;
};

[[nodiscard]] MM_UI_INLINE axis_weights make_axis(int source, int target);
#ifdef MM_UI_BODIES
MM_UI_INLINE axis_weights make_axis(int source, int target) {
  axis_weights out;
  out.offset.push_back(0);
  auto const ratio = static_cast<double>(source) / target;
  for (auto d = 0; d < target; ++d) {
    if (ratio > 1.0) {
      auto const lo = d * ratio;
      auto const hi = (d + 1) * ratio;
      auto const i0 = static_cast<int>(std::floor(lo));
      auto const i1 = std::min(source, static_cast<int>(std::ceil(hi)));
      out.first.push_back(i0);
      auto total = 0.0;
      auto const begin = out.weight.size();
      for (auto i = i0; i < i1; ++i) {
        auto const w = std::min<double>(hi, i + 1) - std::max<double>(lo, i);
        out.weight.push_back(static_cast<float>(w));
        total += w;
      }
      for (auto n = begin; n < out.weight.size(); ++n) {
        out.weight[n] = static_cast<float>(static_cast<double>(out.weight[n]) / total);
      }
    } else {
      auto const centre = (d + 0.5) * ratio - 0.5;
      auto const i0 = static_cast<int>(std::floor(centre));
      auto const t = static_cast<float>(centre - i0);
      auto const a = std::clamp(i0, 0, source - 1);
      auto const b = std::clamp(i0 + 1, 0, source - 1);
      out.first.push_back(a);
      if (b == a) {
        out.weight.push_back(1.0F);
      } else {
        out.weight.push_back(1.0F - t);
        out.weight.push_back(t);
      }
    }
    out.offset.push_back(out.weight.size());
  }
  return out;
}
#endif

// Premultiplied RGBA8 to another size.
[[nodiscard]] MM_UI_INLINE std::vector<std::uint8_t> resample(std::vector<std::uint8_t> const& source, int sw, int sh, int dw,
                                                        int dh);
#ifdef MM_UI_BODIES
MM_UI_INLINE std::vector<std::uint8_t> resample(
    std::vector<std::uint8_t> const& source,
    int sw,
    int sh,
    int dw,
    int dh) {
  auto const columns = make_axis(sw, dw);
  auto const rows = make_axis(sh, dh);
  std::vector<float> across(static_cast<std::size_t>(dw) * static_cast<std::size_t>(sh) * 4U, 0.0F);
  for (auto y = 0; y < sh; ++y) {
    for (auto x = 0; x < dw; ++x) {
      auto const ux = static_cast<std::size_t>(x);
      auto* to = &across[(static_cast<std::size_t>(y) * static_cast<std::size_t>(dw) + ux) * 4U];
      for (auto k = columns.offset[ux]; k < columns.offset[ux + 1U]; ++k) {
        auto const sx = static_cast<std::size_t>(columns.first[ux]) + (k - columns.offset[ux]);
        auto const* from = &source[(static_cast<std::size_t>(y) * static_cast<std::size_t>(sw) + sx) * 4U];
        for (auto c = std::size_t{0}; c < 4U; ++c) {
          to[c] += columns.weight[k] * static_cast<float>(from[c]);
        }
      }
    }
  }
  std::vector<std::uint8_t> out(static_cast<std::size_t>(dw) * static_cast<std::size_t>(dh) * 4U, 0U);
  for (auto y = 0; y < dh; ++y) {
    auto const uy = static_cast<std::size_t>(y);
    for (auto x = 0; x < dw; ++x) {
      std::array<float, 4> sum{};
      for (auto k = rows.offset[uy]; k < rows.offset[uy + 1U]; ++k) {
        auto const sy = static_cast<std::size_t>(rows.first[uy]) + (k - rows.offset[uy]);
        auto const* from = &across[(sy * static_cast<std::size_t>(dw) + static_cast<std::size_t>(x)) * 4U];
        for (auto c = std::size_t{0}; c < 4U; ++c) {
          sum[c] += rows.weight[k] * from[c];
        }
      }
      auto* to = &out[(uy * static_cast<std::size_t>(dw) + static_cast<std::size_t>(x)) * 4U];
      auto const alpha = static_cast<std::uint8_t>(std::clamp(std::lround(sum[3]), 0L, 255L));
      to[3] = alpha;
      for (auto c = std::size_t{0}; c < 3U; ++c) {
        to[c] = std::min(alpha, static_cast<std::uint8_t>(std::clamp(std::lround(sum[c]), 0L, 255L)));
      }
    }
  }
  return out;
}
#endif

}  // namespace detail

class color_font final : public font_source {
public:
  // From the bytes of an sfnt file with CBDT and CBLC. Null when a table is
  // missing or does not fit in the file.
  [[nodiscard]] static std::shared_ptr<color_font> from_memory(std::vector<std::uint8_t> data);

  [[nodiscard]] static std::shared_ptr<color_font> from_file(std::string const& path);

  [[nodiscard]] bool is_color() const override { return true; }

  [[nodiscard]] std::uint32_t glyph_index(char32_t cp) const override;

  [[nodiscard]] float advance(std::uint32_t glyph, float size) const override;

  [[nodiscard]] font_metrics metrics(float size) const override;

  [[nodiscard]] glyph_image rasterize(std::uint32_t glyph, float size) const override;

private:
  color_font() = default;

  struct _strike {
    std::size_t array_at{0};
    std::uint32_t count{0};
    int ppem{0};
  };
  struct _bitmap {
    std::size_t png_at{0};
    std::size_t png_size{0};
    int bearing_x{0};
    int bearing_y{0};
  };

  [[nodiscard]] std::uint32_t _u8(std::size_t at) const noexcept;
  [[nodiscard]] std::uint32_t _u16(std::size_t at) const noexcept;
  [[nodiscard]] int _i16(std::size_t at) const noexcept;
  [[nodiscard]] std::uint32_t _u32(std::size_t at) const noexcept;
  [[nodiscard]] static int _i8(std::uint32_t v) noexcept;

  [[nodiscard]] bool _parse();

  [[nodiscard]] std::uint32_t _cmap_lookup(char32_t cp) const noexcept;

  // The smallest strike with at least `size` pixels per em, else the largest.
  [[nodiscard]] _strike const* _pick(float size) const noexcept;

  [[nodiscard]] std::optional<_bitmap> _find(_strike const& strike, std::uint32_t glyph) const;

  std::vector<std::uint8_t> _data;
  std::vector<_strike> _strikes;
  std::size_t _cmap{0};
  std::uint32_t _cmap_format{0};
  std::size_t _hhea{0};
  std::size_t _hmtx{0};
  std::size_t _cbdt{0};
  std::size_t _cbdt_size{0};
  std::uint32_t _units{0};
  std::uint32_t _glyphs{0};
  std::uint32_t _metrics_count{0};
};

#ifdef MM_UI_BODIES
MM_UI_INLINE auto color_font::from_memory(std::vector<std::uint8_t> data) -> std::shared_ptr<color_font> {
  auto font = std::shared_ptr<color_font>{new color_font};
  font->_data = std::move(data);
  return font->_parse() ? font : nullptr;
}

MM_UI_INLINE auto color_font::from_file(std::string const& path) -> std::shared_ptr<color_font> {
  auto data = detail::read_file(path);
  return data ? from_memory(std::move(*data)) : nullptr;
}

MM_UI_INLINE std::uint32_t color_font::glyph_index(char32_t cp) const {
  auto const glyph = _cmap_lookup(cp);
  return glyph < _glyphs ? glyph : 0U;
}

MM_UI_INLINE float color_font::advance(std::uint32_t glyph, float size) const {
  if (_metrics_count == 0U) {
    return 0.0F;
  }
  auto const index = std::min<std::size_t>(glyph, _metrics_count - 1U);
  return static_cast<float>(_u16(_hmtx + index * 4U)) * size / static_cast<float>(_units);
}

MM_UI_INLINE auto color_font::metrics(float size) const -> font_metrics {
  auto const s = size / static_cast<float>(_units);
  return {static_cast<float>(_i16(_hhea + 4U)) * s, static_cast<float>(-_i16(_hhea + 6U)) * s,
          static_cast<float>(_i16(_hhea + 8U)) * s};
}

MM_UI_INLINE auto color_font::rasterize(std::uint32_t glyph, float size) const -> glyph_image {
  glyph_image out;
  out.format = glyph_format::color;
  auto const* strike = _pick(size);
  if (strike == nullptr || glyph > 0xFFFFU) {
    return out;
  }
  auto const bitmap = _find(*strike, glyph);
  if (!bitmap) {
    return out;
  }
  auto decoded = png::decode(std::span<std::uint8_t const>{_data}.subspan(bitmap->png_at, bitmap->png_size));
  if (!decoded) {
    return out;
  }
  // Premultiply, then scale by size / ppem.
  auto& rgba = decoded->rgba;
  for (auto n = std::size_t{0}; n + 3U < rgba.size(); n += 4U) {
    for (auto c = std::size_t{0}; c < 3U; ++c) {
      rgba[n + c] = static_cast<std::uint8_t>((rgba[n + c] * rgba[n + 3U] + 127U) / 255U);
    }
  }
  auto const k = size / static_cast<float>(strike->ppem);
  auto const dw = std::max(1, static_cast<int>(std::lround(static_cast<float>(decoded->width) * k)));
  auto const dh = std::max(1, static_cast<int>(std::lround(static_cast<float>(decoded->height) * k)));
  if (dw > 4096 || dh > 4096) {
    return out;
  }
  out.width = dw;
  out.height = dh;
  out.bearing_x = static_cast<int>(std::lround(static_cast<float>(bitmap->bearing_x) * k));
  out.bearing_y = -static_cast<int>(std::lround(static_cast<float>(bitmap->bearing_y) * k));
  out.coverage = dw == decoded->width && dh == decoded->height
                     ? std::move(rgba)
                     : detail::resample(rgba, decoded->width, decoded->height, dw, dh);
  return out;
}

MM_UI_INLINE std::uint32_t color_font::_u8(std::size_t at) const noexcept { return at < _data.size() ? _data[at] : 0U; }

MM_UI_INLINE std::uint32_t color_font::_u16(std::size_t at) const noexcept {
  return at + 2U <= _data.size() ? (static_cast<std::uint32_t>(_data[at]) << 8U) | _data[at + 1U] : 0U;
}

MM_UI_INLINE int color_font::_i16(std::size_t at) const noexcept { return static_cast<std::int16_t>(_u16(at)); }

MM_UI_INLINE std::uint32_t color_font::_u32(std::size_t at) const noexcept {
  return png::detail::be32(_data, at);
}

MM_UI_INLINE int color_font::_i8(std::uint32_t v) noexcept { return static_cast<std::int8_t>(static_cast<std::uint8_t>(v)); }

MM_UI_INLINE bool color_font::_parse() {
  if (_data.size() < 12U) {
    return false;
  }
  auto const version = _u32(0);
  if (version != 0x00010000U && version != 0x4F54544FU && version != 0x74727565U) {
    return false;
  }
  auto const tables = _u16(4);
  std::size_t cmap = 0;
  std::size_t head = 0;
  std::size_t maxp = 0;
  std::size_t hmtx = 0;
  std::size_t cblc = 0;
  for (auto n = std::size_t{0}; n < tables; ++n) {
    auto const record = 12U + n * 16U;
    if (record + 16U > _data.size()) {
      return false;
    }
    auto const tag = _u32(record);
    auto const at = static_cast<std::size_t>(_u32(record + 8U));
    auto const length = static_cast<std::size_t>(_u32(record + 12U));
    if (at > _data.size() || length > _data.size() - at) {
      continue;
    }
    switch (tag) {
      case 0x636D6170U: cmap = at; break;
      case 0x68656164U: head = at; break;
      case 0x68686561U: _hhea = at; break;
      case 0x686D7478U: hmtx = at; break;
      case 0x6D617870U: maxp = at; break;
      case 0x43424454U: _cbdt = at; _cbdt_size = length; break;
      case 0x43424C43U: cblc = at; break;
      default: break;
    }
  }
  if (cmap == 0U || head == 0U || _hhea == 0U || hmtx == 0U || maxp == 0U || _cbdt == 0U || cblc == 0U) {
    return false;
  }
  _units = _u16(head + 18U);
  _glyphs = _u16(maxp + 4U);
  _metrics_count = _u16(_hhea + 34U);
  _hmtx = hmtx;
  if (_units == 0U || _glyphs == 0U || _metrics_count == 0U) {
    return false;
  }
  // The cmap subtable: Unicode full range first, then BMP.
  auto best = 0;
  auto const subtables = _u16(cmap + 2U);
  for (auto n = std::size_t{0}; n < subtables && n < 64U; ++n) {
    auto const record = cmap + 4U + n * 8U;
    auto const platform = _u16(record);
    auto const encoding = _u16(record + 2U);
    auto const at = cmap + _u32(record + 4U);
    auto const format = _u16(at);
    auto const rank = (platform == 3U && encoding == 10U && format == 12U)    ? 4
                      : (platform == 0U && format == 12U)                      ? 3
                      : (platform == 3U && encoding == 1U && format == 4U)     ? 2
                      : (platform == 0U && format == 4U)                       ? 1
                                                                               : 0;
    if (rank > best) {
      best = rank;
      _cmap = at;
      _cmap_format = format;
    }
  }
  if (best == 0) {
    return false;
  }
  if (_u32(cblc) >> 16U != 2U && _u32(cblc) >> 16U != 3U) {
    return false;
  }
  auto const sizes = std::min<std::uint32_t>(_u32(cblc + 4U), 64U);
  for (auto n = std::uint32_t{0}; n < sizes; ++n) {
    auto const record = cblc + 8U + static_cast<std::size_t>(n) * 48U;
    if (record + 48U > _data.size()) {
      break;
    }
    _strike s;
    s.array_at = cblc + _u32(record);
    s.count = _u32(record + 8U);
    s.ppem = static_cast<int>(_u8(record + 45U));
    if (_u8(record + 46U) == 32U && s.ppem > 0 && s.array_at < _data.size()) {
      _strikes.push_back(s);
    }
  }
  return !_strikes.empty();
}

MM_UI_INLINE std::uint32_t color_font::_cmap_lookup(char32_t cp) const noexcept {
  if (_cmap_format == 12U) {
    auto lo = std::uint32_t{0};
    auto hi = _u32(_cmap + 12U);
    auto const groups = _cmap + 16U;
    while (lo < hi) {
      auto const mid = lo + (hi - lo) / 2U;
      auto const at = groups + static_cast<std::size_t>(mid) * 12U;
      if (cp < _u32(at)) {
        hi = mid;
      } else if (cp > _u32(at + 4U)) {
        lo = mid + 1U;
      } else {
        return _u32(at + 8U) + (static_cast<std::uint32_t>(cp) - _u32(at));
      }
    }
    return 0U;
  }
  if (cp > 0xFFFFU) {
    return 0U;
  }
  auto const segments = _u16(_cmap + 6U) / 2U;
  auto const ends = _cmap + 14U;
  auto const starts = ends + segments * 2U + 2U;
  auto const deltas = starts + segments * 2U;
  auto const ranges = deltas + segments * 2U;
  auto lo = std::uint32_t{0};
  auto hi = segments;
  while (lo < hi) {
    auto const mid = lo + (hi - lo) / 2U;
    if (_u16(ends + mid * 2U) < cp) {
      lo = mid + 1U;
    } else {
      hi = mid;
    }
  }
  if (lo >= segments || _u16(starts + lo * 2U) > cp) {
    return 0U;
  }
  auto const delta = _u16(deltas + lo * 2U);
  auto const range = _u16(ranges + lo * 2U);
  if (range == 0U) {
    return (static_cast<std::uint32_t>(cp) + delta) & 0xFFFFU;
  }
  auto const g = _u16(ranges + lo * 2U + range + (static_cast<std::size_t>(cp) - _u16(starts + lo * 2U)) * 2U);
  return g == 0U ? 0U : (g + delta) & 0xFFFFU;
}

MM_UI_INLINE auto color_font::_pick(float size) const noexcept -> _strike const* {
  _strike const* best = nullptr;
  for (auto const& s : _strikes) {
    auto const better = best == nullptr || (static_cast<float>(best->ppem) < size ? s.ppem > best->ppem
                                                                                  : (static_cast<float>(s.ppem) >= size && s.ppem < best->ppem));
    if (better) {
      best = &s;
    }
  }
  return best;
}

MM_UI_INLINE auto color_font::_find(
    _strike const& strike,
    std::uint32_t glyph) const -> std::optional<_bitmap> {
  for (auto k = std::uint32_t{0}; k < strike.count && k < 4096U; ++k) {
    auto const entry = strike.array_at + static_cast<std::size_t>(k) * 8U;
    auto const first = _u16(entry);
    auto const last = _u16(entry + 2U);
    if (glyph < first || glyph > last) {
      continue;
    }
    auto const sub = strike.array_at + _u32(entry + 4U);
    auto const index_format = _u16(sub);
    auto const image_format = _u16(sub + 2U);
    auto const data_at = static_cast<std::size_t>(_u32(sub + 4U));
    auto const g = static_cast<std::size_t>(glyph - first);
    std::size_t from = 0;
    std::size_t to = 0;  // 0: unknown, the image says how long it is
    switch (index_format) {
      case 1:
        from = _u32(sub + 8U + 4U * g);
        to = _u32(sub + 8U + 4U * (g + 1U));
        break;
      case 2:
        from = static_cast<std::size_t>(_u32(sub + 8U)) * g;
        break;
      case 3:
        from = _u16(sub + 8U + 2U * g);
        to = _u16(sub + 8U + 2U * (g + 1U));
        break;
      case 4: {
        auto const pairs = static_cast<std::size_t>(_u32(sub + 8U));
        auto found = false;
        for (std::size_t n = 0; n < pairs && n < 65536U; ++n) {
          if (_u16(sub + 12U + 4U * n) == glyph) {
            from = _u16(sub + 12U + 4U * n + 2U);
            to = _u16(sub + 12U + 4U * (n + 1U) + 2U);
            found = true;
            break;
          }
        }
        if (!found) {
          return std::nullopt;
        }
        break;
      }
      case 5: {
        auto const count = static_cast<std::size_t>(_u32(sub + 20U));
        auto found = false;
        for (std::size_t n = 0; n < count && n < 65536U; ++n) {
          if (_u16(sub + 24U + 2U * n) == glyph) {
            from = static_cast<std::size_t>(_u32(sub + 8U)) * n;
            found = true;
            break;
          }
        }
        if (!found) {
          return std::nullopt;
        }
        break;
      }
      default:
        return std::nullopt;
    }
    if ((index_format == 1U || index_format == 3U || index_format == 4U) && to <= from) {
      return std::nullopt;  // no bitmap for this glyph
    }
    auto at = _cbdt + data_at + from;
    if (at < _cbdt || at - _cbdt >= _cbdt_size) {
      return std::nullopt;
    }
    _bitmap out;
    switch (image_format) {
      case 17:
      case 18:
        out.bearing_x = _i8(_u8(at + 2U));
        out.bearing_y = _i8(_u8(at + 3U));
        at += image_format == 17U ? 5U : 8U;
        break;
      case 19:
        // The metrics are in the index subtable (formats 2 and 5).
        if (index_format != 2U && index_format != 5U) {
          return std::nullopt;
        }
        out.bearing_x = _i8(_u8(sub + 12U + 2U));
        out.bearing_y = _i8(_u8(sub + 12U + 3U));
        break;
      default:
        return std::nullopt;
    }
    auto const size = static_cast<std::size_t>(_u32(at));
    at += 4U;
    auto const end = _cbdt + _cbdt_size;
    if (at > end || size > end - at) {
      return std::nullopt;
    }
    out.png_at = at;
    out.png_size = size;
    return out;
  }
  return std::nullopt;
}
#endif

}  // namespace mm::ui

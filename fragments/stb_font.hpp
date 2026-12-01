#pragma once

// font_source on stb_truetype (submodule third_party/stb, installed with the product and its licence).
// TrueType and simple OpenType (CFF) fonts, which covers Nerd Fonts. No
// shaping: one glyph per code point, kerning from the 'kern' table only.
// Include this header in one file or more: the stb functions are static.

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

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
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "../third_party/stb/stb_truetype.h"
#pragma GCC diagnostic pop

#include "color_font.hpp"
#include "text.hpp"

namespace mm::ui {

class stb_font final : public font_source {
public:
  // From the bytes of a .ttf/.otf file. Null if stb cannot read them.
  [[nodiscard]] static std::shared_ptr<stb_font> from_memory(std::vector<unsigned char> data,
                                                             int index = 0);

  [[nodiscard]] static std::shared_ptr<stb_font> from_file(std::string const& path, int index = 0);

  [[nodiscard]] std::uint32_t glyph_index(char32_t cp) const override;

  [[nodiscard]] float advance(std::uint32_t glyph, float size) const override;

  [[nodiscard]] font_metrics metrics(float size) const override;

  [[nodiscard]] glyph_image rasterize(std::uint32_t glyph, float size) const override;

  [[nodiscard]] float kerning(std::uint32_t a, std::uint32_t b, float size) const override;

private:
  stb_font() = default;
  [[nodiscard]] float _scale(float size) const {
    return stbtt_ScaleForMappingEmToPixels(&_info, size);
  }

  std::vector<unsigned char> _data;
  stbtt_fontinfo _info{};
};

#ifdef MM_UI_BODIES
MM_UI_INLINE auto stb_font::from_memory(
    std::vector<unsigned char> data,
    int index) -> std::shared_ptr<stb_font> {
  auto font = std::shared_ptr<stb_font>{new stb_font};
  font->_data = std::move(data);
  auto const offset = stbtt_GetFontOffsetForIndex(font->_data.data(), index);
  if (offset < 0 || stbtt_InitFont(&font->_info, font->_data.data(), offset) == 0) {
    return nullptr;
  }
  return font;
}

MM_UI_INLINE auto stb_font::from_file(std::string const& path, int index) -> std::shared_ptr<stb_font> {
  auto data = detail::read_file(path);
  if (!data || data->size() < 12U) {
    return nullptr;
  }
  return from_memory(std::move(*data), index);
}

MM_UI_INLINE std::uint32_t stb_font::glyph_index(char32_t cp) const {
  return static_cast<std::uint32_t>(stbtt_FindGlyphIndex(&_info, static_cast<int>(cp)));
}

MM_UI_INLINE float stb_font::advance(std::uint32_t glyph, float size) const {
  int advance_width = 0;
  int bearing = 0;
  stbtt_GetGlyphHMetrics(&_info, static_cast<int>(glyph), &advance_width, &bearing);
  return static_cast<float>(advance_width) * _scale(size);
}

MM_UI_INLINE auto stb_font::metrics(float size) const -> font_metrics {
  int ascent = 0;
  int descent = 0;
  int gap = 0;
  stbtt_GetFontVMetrics(&_info, &ascent, &descent, &gap);
  auto const s = _scale(size);
  return {static_cast<float>(ascent) * s, static_cast<float>(-descent) * s, static_cast<float>(gap) * s};
}

MM_UI_INLINE auto stb_font::rasterize(std::uint32_t glyph, float size) const -> glyph_image {
  glyph_image out;
  auto const s = _scale(size);
  int x0 = 0;
  int y0 = 0;
  int x1 = 0;
  int y1 = 0;
  stbtt_GetGlyphBitmapBox(&_info, static_cast<int>(glyph), s, s, &x0, &y0, &x1, &y1);
  out.bearing_x = x0;
  out.bearing_y = y0;
  out.width = x1 - x0;
  out.height = y1 - y0;
  if (out.width <= 0 || out.height <= 0 || out.width > 4096 || out.height > 4096) {
    out.width = out.height = 0;
    return out;
  }
  out.coverage.assign(static_cast<std::size_t>(out.width) * static_cast<std::size_t>(out.height), 0U);
  stbtt_MakeGlyphBitmap(&_info, out.coverage.data(), out.width, out.height, out.width, s, s,
                        static_cast<int>(glyph));
  return out;
}

MM_UI_INLINE float stb_font::kerning(std::uint32_t a, std::uint32_t b, float size) const {
  return static_cast<float>(stbtt_GetGlyphKernAdvance(&_info, static_cast<int>(a), static_cast<int>(b))) *
         _scale(size);
}
#endif

// The file of a system font by fontconfig pattern ("monospace", "Lilex Nerd
// Font Mono:style=Regular"). Empty if fontconfig is not there. Opt-in helper:
// an application can also bundle its font and use stb_font::from_memory.
[[nodiscard]] MM_UI_INLINE std::string find_system_font(std::string const& pattern);
#ifdef MM_UI_BODIES
MM_UI_INLINE std::string find_system_font(std::string const& pattern) {
  for (auto const ch : pattern) {
    if (ch == '\'' || ch == '\\' || ch == '\n' || ch == '\0' || ch == '\r' || ch == '`' || ch == '$') {
      return {};
    }
  }
  auto const command = "fc-match -f '%{file}' '" + pattern + "' 2>/dev/null";
  std::string result;
  if (auto* pipe = ::popen(command.c_str(), "r")) {
    char buffer[512];
    while (auto const got = std::fread(buffer, 1, sizeof(buffer), pipe)) {
      result.append(buffer, got);
    }
    ::pclose(pipe);
  }
  while (!result.empty() && (result.back() == '\n' || result.back() == '\r')) {
    result.pop_back();
  }
  return result;
}
#endif

// A font file as a font_source: an outline font through stb, or else a colour
// bitmap font (CBDT/CBLC). Null when it is neither.
[[nodiscard]] MM_UI_INLINE std::shared_ptr<font_source> load_font_file(std::string const& path);
#ifdef MM_UI_BODIES
MM_UI_INLINE std::shared_ptr<font_source> load_font_file(std::string const& path) {
  if (path.empty()) {
    return nullptr;
  }
  if (auto font = stb_font::from_file(path)) {
    return font;
  }
  return color_font::from_file(path);
}
#endif

// Opt-in provider for font_library::set_fallback: asks fontconfig
// (`fc-match -f '%{file}' ':charset=1f600'`) for a font that has the code
// point. fc-match answers with its best match even when that font lacks the
// code point, so the font is checked. Emoji are asked for a colour font first
// (`:color=true`). Files are loaded once (a miss too), so one font serves all
// its code points. Without fontconfig it finds nothing.
[[nodiscard]] MM_UI_INLINE font_library::fallback_provider fontconfig_fallback();
#ifdef MM_UI_BODIES
MM_UI_INLINE font_library::fallback_provider fontconfig_fallback() {
  struct state {
    std::unordered_map<std::string, std::shared_ptr<font_source>> files;
  };
  auto const shared = std::make_shared<state>();
  return [shared](char32_t cp) -> std::shared_ptr<font_source> {
    if (cp > 0x10FFFFU) {
      return nullptr;
    }
    char hex[16];
    std::snprintf(hex, sizeof(hex), "%x", static_cast<unsigned>(cp));
    auto patterns = std::vector<std::string>{};
    if (utf8::is_pictographic(cp)) {
      patterns.push_back(std::string{":charset="} + hex + ":color=true");
    }
    patterns.push_back(std::string{":charset="} + hex);
    for (auto const& pattern : patterns) {
      auto const file = find_system_font(pattern);
      if (file.empty()) {
        continue;
      }
      auto found = shared->files.find(file);
      if (found == shared->files.end()) {
        found = shared->files.emplace(file, load_font_file(file)).first;
      }
      if (found->second && found->second->glyph_index(cp) != 0U) {
        return found->second;
      }
    }
    return nullptr;
  };
}
#endif

}  // namespace mm::ui

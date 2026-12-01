#pragma once

// Text for mm::ui, without any font library.
//   utf8::           decoding and encoding. Invalid input gives U+FFFD, never UB.
//   font_source      what a font renderer must do (metrics, glyph lookup,
//                    rasterizing). ui_stb_font.hpp has the stb_truetype one.
//   font_library     a fallback chain of font sources (a text font first, a
//                    Nerd Font after it), the glyph atlas, and text layout.
//   glyph_atlas      CPU side atlas (premultiplied RGBA8: the coverage is in
//                    all four channels, so the textured quad shader tints it
//                    with no change). The renderer uploads what changed.
// Sizes are logical units (em). Glyphs are rasterized for size * scale pixels.

#include <algorithm>
#include <cmath>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "math.hpp"

namespace mm::ui {

namespace utf8 {

inline constexpr char32_t replacement = 0xFFFDU;

// The code point at `i`; `i` moves past it. A bad byte, a truncated or
// overlong sequence, a surrogate or a value above U+10FFFF is one U+FFFD that
// consumes the bytes that made sense so far (at least one).
[[nodiscard]] constexpr char32_t decode(std::string_view text, std::size_t& i) noexcept {
  auto const first = static_cast<std::uint8_t>(text[i]);
  if (first < 0x80U) {
    ++i;
    return first;
  }
  auto length = std::size_t{0};
  char32_t value = 0;
  char32_t minimum = 0;
  if (first >= 0xC2U && first <= 0xDFU) {
    length = 2;
    value = first & 0x1FU;
    minimum = 0x80U;
  } else if (first >= 0xE0U && first <= 0xEFU) {
    length = 3;
    value = first & 0x0FU;
    minimum = 0x800U;
  } else if (first >= 0xF0U && first <= 0xF4U) {
    length = 4;
    value = first & 0x07U;
    minimum = 0x10000U;
  } else {
    ++i;
    return replacement;
  }
  auto used = std::size_t{1};
  while (used < length) {
    if (i + used >= text.size()) {
      break;
    }
    auto const next = static_cast<std::uint8_t>(text[i + used]);
    if ((next & 0xC0U) != 0x80U) {
      break;
    }
    value = (value << 6U) | (next & 0x3FU);
    ++used;
  }
  i += used;
  if (used < length || value < minimum || value > 0x10FFFFU || (value >= 0xD800U && value <= 0xDFFFU)) {
    return replacement;
  }
  return value;
}

MM_UI_INLINE void append(std::string& out, char32_t cp);
#ifdef MM_UI_BODIES
MM_UI_INLINE void append(std::string& out, char32_t cp) {
  if (cp > 0x10FFFFU || (cp >= 0xD800U && cp <= 0xDFFFU)) {
    cp = replacement;
  }
  auto const put = [&](char32_t v) { out.push_back(static_cast<char>(v)); };
  if (cp < 0x80U) {
    put(cp);
  } else if (cp < 0x800U) {
    put(0xC0U | (cp >> 6U));
    put(0x80U | (cp & 0x3FU));
  } else if (cp < 0x10000U) {
    put(0xE0U | (cp >> 12U));
    put(0x80U | ((cp >> 6U) & 0x3FU));
    put(0x80U | (cp & 0x3FU));
  } else {
    put(0xF0U | (cp >> 18U));
    put(0x80U | ((cp >> 12U) & 0x3FU));
    put(0x80U | ((cp >> 6U) & 0x3FU));
    put(0x80U | (cp & 0x3FU));
  }
}
#endif

[[nodiscard]] constexpr std::size_t count(std::string_view text) noexcept {
  auto n = std::size_t{0};
  for (std::size_t i = 0; i < text.size(); ++n) {
    (void)decode(text, i);
  }
  return n;
}

// Moving by code points, for editing. The offsets are bytes. The functions
// agree with decode(): a bad byte is one step, so they never loop, and they
// never split a valid sequence.
[[nodiscard]] constexpr std::size_t next(std::string_view text, std::size_t i) noexcept {
  if (i >= text.size()) {
    return text.size();
  }
  (void)decode(text, i);
  return i;
}

// The start of the code point that ends at `i`.
[[nodiscard]] constexpr std::size_t prev(std::string_view text, std::size_t i) noexcept {
  i = std::min(i, text.size());
  if (i == 0U) {
    return 0U;
  }
  for (auto back = std::min<std::size_t>(4U, i); back > 1U; --back) {
    auto j = i - back;
    (void)decode(text, j);
    if (j == i) {
      return i - back;
    }
  }
  return i - 1U;
}

// An offset in the middle of a sequence moves back to its start.
[[nodiscard]] constexpr std::size_t align_down(std::string_view text, std::size_t i) noexcept {
  i = std::min(i, text.size());
  for (auto n = 0; n < 3 && i > 0U && i < text.size() && (static_cast<std::uint8_t>(text[i]) & 0xC0U) == 0x80U; ++n) {
    --i;
  }
  return i;
}

// Code point classes for clusters (no tables: the ranges that matter for
// emoji sequences and the common combining marks).
[[nodiscard]] constexpr bool is_regional_indicator(char32_t cp) noexcept {
  return cp >= 0x1F1E6U && cp <= 0x1F1FFU;
}

[[nodiscard]] constexpr bool is_emoji_modifier(char32_t cp) noexcept { return cp >= 0x1F3FBU && cp <= 0x1F3FFU; }

[[nodiscard]] constexpr bool is_variation_selector(char32_t cp) noexcept {
  return (cp >= 0xFE00U && cp <= 0xFE0FU) || (cp >= 0xE0100U && cp <= 0xE01EFU);
}

[[nodiscard]] constexpr bool is_tag(char32_t cp) noexcept { return cp >= 0xE0020U && cp <= 0xE007FU; }

[[nodiscard]] constexpr bool is_pictographic(char32_t cp) noexcept {
  return cp == 0xA9U || cp == 0xAEU || cp == 0x203CU || cp == 0x2049U || cp == 0x2122U || cp == 0x2139U ||
         (cp >= 0x2194U && cp <= 0x21AAU) || (cp >= 0x231AU && cp <= 0x23FFU) || cp == 0x24C2U ||
         (cp >= 0x25AAU && cp <= 0x25FEU) || (cp >= 0x2600U && cp <= 0x27BFU) || cp == 0x2934U || cp == 0x2935U ||
         (cp >= 0x2B05U && cp <= 0x2B55U) || cp == 0x3030U || cp == 0x303DU || cp == 0x3297U || cp == 0x3299U ||
         (cp >= 0x1F000U && cp <= 0x1FAFFU && !is_regional_indicator(cp) && !is_emoji_modifier(cp));
}

// Marks that are drawn on the letter before them.
[[nodiscard]] constexpr bool is_combining(char32_t cp) noexcept {
  return (cp >= 0x0300U && cp <= 0x036FU) || (cp >= 0x0483U && cp <= 0x0489U) || (cp >= 0x0591U && cp <= 0x05BDU) ||
         (cp >= 0x0610U && cp <= 0x061AU) || (cp >= 0x064BU && cp <= 0x065FU) || cp == 0x0670U ||
         (cp >= 0x06D6U && cp <= 0x06DCU) || (cp >= 0x0E34U && cp <= 0x0E3AU) || cp == 0x0E31U ||
         (cp >= 0x0E47U && cp <= 0x0E4EU) || (cp >= 0x1AB0U && cp <= 0x1AFFU) || (cp >= 0x1DC0U && cp <= 0x1DFFU) ||
         (cp >= 0x20D0U && cp <= 0x20FFU) || (cp >= 0xFE20U && cp <= 0xFE2FU);
}

[[nodiscard]] constexpr bool is_control(char32_t cp) noexcept { return cp < 0x20U || (cp >= 0x7FU && cp <= 0x9FU); }

// Joins the cluster of the code point before it.
[[nodiscard]] constexpr bool is_extender(char32_t cp) noexcept {
  return is_combining(cp) || is_variation_selector(cp) || is_emoji_modifier(cp) || is_tag(cp) || cp == 0x200CU ||
         cp == 0x200DU;
}

// Grapheme clusters, as much as the simple shaper and the editing need: a
// code point with the marks, variation selectors, skin tones and tags after
// it, emoji joined by U+200D, a pair of regional indicators (a flag), CR LF.
// A control code point is a cluster of its own. Bad bytes are one cluster each.

// The end of the cluster that starts at `i`.
[[nodiscard]] constexpr std::size_t next_cluster(std::string_view text, std::size_t i) noexcept {
  if (i >= text.size()) {
    return text.size();
  }
  auto const first = static_cast<std::uint8_t>(text[i]);
  if (first < 0x80U && (i + 1U >= text.size() || static_cast<std::uint8_t>(text[i + 1U]) < 0x80U)) {
    return first == '\r' && i + 1U < text.size() && text[i + 1U] == '\n' ? i + 2U : i + 1U;
  }
  auto j = i;
  auto const base = decode(text, j);
  if (is_control(base)) {
    return base == U'\r' && j < text.size() && text[j] == '\n' ? j + 1U : j;
  }
  if (is_regional_indicator(base) && j < text.size()) {
    auto k = j;
    if (is_regional_indicator(decode(text, k))) {
      j = k;
    }
  }
  auto const joins = is_pictographic(base);
  while (j < text.size()) {
    auto k = j;
    auto const cp = decode(text, k);
    if (!is_extender(cp)) {
      break;
    }
    j = k;
    if (cp == 0x200DU && joins && j < text.size()) {
      auto m = j;
      if (is_pictographic(decode(text, m))) {
        j = m;
      }
    }
  }
  return j;
}

// The start of the cluster that ends at `i` (or contains the code point
// before `i`).
[[nodiscard]] constexpr std::size_t prev_cluster(std::string_view text, std::size_t i) noexcept {
  i = std::min(i, text.size());
  if (i == 0U) {
    return 0U;
  }
  auto s = prev(text, i);
  while (s > 0U) {
    auto k = s;
    auto const cp = decode(text, k);
    auto const before = prev(text, s);
    auto joined = is_extender(cp);
    if (cp == U'\n') {
      auto m = before;
      joined = decode(text, m) == U'\r';
    }
    if (!joined && is_pictographic(cp)) {
      auto m = before;
      joined = decode(text, m) == 0x200DU;
    }
    if (!joined) {
      break;
    }
    s = before;
  }
  while (s > 0U) {
    auto k = s;
    auto const cp = decode(text, k);
    auto m = prev(text, s);
    auto const before = m;
    if (!is_regional_indicator(cp) || !is_regional_indicator(decode(text, m))) {
      break;
    }
    s = before;
  }
  for (;;) {
    auto const e = next_cluster(text, s);
    if (e >= i) {
      return s;
    }
    s = e;
  }
}

// An offset inside a cluster moves back to its start.
[[nodiscard]] constexpr std::size_t align_cluster_down(std::string_view text, std::size_t i) noexcept {
  i = align_down(text, i);
  if (i == 0U || i >= text.size()) {
    return i;
  }
  return prev_cluster(text, next(text, i));
}

enum class word_class : std::uint8_t { space, word, other };

[[nodiscard]] constexpr word_class classify(char32_t cp) noexcept {
  if (cp == U' ' || cp == U'\t' || cp == U'\n' || cp == U'\r' || cp == 0xA0U || (cp >= 0x2000U && cp <= 0x200AU) ||
      cp == 0x3000U) {
    return word_class::space;
  }
  if ((cp >= U'0' && cp <= U'9') || (cp >= U'a' && cp <= U'z') || (cp >= U'A' && cp <= U'Z') || cp == U'_' ||
      cp >= 0x80U) {
    return word_class::word;
  }
  return word_class::other;
}

namespace detail {
[[nodiscard]] constexpr word_class class_before(std::string_view text, std::size_t i) noexcept {
  auto j = prev_cluster(text, i);
  return classify(decode(text, j));
}
[[nodiscard]] constexpr word_class class_at(std::string_view text, std::size_t i) noexcept {
  return classify(decode(text, i));
}
}  // namespace detail

// Start of the word to the left: spaces are skipped, then a run of one class.
[[nodiscard]] constexpr std::size_t word_left(std::string_view text, std::size_t i) noexcept {
  i = std::min(i, text.size());
  while (i > 0U && detail::class_before(text, i) == word_class::space) {
    i = prev_cluster(text, i);
  }
  if (i > 0U) {
    auto const kind = detail::class_before(text, i);
    while (i > 0U && detail::class_before(text, i) == kind) {
      i = prev_cluster(text, i);
    }
  }
  return i;
}

// End of the word to the right.
[[nodiscard]] constexpr std::size_t word_right(std::string_view text, std::size_t i) noexcept {
  i = std::min(i, text.size());
  while (i < text.size() && detail::class_at(text, i) == word_class::space) {
    i = next_cluster(text, i);
  }
  if (i < text.size()) {
    auto const kind = detail::class_at(text, i);
    while (i < text.size() && detail::class_at(text, i) == kind) {
      i = next_cluster(text, i);
    }
  }
  return i;
}

struct byte_range {
  std::size_t begin{0};
  std::size_t end{0};
};

// The run of one class around `i` (a double click). At the end of the text it
// is the run before it.
[[nodiscard]] constexpr byte_range word_range(std::string_view text, std::size_t i) noexcept {
  if (text.empty()) {
    return {};
  }
  i = align_cluster_down(text, i);
  if (i >= text.size()) {
    i = prev_cluster(text, text.size());
  }
  auto const kind = detail::class_at(text, i);
  auto begin = i;
  while (begin > 0U && detail::class_before(text, begin) == kind) {
    begin = prev_cluster(text, begin);
  }
  auto end = i;
  while (end < text.size() && detail::class_at(text, end) == kind) {
    end = next_cluster(text, end);
  }
  return {begin, end};
}

}  // namespace utf8

// Code points that draw nothing and have no width: control codes (the tab is
// not one), joiners, variation selectors, direction marks, tags, format
// characters and non-characters. Combining marks are here too: the shaper
// draws them on the letter before them when the font has them, and drops them
// when there is no letter.
[[nodiscard]] constexpr bool is_zero_width(char32_t cp) noexcept {
  return (utf8::is_control(cp) && cp != U'\t') || utf8::is_combining(cp) || utf8::is_variation_selector(cp) ||
         utf8::is_tag(cp) || (cp >= 0x200BU && cp <= 0x200FU) || cp == 0xADU || cp == 0x61CU || cp == 0x180EU ||
         (cp >= 0x2028U && cp <= 0x202EU) || (cp >= 0x2060U && cp <= 0x206FU) || cp == 0xFEFFU ||
         (cp >= 0xFFF9U && cp <= 0xFFFBU) || (cp >= 0xFDD0U && cp <= 0xFDEFU) || (cp & 0xFFFEU) == 0xFFFEU ||
         cp == 0xE0001U || (cp >= 0x1D173U && cp <= 0x1D17AU);
}

// Rasterized glyph, in pixels. The origin is the pen position on the baseline.
// `bearing_*` is the offset of the top left corner of the bitmap from it
// (y down, so bearing_y is negative above the baseline).
enum class glyph_format : std::uint8_t {
  coverage,  // 8 bit alpha, tinted with the text color (the usual glyph)
  color      // premultiplied RGBA8 (emoji, bitmap icons), drawn as it is
};

struct glyph_image {
  glyph_format format{glyph_format::coverage};
  int width{0};
  int height{0};
  int bearing_x{0};
  int bearing_y{0};
  // coverage: width * height bytes. color: width * height * 4 bytes.
  std::vector<std::uint8_t> coverage;
};

struct font_metrics {
  float ascent{0.0F};   // above the baseline, positive
  float descent{0.0F};  // below the baseline, positive
  float line_gap{0.0F};
  [[nodiscard]] constexpr float line_height() const noexcept { return ascent + descent + line_gap; }
};

// What the text code needs from a font renderer. All sizes in pixels per em.
class font_source {
public:
  virtual ~font_source() = default;
  // 0 means the font has no glyph for the code point.
  [[nodiscard]] virtual std::uint32_t glyph_index(char32_t cp) const = 0;
  [[nodiscard]] virtual float advance(std::uint32_t glyph, float size) const = 0;
  [[nodiscard]] virtual font_metrics metrics(float size) const = 0;
  [[nodiscard]] virtual glyph_image rasterize(std::uint32_t glyph, float size) const = 0;
  [[nodiscard]] virtual float kerning(std::uint32_t, std::uint32_t, float) const { return 0.0F; }
  // True for a font whose glyphs are colour pictures (emoji).
  [[nodiscard]] virtual bool is_color() const { return false; }
};

// A glyph of the library: which font, which glyph of it.
struct glyph_ref {
  std::uint32_t font{0};  // index into the chain
  std::uint32_t glyph{0};
};

struct placed_glyph {
  glyph_ref ref;
  vec2 pen;  // baseline origin, logical units, from the top left of the text
  float advance{0.0F};
  std::uint32_t cluster{0};  // byte offset in the text of the code points it stands for
  std::uint32_t line{0};
};

// What a shaper gives for a piece of text without line breaks: the glyphs in
// visual order with their advances (logical units for the size asked).
struct shaped_glyph {
  glyph_ref ref;
  float advance{0.0F};
  vec2 offset{};              // moves the drawing only (marks, positioning)
  std::uint32_t cluster{0};   // byte offset in the paragraph
  bool breakable{false};      // a line may break after it (a space)
};

class font_library;

// Turns text into glyphs. The default (`simple_shaper`) is one glyph per
// code point with kerning. A program with a real shaper (HarfBuzz: ligatures,
// Arabic, Indic; bidi) implements this and sets it with
// `font_library::set_shaper`; the layout, the atlas and the renderer stay.
class text_shaper {
public:
  virtual ~text_shaper() = default;
  // `paragraph` has no '\n'. Append to `out`; cluster is a byte offset in it.
  virtual void shape(font_library const& fonts, std::string_view paragraph, float size,
                     std::vector<shaped_glyph>& out) const = 0;
};

class simple_shaper final : public text_shaper {
public:
  inline void shape(font_library const& fonts, std::string_view paragraph, float size,
                    std::vector<shaped_glyph>& out) const override;
};

struct text_layout {
  std::vector<placed_glyph> glyphs;
  vec2 size;  // logical units
  std::uint32_t lines{0};
};

// Editing needs the caret as a place in the text. Both functions look at the
// first line only (a single-line field). Code points with no glyph (joiners)
// have no place of their own: they share the place of the next glyph. The
// glyphs of one cluster (a letter and its marks) are one place.

// The x of the caret before the byte at `offset` (the end of the line when
// there is no glyph at or after it).
[[nodiscard]] MM_UI_INLINE float caret_x(text_layout const& layout, std::size_t offset) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE float caret_x(text_layout const& layout, std::size_t offset) noexcept {
  auto end = 0.0F;
  for (auto const& g : layout.glyphs) {
    if (g.line != 0U) {
      break;
    }
    if (g.cluster >= offset) {
      return g.pen.x;
    }
    end = std::max(end, g.pen.x + g.advance);
  }
  return end;
}
#endif

// The byte offset of the caret that is nearest to `x` (the glyph is split at
// its middle). Left of the text it is the start, right of it the end of the
// first line.
[[nodiscard]] MM_UI_INLINE std::size_t offset_at(text_layout const& layout, std::string_view text, float x) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE std::size_t offset_at(text_layout const& layout, std::string_view text, float x) noexcept {
  auto const& glyphs = layout.glyphs;
  for (std::size_t at = 0; at < glyphs.size() && glyphs[at].line == 0U;) {
    // The glyphs of one cluster (marks, a flag) are one place.
    auto right = glyphs[at].pen.x + glyphs[at].advance;
    auto next = at + 1U;
    while (next < glyphs.size() && glyphs[next].line == 0U && glyphs[next].cluster == glyphs[at].cluster) {
      right = std::max(right, glyphs[next].pen.x + glyphs[next].advance);
      ++next;
    }
    if (x < (glyphs[at].pen.x + right) * 0.5F) {
      return std::min<std::size_t>(glyphs[at].cluster, text.size());
    }
    at = next;
  }
  auto end = text.find('\n');
  if (end == std::string_view::npos) {
    return text.size();
  }
  if (end > 0U && text[end - 1U] == '\r') {
    --end;
  }
  return end;
}
#endif

// Multi-line text (a text area). A visual line is a part of the text that
// `font_library::layout` puts on one line. `begin` and `end` are bytes; `end`
// is before the line break ("\n" or "\r\n"), and for a line that was broken
// by wrapping (`soft`) it is the begin of the next line. The caret at that
// offset can be drawn at the end of this line or at the start of the next one:
// `upstream` chooses the first.
struct visual_line {
  std::size_t begin{0};
  std::size_t end{0};
  bool soft{false};
};

struct text_pos {
  std::size_t offset{0};
  bool upstream{false};
};

// One entry for each line of the layout, in order (also lines with no glyph).
[[nodiscard]] MM_UI_INLINE std::vector<visual_line> line_table(text_layout const& layout, std::string_view text);
#ifdef MM_UI_BODIES
MM_UI_INLINE std::vector<visual_line> line_table(text_layout const& layout, std::string_view text) {
  std::vector<visual_line> lines;
  auto const& glyphs = layout.glyphs;
  std::size_t at = 0;
  for (std::size_t start = 0;;) {
    auto end = text.find('\n', start);
    auto const last = end == std::string_view::npos;
    if (last) {
      end = text.size();
    }
    auto stop = end;
    if (stop > start && text[stop - 1U] == '\r') {
      --stop;
    }
    lines.push_back({start, stop, false});
    auto row = static_cast<std::uint32_t>(lines.size() - 1U);
    while (at < glyphs.size() && glyphs[at].cluster <= end) {
      if (glyphs[at].line > row) {
        auto const begin = std::min<std::size_t>(glyphs[at].cluster, stop);
        lines.back().end = begin;
        lines.back().soft = true;
        lines.push_back({begin, stop, false});
        row = glyphs[at].line;
      }
      ++at;
    }
    lines.back().end = std::max(lines.back().end, lines.back().begin);
    if (last) {
      break;
    }
    start = end + 1U;
  }
  return lines;
}
#endif

// The line that holds the caret at `offset`.
[[nodiscard]] MM_UI_INLINE std::size_t line_of(std::vector<visual_line> const& lines, std::size_t offset,
                                         bool upstream = false) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE std::size_t line_of(
    std::vector<visual_line> const& lines,
    std::size_t offset,
    bool upstream) noexcept {
  if (lines.empty()) {
    return 0;
  }
  auto const next = std::upper_bound(lines.begin(), lines.end(), offset,
                                     [](std::size_t o, visual_line const& l) { return o < l.begin; });
  auto row = next == lines.begin() ? std::size_t{0} : static_cast<std::size_t>(next - lines.begin()) - 1U;
  if (upstream && row > 0U && lines[row].begin == offset && lines[row - 1U].soft) {
    --row;
  }
  return row;
}
#endif

namespace detail {
struct glyph_span {
  std::size_t first{0};
  std::size_t last{0};
};
[[nodiscard]] MM_UI_INLINE glyph_span glyphs_of_line(text_layout const& layout, std::size_t row) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE glyph_span glyphs_of_line(text_layout const& layout, std::size_t row) noexcept {
  auto const& g = layout.glyphs;
  auto const low = std::partition_point(g.begin(), g.end(), [row](placed_glyph const& p) { return p.line < row; });
  auto const high = std::partition_point(low, g.end(), [row](placed_glyph const& p) { return p.line <= row; });
  return {static_cast<std::size_t>(low - g.begin()), static_cast<std::size_t>(high - g.begin())};
}
#endif
}  // namespace detail

// The x of the caret before the byte at `offset` on line `row` (the end of the
// line when no glyph of it is at or after the offset).
[[nodiscard]] MM_UI_INLINE float caret_x_on(text_layout const& layout, std::size_t row, std::size_t offset) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE float caret_x_on(text_layout const& layout, std::size_t row, std::size_t offset) noexcept {
  auto const span = detail::glyphs_of_line(layout, row);
  auto end = 0.0F;
  for (auto i = span.first; i < span.last; ++i) {
    auto const& g = layout.glyphs[i];
    if (g.cluster >= offset) {
      return g.pen.x;
    }
    end = std::max(end, g.pen.x + g.advance);
  }
  return end;
}
#endif

// The caret place on line `row` that is nearest to `x` (a glyph is split at
// its middle). Right of a wrapped line it is its end, drawn upstream.
[[nodiscard]] MM_UI_INLINE text_pos offset_at_line(text_layout const& layout, std::vector<visual_line> const& lines,
                                             std::size_t row, float x) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE text_pos offset_at_line(
    text_layout const& layout,
    std::vector<visual_line> const& lines,
    std::size_t row,
    float x) noexcept {
  if (lines.empty()) {
    return {};
  }
  row = std::min(row, lines.size() - 1U);
  auto const span = detail::glyphs_of_line(layout, row);
  auto const& glyphs = layout.glyphs;
  for (auto at = span.first; at < span.last;) {
    auto right = glyphs[at].pen.x + glyphs[at].advance;
    auto next = at + 1U;
    while (next < span.last && glyphs[next].cluster == glyphs[at].cluster) {
      right = std::max(right, glyphs[next].pen.x + glyphs[next].advance);
      ++next;
    }
    if (x < (glyphs[at].pen.x + right) * 0.5F) {
      return {std::clamp<std::size_t>(glyphs[at].cluster, lines[row].begin, lines[row].end), false};
    }
    at = next;
  }
  return {lines[row].end, lines[row].soft};
}
#endif

class glyph_atlas {
public:
  struct entry {
    int x{0};
    int y{0};
    int w{0};
    int h{0};
    int bearing_x{0};
    int bearing_y{0};
    bool valid{false};  // false: no room (this frame) or nothing to draw
    bool color{false};  // premultiplied color: draw untinted
  };

  explicit glyph_atlas(int initial = 512, int limit = 4096);

  [[nodiscard]] int width() const noexcept { return _size; }
  [[nodiscard]] int height() const noexcept { return _size; }
  [[nodiscard]] std::span<std::uint8_t const> pixels() const noexcept;
  // Changes when the size changes or the atlas was cleared: the GPU copy must
  // be made again in full.
  [[nodiscard]] std::uint64_t generation() const noexcept { return _generation; }

  // The region that changed since the last take_dirty(), or an empty rect.
  struct region {
    int x{0};
    int y{0};
    int w{0};
    int h{0};
  };
  [[nodiscard]] region take_dirty() noexcept;

  // Call at the start of a frame. If the atlas ran out of room last frame it
  // grows, or is cleared when it is at its limit.
  void begin_frame();

  // The glyph at this pixel size: rasterized on the first use.
  [[nodiscard]] entry const& get(font_source const& font, glyph_ref ref, float size);

  // True if a glyph did not fit in this frame: draw another frame.
  [[nodiscard]] bool full() const noexcept { return _full; }
  [[nodiscard]] std::size_t cached() const noexcept { return _cache.size(); }

private:
  [[nodiscard]] static std::uint64_t _key(glyph_ref ref, float size) noexcept;

  void _resize(int size);

  [[nodiscard]] bool _place(int w, int h, entry& e);

  void _mark(int x, int y, int w, int h) noexcept;

  int _size{0};
  int _limit{4096};
  int _shelf_x{0};
  int _shelf_y{0};
  int _shelf_h{0};
  bool _full{false};
  std::uint64_t _generation{0};
  region _dirty{};
  std::vector<std::uint8_t> _pixels;
  std::unordered_map<std::uint64_t, entry> _cache;
  entry _missing{};
};

#ifdef MM_UI_BODIES
MM_UI_INLINE glyph_atlas::glyph_atlas(int initial, int limit) : _limit{limit} {
  _resize(initial);
}

MM_UI_INLINE std::span<std::uint8_t const> glyph_atlas::pixels() const noexcept { return _pixels; }

MM_UI_INLINE auto glyph_atlas::take_dirty() noexcept -> region {
  auto const out = _dirty;
  _dirty = {};
  return out;
}

MM_UI_INLINE void glyph_atlas::begin_frame() {
  if (!_full) {
    return;
  }
  _full = false;
  if (_size < _limit) {
    _resize(_size * 2);
  } else {
    _cache.clear();
    _resize(_size);
  }
}

MM_UI_INLINE auto glyph_atlas::get(font_source const& font, glyph_ref ref, float size) -> entry const& {
  auto const key = _key(ref, size);
  auto const found = _cache.find(key);
  if (found != _cache.end()) {
    return found->second;
  }
  auto image = font.rasterize(ref.glyph, size);
  entry e;
  e.bearing_x = image.bearing_x;
  e.bearing_y = image.bearing_y;
  auto const channels = image.format == glyph_format::color ? std::size_t{4} : std::size_t{1};
  if (image.width > 0 && image.height > 0 &&
      image.coverage.size() == static_cast<std::size_t>(image.width) * static_cast<std::size_t>(image.height) * channels) {
    if (!_place(image.width, image.height, e)) {
      _full = true;
      return _missing;  // not cached: tried again after begin_frame()
    }
    e.w = image.width;
    e.h = image.height;
    e.valid = true;
    e.color = channels == 4U;
    for (auto row = 0; row < e.h; ++row) {
      for (auto col = 0; col < e.w; ++col) {
        auto const from = static_cast<std::size_t>(row * e.w + col) * channels;
        auto const at = (static_cast<std::size_t>(e.y + row) * static_cast<std::size_t>(_size) +
                         static_cast<std::size_t>(e.x + col)) * 4U;
        for (auto k = std::size_t{0}; k < 4U; ++k) {
          _pixels[at + k] = image.coverage[from + (channels == 4U ? k : 0U)];
        }
      }
    }
    _mark(e.x, e.y, e.w, e.h);
  }
  return _cache.emplace(key, e).first->second;
}

MM_UI_INLINE std::uint64_t glyph_atlas::_key(glyph_ref ref, float size) noexcept {
  auto const q = static_cast<std::uint64_t>(std::clamp(std::lround(size * 16.0F), 1L, 0xFFFFFL));
  return (static_cast<std::uint64_t>(ref.font) << 52U) ^ (static_cast<std::uint64_t>(ref.glyph) << 20U) ^ q;
}

MM_UI_INLINE void glyph_atlas::_resize(int size) {
  auto const old = std::move(_pixels);
  auto const old_size = _size;
  _size = size;
  _pixels.assign(static_cast<std::size_t>(size) * static_cast<std::size_t>(size) * 4U, 0U);
  if (!_cache.empty() && old_size > 0 && old_size <= size) {
    // Growing keeps the rows: shelves and entries stay where they are.
    for (auto row = 0; row < old_size; ++row) {
      std::copy_n(old.begin() + static_cast<std::ptrdiff_t>(row) * old_size * 4,
                  static_cast<std::ptrdiff_t>(old_size) * 4,
                  _pixels.begin() + static_cast<std::ptrdiff_t>(row) * size * 4);
    }
  } else {
    _shelf_y = _shelf_x = _shelf_h = 0;
  }
  ++_generation;
  _dirty = {0, 0, size, size};
}

MM_UI_INLINE bool glyph_atlas::_place(int w, int h, entry& e) {
  auto const pw = w + 1;
  auto const ph = h + 1;  // one pixel of room between glyphs
  if (pw > _size || ph > _size) {
    return false;
  }
  if (_shelf_x + pw > _size) {
    _shelf_y += _shelf_h;
    _shelf_x = 0;
    _shelf_h = 0;
  }
  if (_shelf_y + ph > _size) {
    return false;
  }
  e.x = _shelf_x;
  e.y = _shelf_y;
  _shelf_x += pw;
  _shelf_h = std::max(_shelf_h, ph);
  return true;
}

MM_UI_INLINE void glyph_atlas::_mark(int x, int y, int w, int h) noexcept {
  if (_dirty.w == 0 || _dirty.h == 0) {
    _dirty = {x, y, w, h};
    return;
  }
  auto const x0 = std::min(_dirty.x, x);
  auto const y0 = std::min(_dirty.y, y);
  auto const x1 = std::max(_dirty.x + _dirty.w, x + w);
  auto const y1 = std::max(_dirty.y + _dirty.h, y + h);
  _dirty = {x0, y0, x1 - x0, y1 - y0};
}
#endif

class font_library {
public:
  explicit font_library(int atlas_size = 512, int atlas_limit = 4096) : _atlas{atlas_size, atlas_limit} {}

  // Adds a font to the end of the chain. The first font is the text font, the
  // next ones are tried for the code points it has no glyph for (a Nerd Font
  // for symbols, a CJK font, an emoji font). Returns its index.
  std::uint32_t add(std::shared_ptr<font_source> font);

  // What to ask when no font of the chain has a code point: the provider
  // returns a font that has it (a system font by fontconfig, see
  // ui_stb_font.hpp) or null. A font it returns joins the chain at the end (the
  // same object is added once, so one font serves all its code points). The
  // answer is kept, a miss too: the provider is asked at most once per code
  // point (until it is set again), also when the chain changes. It runs inside
  // layout(), so it may be slow only for the first use of a code point.
  using fallback_provider = std::function<std::shared_ptr<font_source>(char32_t)>;
  void set_fallback(fallback_provider provider);
  // How many times the provider was called. For tests.
  [[nodiscard]] std::uint64_t fallback_calls() const noexcept { return _fallback_calls; }

  [[nodiscard]] bool empty() const noexcept { return _fonts.empty(); }
  // Changes (to a value no other library has had) when the chain or the
  // shaper changes: a layout made under another version is stale.
  [[nodiscard]] std::uint64_t version() const noexcept { return _version; }
  // How many times layout() ran. For tests and benchmarks of caches.
  [[nodiscard]] std::uint64_t layout_calls() const noexcept { return _layout_calls; }
  [[nodiscard]] font_source const& font(std::uint32_t index) const { return *_fonts[index]; }
  [[nodiscard]] glyph_atlas& atlas() noexcept { return _atlas; }
  [[nodiscard]] glyph_atlas const& atlas() const noexcept { return _atlas; }

  // The first font of the chain that has the code point. None has it: the
  // missing glyph (index 0) of the first font.
  [[nodiscard]] glyph_ref resolve(char32_t cp) const;

  // For an emoji with the emoji variation selector: a colour font of the
  // chain that has it first (asking the provider for one once), else resolve().
  [[nodiscard]] glyph_ref resolve_emoji(char32_t cp) const;

  [[nodiscard]] font_metrics metrics(float size) const;

  // The shaper. Not set: one glyph per code point (simple_shaper).
  void set_shaper(std::shared_ptr<text_shaper> shaper);
  [[nodiscard]] text_shaper const& shaper() const;

  // Lines break at '\n' (also "\r\n"), and, with `max_width` > 0, after
  // spaces. A word longer than the line is broken between glyphs. The size of
  // the result is the widest line and the lines together.
  [[nodiscard]] text_layout layout(std::string_view text, float size, float max_width = 0.0F) const;

  [[nodiscard]] vec2 measure(std::string_view text, float size, float max_width = 0.0F) const;

  // A layout with every line cut to `max_width` and ended by `mark` (U+2026;
  // three full stops when no font has it). Lines that fit are not changed.
  // The mark itself stays when nothing else fits. Runs layout() once for the
  // mark, and only when a line is cut.
  [[nodiscard]] text_layout ellipsize(text_layout const& source, float size, float max_width,
                                      char32_t mark = U'\u2026') const;

private:
  [[nodiscard]] static std::uint64_t _next_version() noexcept;

  [[nodiscard]] glyph_ref _find(char32_t cp, bool color_only) const;

  void _chain_changed();

  // The chain first, then the provider (once for each code point, `asked`).
  [[nodiscard]] glyph_ref _search(char32_t cp, bool color_only, std::unordered_set<char32_t>& asked) const;

  [[nodiscard]] std::shared_ptr<font_source> _ask(char32_t cp) const;

  [[nodiscard]] glyph_ref _adopt(std::shared_ptr<font_source> font, char32_t cp, bool color_only) const;

  // Mutable: a font found by the fallback provider joins the chain while a
  // const layout() runs. Fonts already in the chain never move.
  mutable std::vector<std::shared_ptr<font_source>> _fonts;
  mutable std::unordered_map<char32_t, glyph_ref> _resolved;
  mutable std::unordered_map<char32_t, glyph_ref> _emoji;
  mutable std::unordered_set<char32_t> _asked;
  mutable std::unordered_set<char32_t> _emoji_asked;
  mutable std::uint64_t _fallback_calls{0};
  fallback_provider _fallback;
  glyph_atlas _atlas;
  std::uint64_t _version{_next_version()};
  mutable std::uint64_t _layout_calls{0};
  std::shared_ptr<text_shaper> _shaper;
  simple_shaper _simple;
};

#ifdef MM_UI_BODIES
MM_UI_INLINE std::uint32_t font_library::add(std::shared_ptr<font_source> font) {
  _fonts.push_back(std::move(font));
  _chain_changed();
  return static_cast<std::uint32_t>(_fonts.size() - 1U);
}

MM_UI_INLINE void font_library::set_fallback(fallback_provider provider) {
  _fallback = std::move(provider);
  _asked.clear();
  _emoji_asked.clear();
  _chain_changed();
}

MM_UI_INLINE auto font_library::resolve(char32_t cp) const -> glyph_ref {
  auto const found = _resolved.find(cp);
  if (found != _resolved.end()) {
    return found->second;
  }
  auto const result = _search(cp, false, _asked);
  _resolved.emplace(cp, result);
  return result;
}

MM_UI_INLINE auto font_library::resolve_emoji(char32_t cp) const -> glyph_ref {
  auto const found = _emoji.find(cp);
  if (found != _emoji.end()) {
    return found->second;
  }
  auto result = _search(cp, true, _emoji_asked);
  if (result.glyph == 0U) {
    result = resolve(cp);
  }
  _emoji.emplace(cp, result);
  return result;
}

MM_UI_INLINE auto font_library::metrics(float size) const -> font_metrics {
  return _fonts.empty() ? font_metrics{} : _fonts.front()->metrics(size);
}

MM_UI_INLINE void font_library::set_shaper(std::shared_ptr<text_shaper> shaper) {
  _shaper = std::move(shaper);
  _version = _next_version();
}

MM_UI_INLINE auto font_library::shaper() const -> text_shaper const& { return _shaper ? static_cast<text_shaper const&>(*_shaper) : static_cast<text_shaper const&>(_simple); }

MM_UI_INLINE auto font_library::layout(
    std::string_view text,
    float size,
    float max_width) const -> text_layout {
  ++_layout_calls;
  text_layout out;
  if (_fonts.empty() || !(size > 0.0F)) {
    return out;
  }
  auto const line = _fonts.front()->metrics(size);
  auto const height = line.line_height();
  auto widest = 0.0F;
  auto line_index = std::uint32_t{0};
  std::vector<shaped_glyph> run;

  auto const baseline = [&](std::uint32_t n) { return static_cast<float>(n) * height + line.ascent; };
  for (std::size_t start = 0; start <= text.size();) {
    auto end = text.find('\n', start);
    auto const last_paragraph = end == std::string_view::npos;
    if (last_paragraph) {
      end = text.size();
    }
    auto paragraph = text.substr(start, end - start);
    if (!paragraph.empty() && paragraph.back() == '\r') {
      paragraph.remove_suffix(1);
    }
    run.clear();
    shaper().shape(*this, paragraph, size, run);
    auto pen = 0.0F;
    auto first_line = line_index;
    auto break_at = std::size_t{0};        // index in out.glyphs of the last space
    auto have_break = false;
    for (auto const& g : run) {
      auto const joined = !out.glyphs.empty() && out.glyphs.back().cluster == start + g.cluster &&
                          out.glyphs.back().line == line_index;
      if (max_width > 0.0F && pen > 0.0F && pen + g.advance > max_width && !g.breakable && !joined) {
        if (have_break) {
          // The word after the last space goes to the next line.
          auto const shift = out.glyphs[break_at].pen.x + out.glyphs[break_at].advance;
          widest = std::max(widest, shift);
          ++line_index;
          for (auto n = break_at + 1U; n < out.glyphs.size(); ++n) {
            out.glyphs[n].pen.x -= shift;
            out.glyphs[n].pen.y = baseline(line_index);
            out.glyphs[n].line = line_index;
          }
          pen -= shift;
          have_break = false;
        } else {
          widest = std::max(widest, pen);
          ++line_index;
          pen = 0.0F;
        }
      }
      if (g.breakable && !(pen > 0.0F) && line_index > first_line) {
        continue;  // no space at the start of a wrapped line
      }
      out.glyphs.push_back({g.ref, {pen + g.offset.x, baseline(line_index) + g.offset.y}, g.advance,
                            static_cast<std::uint32_t>(start) + g.cluster, line_index});
      pen += g.advance;
      if (g.breakable) {
        break_at = out.glyphs.size() - 1U;
        have_break = true;
      }
    }
    widest = std::max(widest, pen);
    if (last_paragraph) {
      break;
    }
    ++line_index;
    start = end + 1U;
  }
  out.lines = line_index + 1U;
  out.size = {widest, static_cast<float>(out.lines) * height};
  return out;
}

MM_UI_INLINE auto font_library::measure(std::string_view text, float size, float max_width) const -> vec2 {
  return layout(text, size, max_width).size;
}

MM_UI_INLINE auto font_library::ellipsize(
    text_layout const& source,
    float size,
    float max_width,
    char32_t mark) const -> text_layout {
  auto const line_end = [&source](std::size_t from) {
    auto const line = source.glyphs[from].line;
    auto to = from;
    while (to < source.glyphs.size() && source.glyphs[to].line == line) {
      ++to;
    }
    return to;
  };
  auto const line_width = [&source](std::size_t to) {
    return source.glyphs[to - 1U].pen.x + source.glyphs[to - 1U].advance;
  };
  auto const copy = [&](text_layout& dest, std::size_t from, std::size_t to) {
    dest.glyphs.insert(dest.glyphs.end(), source.glyphs.begin() + static_cast<std::ptrdiff_t>(from),
                       source.glyphs.begin() + static_cast<std::ptrdiff_t>(to));
  };
  auto cut = false;
  for (std::size_t from = 0; from < source.glyphs.size();) {
    auto const to = line_end(from);
    cut = cut || line_width(to) > max_width;
    from = to;
  }
  if (!cut) {
    return source;
  }
  std::string text;
  utf8::append(text, mark);
  if (resolve(mark).glyph == 0U) {
    text = "...";
  }
  auto const tail = layout(text, size);
  auto const tail_width = tail.size.x;
  auto const line_height = source.lines > 0U ? source.size.y / static_cast<float>(source.lines) : 0.0F;
  text_layout out;
  out.lines = source.lines;
  out.size.y = source.size.y;
  for (std::size_t from = 0; from < source.glyphs.size();) {
    auto const to = line_end(from);
    if (line_width(to) <= max_width) {
      copy(out, from, to);
      out.size.x = std::max(out.size.x, line_width(to));
      from = to;
      continue;
    }
    auto kept = from;
    while (kept < to && source.glyphs[kept].pen.x + source.glyphs[kept].advance + tail_width <= max_width) {
      ++kept;
    }
    copy(out, from, kept);
    auto const pen_x = kept > from ? source.glyphs[kept - 1U].pen.x + source.glyphs[kept - 1U].advance : 0.0F;
    auto const cluster = kept < to ? source.glyphs[kept].cluster : source.glyphs[to - 1U].cluster;
    for (auto glyph : tail.glyphs) {
      glyph.pen.x += pen_x;
      glyph.pen.y += static_cast<float>(source.glyphs[from].line) * line_height;
      glyph.cluster = cluster;
      glyph.line = source.glyphs[from].line;
      out.glyphs.push_back(glyph);
    }
    out.size.x = std::max(out.size.x, pen_x + tail_width);
    from = to;
  }
  return out;
}

MM_UI_INLINE std::uint64_t font_library::_next_version() noexcept {
  static std::atomic<std::uint64_t> counter{0};
  return ++counter;
}

MM_UI_INLINE auto font_library::_find(char32_t cp, bool color_only) const -> glyph_ref {
  for (std::size_t i = 0; i < _fonts.size(); ++i) {
    if (color_only && !_fonts[i]->is_color()) {
      continue;
    }
    if (auto const g = _fonts[i]->glyph_index(cp); g != 0U) {
      return {static_cast<std::uint32_t>(i), g};
    }
  }
  return {};
}

MM_UI_INLINE void font_library::_chain_changed() {
  _resolved.clear();
  _emoji.clear();
  _version = _next_version();
}

MM_UI_INLINE auto font_library::_search(
    char32_t cp,
    bool color_only,
    std::unordered_set<char32_t>& asked) const -> glyph_ref {
  auto result = _find(cp, color_only);
  if (result.glyph == 0U && _fallback && asked.insert(cp).second) {
    result = _adopt(_ask(cp), cp, color_only);
  }
  return result;
}

MM_UI_INLINE auto font_library::_ask(char32_t cp) const -> std::shared_ptr<font_source> {
  ++_fallback_calls;
  try {
    return _fallback(cp);
  } catch (...) {
    return nullptr;
  }
}

MM_UI_INLINE auto font_library::_adopt(
    std::shared_ptr<font_source> font,
    char32_t cp,
    bool color_only) const -> glyph_ref {
  if (!font || (color_only && !font->is_color())) {
    return {};
  }
  auto const g = font->glyph_index(cp);
  if (g == 0U) {
    return {};
  }
  for (std::size_t i = 0; i < _fonts.size(); ++i) {
    if (_fonts[i] == font) {
      return {static_cast<std::uint32_t>(i), g};
    }
  }
  _fonts.push_back(std::move(font));
  return {static_cast<std::uint32_t>(_fonts.size() - 1U), g};
}
#endif

// One cluster (utf8::next_cluster) at a time. A letter with marks: the letter,
// then each mark the font has, drawn on it (no advance). An emoji sequence
// (variation selectors, U+200D joins, skin tones, tags, keycaps): the glyph of
// its first code point, as a font with no ligature table can do; a flag (two
// regional indicators) keeps both letters. When the first code point has no
// glyph the pieces that have one are drawn. The cluster covers the whole
// sequence, so a caret never lands inside it.
inline void simple_shaper::shape(font_library const& fonts, std::string_view paragraph, float size,
                                 std::vector<shaped_glyph>& out) const {
  auto previous = glyph_ref{};
  auto have_previous = false;
  auto const put = [&](glyph_ref ref, std::uint32_t cluster, bool space, float scale_advance) {
    auto const& font = fonts.font(ref.font);
    auto const kern = have_previous && previous.font == ref.font ? font.kerning(previous.glyph, ref.glyph, size) : 0.0F;
    auto const advance = font.advance(ref.glyph, size) * scale_advance;
    out.push_back({ref, kern + advance, {kern, 0.0F}, cluster, space});
    previous = ref;
    have_previous = true;
    return advance;
  };
  for (std::size_t i = 0; i < paragraph.size();) {
    auto const start = i;
    auto const end = utf8::next_cluster(paragraph, i);
    auto const cluster = static_cast<std::uint32_t>(start);
    auto at = start;
    auto const base = utf8::decode(paragraph, at);
    i = end;
    if (is_zero_width(base)) {
      continue;
    }
    auto const tab = base == U'\t';
    if (at == end) {
      put(fonts.resolve(tab ? U' ' : base), cluster, base == U' ' || tab, tab ? 4.0F : 1.0F);
      continue;
    }
    auto emoji = false;
    for (auto scan = at; scan < end;) {
      auto const cp = utf8::decode(paragraph, scan);
      emoji = emoji || cp == 0xFE0FU;
    }
    auto const ref = emoji && utf8::is_pictographic(base) ? fonts.resolve_emoji(base) : fonts.resolve(base);
    if (ref.glyph == 0U) {
      // No glyph for the first code point: the pieces that have one.
      auto drawn = false;
      for (auto piece = start; piece < end;) {
        auto const cp = utf8::decode(paragraph, piece);
        if (is_zero_width(cp) && !utf8::is_combining(cp)) {
          continue;
        }
        if (auto const found = fonts.resolve(cp); found.glyph != 0U) {
          put(found, cluster, false, 1.0F);
          drawn = true;
        }
      }
      if (!drawn) {
        put(ref, cluster, false, 1.0F);
      }
      continue;
    }
    auto const base_advance = put(ref, cluster, base == U' ', 1.0F);
    auto const flag = utf8::is_regional_indicator(base);
    while (at < end) {
      auto const cp = utf8::decode(paragraph, at);
      if (flag && utf8::is_regional_indicator(cp)) {
        if (auto const second = fonts.resolve(cp); second.glyph != 0U) {
          put(second, cluster, false, 1.0F);
        }
        continue;
      }
      if (!utf8::is_combining(cp)) {
        continue;
      }
      auto const mark = fonts.resolve(cp);
      if (mark.glyph == 0U) {
        continue;
      }
      auto const& font = fonts.font(mark.font);
      auto dx = 0.0F;
      if (mark.font != ref.font || font.advance(mark.glyph, size) > size * 0.02F) {
        // A mark with room of its own, or from another font: centre it.
        auto const image = font.rasterize(mark.glyph, size);
        if (image.width > 0) {
          dx = -(base_advance + static_cast<float>(image.width)) * 0.5F - static_cast<float>(image.bearing_x);
        }
      }
      out.push_back({mark, 0.0F, {dx, 0.0F}, cluster, false});
    }
  }
}

}  // namespace mm::ui

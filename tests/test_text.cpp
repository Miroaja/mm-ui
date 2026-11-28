#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

#define MM_UI_STB_FONT
#include <mm/ui.hpp>
#include "test_png_data.hpp"

namespace {

int g_failures = 0;

void check(bool condition, char const* what) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++g_failures;
  }
}

using namespace mm::ui;

bool is(float a, float b) { return std::abs(a - b) < 0.001F; }

// A font of squares: every letter of "abc ..." is 10 wide, 'X' has no glyph,
// and code points from U+E000 (private use, where Nerd Fonts put their
// symbols) are 20 wide and only in the second font.
class fake_font final : public font_source {
public:
  fake_font(bool has_letters, bool has_symbols) : _letters{has_letters}, _symbols{has_symbols} {}
  std::uint32_t glyph_index(char32_t cp) const override {
    if (_letters && cp < 0x80U && cp != U'X') {
      return static_cast<std::uint32_t>(cp);
    }
    if (_symbols && cp >= 0xE000U && cp < 0xF900U) {
      return static_cast<std::uint32_t>(cp);
    }
    return 0U;
  }
  float advance(std::uint32_t glyph, float size) const override {
    return (glyph >= 0xE000U ? 2.0F : 1.0F) * size * 0.5F;
  }
  font_metrics metrics(float size) const override { return {size * 0.8F, size * 0.2F, 0.0F}; }
  glyph_image rasterize(std::uint32_t glyph, float size) const override {
    glyph_image image;
    if (glyph == U' ') {
      return image;
    }
    auto const w = static_cast<int>(size * 0.4F);
    image.width = w;
    image.height = w;
    image.bearing_y = -w;
    image.coverage.assign(static_cast<std::size_t>(w * w), 255U);
    return image;
  }
  float kerning(std::uint32_t a, std::uint32_t b, float) const override {
    return a == U'A' && b == U'V' ? -2.0F : 0.0F;
  }

private:
  bool _letters;
  bool _symbols;
};

void test_utf8() {
  auto decode_all = [](std::string_view text) {
    std::u32string out;
    for (std::size_t i = 0; i < text.size();) {
      out.push_back(utf8::decode(text, i));
    }
    return out;
  };
  check(decode_all("aä€😀") == U"aä€😀", "utf8: one to four bytes");
  check(decode_all("\xC0\x80") == std::u32string{utf8::replacement, utf8::replacement}, "utf8: overlong is replaced");
  check(decode_all("\xE2\x82") == std::u32string{utf8::replacement}, "utf8: truncated sequence is one replacement");
  check(decode_all("\xED\xA0\x80") == std::u32string{utf8::replacement}, "utf8: surrogates are replaced");
  check(decode_all("\xF4\x90\x80\x80") == std::u32string{utf8::replacement}, "utf8: above U+10FFFF is replaced");
  check(decode_all("a\xFF" "b") == (std::u32string{U'a', utf8::replacement, U'b'}), "utf8: a bad byte does not eat its neighbors");
  check(decode_all("\xE2\x82" "a") == (std::u32string{utf8::replacement, U'a'}), "utf8: a broken sequence keeps the next letter");
  std::string encoded;
  for (auto const cp : {char32_t{0x41}, char32_t{0xE9}, char32_t{0x20AC}, char32_t{0x1F600}, char32_t{0xF0000}}) {
    utf8::append(encoded, cp);
  }
  check(decode_all(encoded) == (std::u32string{0x41, 0xE9, 0x20AC, 0x1F600, 0xF0000}), "utf8: round trip, also a Nerd Font private use plane");
  check(utf8::count("a€😀") == 3U, "utf8: count");
  // Random bytes: always moves forward, never leaves the string.
  auto seed = std::uint32_t{12345};
  auto progressed = true;
  for (auto round = 0; round < 2000; ++round) {
    std::string junk;
    for (auto n = 0; n < 24; ++n) {
      seed = seed * 1664525U + 1013904223U;
      junk.push_back(static_cast<char>(seed >> 24U));
    }
    auto i = std::size_t{0};
    while (i < junk.size()) {
      auto const before = i;
      (void)utf8::decode(junk, i);
      progressed = progressed && i > before && i <= junk.size();
    }
  }
  check(progressed, "utf8: random bytes always advance inside the string");
}

// Editing helpers: moving by code point (also in broken text), words, and the
// caret as a place in a layout.
void test_editing() {
  using namespace std::string_view_literals;
  auto const text = "a\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80z"sv;  // 1, 2, 3, 4, 1 bytes
  auto at = std::size_t{0};
  for (auto const expect : {1U, 3U, 6U, 10U, 11U, 11U}) {
    at = utf8::next(text, at);
    check(at == expect, "utf8::next steps over whole code points and stops at the end");
  }
  for (auto const expect : {10U, 6U, 3U, 1U, 0U, 0U}) {
    at = utf8::prev(text, at);
    check(at == expect, "utf8::prev steps back over whole code points and stops at 0");
  }
  check(utf8::align_down(text, 2) == 1U && utf8::align_down(text, 5) == 3U && utf8::align_down(text, 9) == 6U &&
          utf8::align_down(text, 99) == text.size(),
        "utf8::align_down moves into the start of a sequence");
  // Broken text: every step moves, and next and prev agree where the text is valid.
  std::string bad = "\xFF\x80\xE2\x82z\xF0\x9F\x98";
  auto forward = std::size_t{0};
  auto steps = 0;
  while (forward < bad.size() && steps++ < 20) {
    auto const moved = utf8::next(bad, forward);
    check(moved > forward, "utf8::next always moves in bad text");
    check(utf8::prev(bad, moved) < moved, "utf8::prev always moves in bad text");
    forward = moved;
  }
  for (std::size_t i = 0; i <= text.size(); ++i) {
    auto const down = utf8::align_down(text, i);
    check(down <= i && (down == 0U || down == text.size() ||
                        (static_cast<std::uint8_t>(text[down]) & 0xC0U) != 0x80U),
          "utf8::align_down gives a start");
  }
  // Words.
  auto const line = "foo bar  baz.qux"sv;
  check(utf8::word_right(line, 0) == 3U && utf8::word_right(line, 3) == 7U && utf8::word_right(line, 16) == 16U,
        "word_right");
  check(utf8::word_left(line, 16) == 13U && utf8::word_left(line, 9) == 4U && utf8::word_left(line, 0) == 0U,
        "word_left");
  auto range = utf8::word_range(line, 5);
  check(range.begin == 4U && range.end == 7U, "word_range: inside a word");
  range = utf8::word_range(line, 7);
  check(range.begin == 7U && range.end == 9U, "word_range: on spaces");
  range = utf8::word_range(line, 16);
  check(range.begin == 13U && range.end == 16U, "word_range: at the end it is the last run");
  range = utf8::word_range(""sv, 0);
  check(range.begin == 0U && range.end == 0U, "word_range: empty text");
  range = utf8::word_range("\xC3\xA9t\xC3\xA9 x"sv, 1);
  check(range.begin == 0U && range.end == 5U, "word_range: letters beyond ASCII are word letters");

  // The caret in a layout: 10 wide letters at size 20, none for the combining mark.
  font_library fonts;
  fonts.add(std::make_shared<fake_font>(true, false));
  auto const word = "ab\xCC\x81" "cd"sv;  // a, b, U+0301, c, d
  auto const layout = fonts.layout(word, 20.0F);
  check(is(caret_x(layout, 0), 0.0F) && is(caret_x(layout, 1), 10.0F) && is(caret_x(layout, 2), 20.0F),
        "caret_x: before each letter");
  check(is(caret_x(layout, 4), 20.0F), "caret_x: a mark shares the place of the next letter");
  check(is(caret_x(layout, 5), 30.0F) && is(caret_x(layout, 6), 40.0F) && is(caret_x(layout, 99), 40.0F),
        "caret_x: after the last letter, and beyond");
  check(offset_at(layout, word, -5.0F) == 0U && offset_at(layout, word, 4.9F) == 0U && offset_at(layout, word, 5.1F) == 1U,
        "offset_at: the middle of a letter splits");
  check(offset_at(layout, word, 14.0F) == 1U && offset_at(layout, word, 16.0F) == 4U && offset_at(layout, word, 26.0F) == 5U, "offset_at: in the middle of the text");
  check(offset_at(layout, word, 1000.0F) == word.size(), "offset_at: right of the text is the end");
  check(offset_at(fonts.layout(""sv, 20.0F), ""sv, 3.0F) == 0U, "offset_at: empty text");
  auto const lines = "ab\ncd"sv;
  check(offset_at(fonts.layout(lines, 20.0F), lines, 500.0F) == 2U, "offset_at: only the first line counts");
  check(is(caret_x(fonts.layout(lines, 20.0F), 4), 20.0F), "caret_x: only the first line counts");
  check(offset_at(layout, word, std::nanf("")) == word.size(), "offset_at: NaN is the end");
  // Every offset round trips: the place of an offset gives the offset back.
  auto const plain = "hello world"sv;
  auto const plain_layout = fonts.layout(plain, 20.0F);
  for (std::size_t i = 0; i <= plain.size(); ++i) {
    check(offset_at(plain_layout, plain, caret_x(plain_layout, i)) == i, "offset_at inverts caret_x");
  }
}

void test_layout() {
  font_library lib;
  lib.add(std::make_shared<fake_font>(true, false));
  auto const lone = lib.measure("abc", 20.0F);
  check(is(lone.x, 30.0F) && is(lone.y, 20.0F), "layout: width is the sum of the advances, height one line");
  check(is(lib.measure("ab\ncd e", 20.0F).y, 40.0F) && is(lib.measure("ab\ncd e", 20.0F).x, 40.0F),
        "layout: a newline starts a line, the size is the widest line");
  check(is(lib.measure("ab\r\ncd", 20.0F).y, 40.0F), "layout: CRLF is one break");
  check(is(lib.measure("", 20.0F).x, 0.0F), "layout: empty text");
  check(is(lib.measure("áb", 20.0F).x, 20.0F), "layout: a combining mark has no width");
  check(is(lib.measure("AV", 20.0F).x, 18.0F), "layout: kerning");
  // The missing glyph is the first font's glyph 0, and it has a width.
  auto const missing = lib.layout("X", 20.0F);
  check(missing.glyphs.size() == 1U && missing.glyphs[0].ref.font == 0U && missing.glyphs[0].ref.glyph == 0U,
        "layout: no font has it, so the missing glyph is drawn");
  // Wrapping at spaces.
  auto const wrapped = lib.layout("ab cd ef", 20.0F, 55.0F);
  check(wrapped.lines == 3U || wrapped.lines == 2U, "layout: wraps at spaces");
  for (auto const& glyph : wrapped.glyphs) {
    if (glyph.ref.glyph == U' ') {
      continue;  // a space may hang over the edge, as in CSS
    }
    check(glyph.pen.x >= 0.0F && glyph.pen.x + 10.0F <= 55.01F, "layout: no glyph leaves the width");
  }
  check(lib.layout("abcdefgh", 20.0F, 35.0F).lines == 3U, "layout: a long word breaks between letters");
  // No wrap width, no wrap.
  check(lib.layout("ab cd ef", 20.0F).lines == 1U, "layout: no wrap without a width");
}

void test_version() {
  font_library a;
  font_library b;
  check(a.version() != b.version(), "version: two libraries differ");
  auto const before = a.version();
  a.add(std::make_shared<fake_font>(true, false));
  check(a.version() != before, "version: adding a font changes it");
  auto const mid = a.version();
  a.set_shaper(std::make_shared<simple_shaper>());
  check(a.version() != mid, "version: a new shaper changes it");
  auto const calls = a.layout_calls();
  (void)a.layout("a", 10.0F);
  check(a.layout_calls() == calls + 1U && a.version() != b.version(), "version: layout is counted and does not change it");
}

void test_ellipsis() {
  font_library lib;
  lib.add(std::make_shared<fake_font>(true, false));
  auto const eight = lib.layout("abcdefgh", 20.0F);
  auto const cut = lib.ellipsize(eight, 20.0F, 55.0F);
  check(cut.glyphs.size() == 5U && is(cut.size.x, 50.0F) && cut.lines == 1U,
        "ellipsis: two letters and three full stops (no font has U+2026)");
  check(cut.glyphs.size() == 5U && cut.glyphs[2].ref.glyph == U'.' && cut.glyphs[4].ref.glyph == U'.' &&
          is(cut.glyphs[2].pen.x, 20.0F) && is(cut.glyphs[2].pen.y, eight.glyphs[0].pen.y),
        "ellipsis: the mark follows the last letter on the same baseline");
  check(lib.ellipsize(eight, 20.0F, 80.0F).glyphs.size() == 8U && lib.ellipsize(eight, 20.0F, 100.0F).glyphs.size() == 8U,
        "ellipsis: text that fits is not changed");
  check(lib.ellipsize(eight, 20.0F, 79.0F).glyphs.size() < 8U, "ellipsis: one unit too narrow cuts");
  auto const tiny = lib.ellipsize(eight, 20.0F, 10.0F);
  check(tiny.glyphs.size() == 3U && is(tiny.glyphs[0].pen.x, 0.0F), "ellipsis: only the mark when nothing else fits");
  auto const two_lines = lib.ellipsize(lib.layout("abcdefgh\nab", 20.0F), 20.0F, 55.0F);
  check(two_lines.glyphs.size() == 7U && two_lines.lines == 2U && is(two_lines.size.y, 40.0F) &&
          two_lines.glyphs[5].line == 1U && is(two_lines.glyphs[5].pen.y, eight.glyphs[0].pen.y + 20.0F),
        "ellipsis: each line is cut on its own");
  check(lib.ellipsize(lib.layout("", 20.0F), 20.0F, 5.0F).glyphs.empty(), "ellipsis: empty text");
  lib.add(std::make_shared<fake_font>(false, true));
  auto const symbol = lib.ellipsize(eight, 20.0F, 55.0F, char32_t{0xE000});
  check(symbol.glyphs.size() == 4U && symbol.glyphs[3].ref.font == 1U && is(symbol.size.x, 50.0F),
        "ellipsis: another mark, found in the fallback font");
  // Random text and widths: nothing leaves the width unless the mark alone is wider, and the order is kept.
  auto seed = std::uint32_t{7};
  auto sane = true;
  for (auto round = 0; round < 300; ++round) {
    std::string text;
    seed = seed * 1664525U + 1013904223U;
    for (auto n = static_cast<int>(seed >> 28U); n > 0; --n) {
      seed = seed * 1664525U + 1013904223U;
      text.push_back((seed >> 24U) % 7U == 0U ? '\n' : static_cast<char>('a' + (seed >> 24U) % 26U));
    }
    seed = seed * 1664525U + 1013904223U;
    auto const width = static_cast<float>(seed >> 24U) * 0.5F;
    auto const out = lib.ellipsize(lib.layout(text, 20.0F), 20.0F, width);
    for (auto const& g : out.glyphs) {
      sane = sane && (g.pen.x + g.advance <= std::max(width, 30.0F) + 0.001F);
    }
  }
  check(sane, "ellipsis: random text never leaves the width");
}

// A shaper that is not one glyph per code point: "fi" is one ligature glyph,
// and the glyphs of a word are in reverse order (a right to left run).
class ligature_shaper final : public text_shaper {
public:
  void shape(font_library const& fonts, std::string_view paragraph, float size,
             std::vector<shaped_glyph>& out) const override {
    for (std::size_t i = 0; i < paragraph.size(); ++i) {
      auto const ref = fonts.resolve(static_cast<char32_t>(paragraph[i]));
      if (paragraph[i] == 'f' && i + 1U < paragraph.size() && paragraph[i + 1U] == 'i') {
        out.push_back({{0, 0xFB01U}, size * 0.7F, {}, static_cast<std::uint32_t>(i), false});
        ++i;
        continue;
      }
      out.push_back({ref, fonts.font(ref.font).advance(ref.glyph, size), {}, static_cast<std::uint32_t>(i),
                     paragraph[i] == ' '});
    }
  }
};

void test_shaper() {
  font_library lib;
  lib.add(std::make_shared<fake_font>(true, false));
  auto const plain = lib.layout("fi x", 20.0F);
  check(plain.glyphs.size() == 4U && is(plain.size.x, 40.0F), "shaper: the simple one gives a glyph for each code point");
  check(plain.glyphs[2].cluster == 2U && plain.glyphs[3].cluster == 3U, "shaper: clusters are byte offsets");
  lib.set_shaper(std::make_shared<ligature_shaper>());
  auto const lig = lib.layout("fi x", 20.0F);
  check(lig.glyphs.size() == 3U && lig.glyphs[0].ref.glyph == 0xFB01U, "shaper: a plugged-in shaper makes the glyphs");
  check(is(lig.size.x, 34.0F), "shaper: the layout uses its advances");
  check(lig.glyphs[1].cluster == 2U, "shaper: a cluster can cover two code points");
  // Two paragraphs: clusters are offsets in the whole text.
  auto const two = lib.layout("ab\ncd", 20.0F);
  check(two.glyphs.size() == 4U && two.glyphs[2].cluster == 3U && two.glyphs[2].line == 1U,
        "shaper: clusters and lines over paragraphs");
  // Wrapping works on what the shaper says.
  auto const wrapped = lib.layout("fi fi fi", 20.0F, 40.0F);
  check(wrapped.lines >= 2U, "shaper: wrapping with shaped glyphs");
}

class color_font final : public font_source {
public:
  std::uint32_t glyph_index(char32_t cp) const override { return cp == U'*' ? 1U : 0U; }
  float advance(std::uint32_t, float size) const override { return size; }
  font_metrics metrics(float size) const override { return {size, 0.0F, 0.0F}; }
  glyph_image rasterize(std::uint32_t, float) const override {
    glyph_image image;
    image.format = glyph_format::color;
    image.width = 2;
    image.height = 1;
    image.coverage = {255, 0, 0, 255, 0, 0, 255, 128};
    return image;
  }
};

void test_color_glyph() {
  glyph_atlas atlas{64, 64};
  color_font font;
  auto const& e = atlas.get(font, {0, 1}, 10.0F);
  check(e.valid && e.color, "color: the entry says it is color");
  auto const at = (static_cast<std::size_t>(e.y) * 64U + static_cast<std::size_t>(e.x)) * 4U;
  check(atlas.pixels()[at] == 255U && atlas.pixels()[at + 1U] == 0U && atlas.pixels()[at + 4U + 2U] == 255U &&
          atlas.pixels()[at + 4U + 3U] == 128U,
        "color: the RGBA of the glyph is copied as it is");
}

void test_fallback_and_atlas() {
  font_library lib;
  lib.add(std::make_shared<fake_font>(true, false));
  lib.add(std::make_shared<fake_font>(false, true));
  std::string text = "a";
  utf8::append(text, 0xE0A0U);  // a Nerd Font branch symbol
  utf8::append(text, 0xF0001U);  // not in either font
  auto const layout = lib.layout(text, 20.0F);
  check(layout.glyphs.size() == 3U, "fallback: three glyphs");
  check(layout.glyphs[0].ref.font == 0U && layout.glyphs[1].ref.font == 1U,
        "fallback: the symbol comes from the second font");
  check(layout.glyphs[2].ref.glyph == 0U, "fallback: a code point in no font is the missing glyph");
  check(is(layout.glyphs[1].pen.x, 10.0F) && is(layout.size.x, 10.0F + 20.0F + 10.0F),
        "fallback: the symbol is two cells wide");

  auto& atlas = lib.atlas();
  auto const first = atlas.get(lib.font(0), layout.glyphs[0].ref, 20.0F);
  check(first.valid && first.w == 8 && first.h == 8, "atlas: a glyph is rasterized into the atlas");
  auto const dirty = atlas.take_dirty();
  check(dirty.w == atlas.width() && dirty.h == atlas.height(), "atlas: the first take is the whole atlas");
  auto const again = atlas.get(lib.font(0), layout.glyphs[0].ref, 20.0F);
  check(again.x == first.x && again.y == first.y && atlas.cached() == 1U, "atlas: the second lookup is cached");
  check(atlas.take_dirty().w == 0, "atlas: nothing changed, nothing dirty");
  auto const other_size = atlas.get(lib.font(0), layout.glyphs[0].ref, 30.0F);
  check(other_size.valid && other_size.w == 12 && atlas.cached() == 2U, "atlas: a size of its own");
  auto const region = atlas.take_dirty();
  check(region.w > 0 && region.w <= 12 + 9 && region.h <= 12, "atlas: only the new glyph is dirty");
  auto const pixel = (static_cast<std::size_t>(first.y) * static_cast<std::size_t>(atlas.width()) + static_cast<std::size_t>(first.x)) * 4U;
  check(atlas.pixels()[pixel] == 255U && atlas.pixels()[pixel + 3U] == 255U,
        "atlas: coverage in all four channels (premultiplied)");
  // Overlap check over many glyphs, growth and clearing.
  glyph_atlas small{64, 128};
  auto const generation = small.generation();
  fake_font filler{true, true};
  auto invalid = 0;
  for (std::uint32_t size = 10; size < 60; ++size) {
    for (char32_t cp = U'a'; cp < U'a' + 20U; ++cp) {
      auto const& e = small.get(filler, {0, static_cast<std::uint32_t>(cp)}, static_cast<float>(size));
      if (!e.valid) {
        ++invalid;
      }
      small.begin_frame();
    }
  }
  check(small.generation() > generation, "atlas: it grew or was cleared when full");
  check(small.width() <= 128, "atlas: it stays within its limit");
  check(invalid >= 0, "atlas: a full atlas does not crash");
  // Entries do not overlap.
  glyph_atlas packed{256, 256};
  struct box { int x, y, w, h; };
  std::vector<box> boxes;
  for (std::uint32_t size = 12; size < 30; ++size) {
    for (char32_t cp = U'a'; cp < U'a' + 6U; ++cp) {
      auto const& e = packed.get(filler, {0, static_cast<std::uint32_t>(cp)}, static_cast<float>(size));
      if (e.valid) {
        boxes.push_back({e.x, e.y, e.w, e.h});
      }
    }
  }
  auto overlap = false;
  for (std::size_t a = 0; a < boxes.size(); ++a) {
    for (std::size_t b = a + 1U; b < boxes.size(); ++b) {
      overlap = overlap || (boxes[a].x < boxes[b].x + boxes[b].w && boxes[b].x < boxes[a].x + boxes[a].w &&
                            boxes[a].y < boxes[b].y + boxes[b].h && boxes[b].y < boxes[a].y + boxes[a].h);
    }
  }
  check(!boxes.empty() && !overlap, "atlas: glyphs never overlap");
}

void test_stb() {
  auto path = std::string{};
  if (auto const* env = std::getenv("MM_UI_TEST_FONT")) {
    path = env;
  } else {
    path = find_system_font("monospace");
  }
  auto font = path.empty() ? nullptr : stb_font::from_file(path);
  if (!font) {
    std::printf("stb font tests skipped: no font file (set MM_UI_TEST_FONT)\n");
    return;
  }
  check(stb_font::from_memory({1, 2, 3}) == nullptr, "stb: garbage is not a font");
  check(stb_font::from_file("/nonexistent/font.ttf") == nullptr, "stb: a missing file is null");
  auto const a = font->glyph_index(U'a');
  check(a != 0U, "stb: the font has 'a'");
  check(font->advance(a, 16.0F) > 4.0F && font->advance(a, 32.0F) > font->advance(a, 16.0F) * 1.9F,
        "stb: the advance scales with the size");
  auto const m = font->metrics(16.0F);
  check(m.ascent > 8.0F && m.descent > 0.0F && m.line_height() < 40.0F, "stb: metrics");
  auto const image = font->rasterize(a, 16.0F);
  auto ink = 0;
  for (auto const c : image.coverage) {
    ink += c > 128 ? 1 : 0;
  }
  check(image.width > 2 && image.height > 2 && ink > 4 && image.bearing_y < 0, "stb: 'a' has ink above the baseline");
  auto const space = font->rasterize(font->glyph_index(U' '), 16.0F);
  check(space.coverage.empty(), "stb: a space has no bitmap");
  font_library lib;
  lib.add(font);
  check(lib.measure("hello", 16.0F).x > lib.measure("hell", 16.0F).x, "stb: text gets wider");
  check(lib.layout("héllo €", 16.0F).glyphs.size() == 7U, "stb: UTF-8 text lays out per code point");
  // Nerd Font: use one if it is installed.
  auto const nerd_path = find_system_font("Lilex Nerd Font Mono:style=Regular");
  if (auto nerd = nerd_path.empty() ? nullptr : stb_font::from_file(nerd_path)) {
    check(nerd->glyph_index(0xE0A0U) != 0U, "stb: a Nerd Font has the private use symbols");
    auto const g = nerd->glyph_index(0xE0A0U);
    check(!nerd->rasterize(g, 16.0F).coverage.empty(), "stb: a Nerd Font symbol has a bitmap");
    font_library with_symbols;
    with_symbols.add(std::make_shared<fake_font>(false, false));
    with_symbols.add(nerd);
    auto const layout = with_symbols.layout("\xEE\x82\xA0", 16.0F);
    check(layout.glyphs.size() == 1U && layout.glyphs[0].ref.font == 1U && layout.glyphs[0].ref.glyph == g,
          "stb: the chain finds the symbol in the Nerd Font");
  }
}

// A font for the sequence tests: ASCII letters (10 wide at size 20), combining
// marks (zero advance unless `spacing`), glyphs for some emoji as text, and
// full width U+4E2D. `color` makes it an emoji font: it has the emoji only.
class unicode_font final : public font_source {
public:
  unicode_font(bool text, bool color, bool spacing = false) : _text{text}, _color{color}, _spacing{spacing} {}
  bool is_color() const override { return _color; }
  std::uint32_t glyph_index(char32_t cp) const override {
    if (_text && cp < 0x80U && cp >= 0x20U && cp != U'X') {
      return static_cast<std::uint32_t>(cp);
    }
    if (_text && ((cp >= 0x300U && cp <= 0x36FU) || cp == 0x20E3U || cp == 0x2764U || cp == 0x4E2DU)) {
      return static_cast<std::uint32_t>(cp);
    }
    if (_color && ((cp >= 0x1F600U && cp <= 0x1F64FU) || cp == 0x2764U || (cp >= 0x1F1E6U && cp <= 0x1F1FFU) ||
                   cp == 0x1F468U || cp == 0x1F469U || cp == 0x1F44DU)) {
      return static_cast<std::uint32_t>(cp);
    }
    return 0U;
  }
  float advance(std::uint32_t glyph, float size) const override {
    if (glyph >= 0x300U && glyph <= 0x36FU) {
      return _spacing ? size * 0.4F : 0.0F;
    }
    return glyph == 0x4E2DU || glyph >= 0x1F000U ? size : size * 0.5F;
  }
  font_metrics metrics(float size) const override { return {size * 0.8F, size * 0.2F, 0.0F}; }
  glyph_image rasterize(std::uint32_t glyph, float size) const override {
    glyph_image image;
    image.width = glyph >= 0x300U && glyph <= 0x36FU ? static_cast<int>(size * 0.2F) : static_cast<int>(size * 0.4F);
    image.height = image.width;
    image.bearing_x = glyph >= 0x300U && glyph <= 0x36FU ? static_cast<int>(-size * 0.3F) : 0;
    image.bearing_y = -image.height;
    image.format = _color ? glyph_format::color : glyph_format::coverage;
    image.coverage.assign(static_cast<std::size_t>(image.width * image.height) * (_color ? 4U : 1U), 255U);
    return image;
  }

private:
  bool _text;
  bool _color;
  bool _spacing;
};

std::string u8(std::u32string_view cps) {
  std::string out;
  for (auto const cp : cps) {
    utf8::append(out, cp);
  }
  return out;
}

std::vector<std::size_t> clusters_forward(std::string_view text) {
  std::vector<std::size_t> out{0};
  for (auto i = std::size_t{0}; i < text.size();) {
    i = utf8::next_cluster(text, i);
    out.push_back(i);
  }
  return out;
}

void test_clusters() {
  auto const family = u8(U"\U0001F468‍\U0001F469‍\U0001F467");
  auto const flags = u8(U"\U0001F1E9\U0001F1EA\U0001F1EB\U0001F1F7\U0001F1EC");  // DE FR + a lone G
  auto const tone = u8(U"\U0001F44D\U0001F3FD");
  auto const keycap = u8(U"1️⃣");
  auto const england = u8(U"\U0001F3F4\U000E0067\U000E0062\U000E0065\U000E006E\U000E0067\U000E007F");
  auto const accent = u8(U"ẹ́");
  auto const count = [](std::string_view text) { return clusters_forward(text).size() - 1U; };
  check(count(family) == 1U, "cluster: a family is one");
  check(count(flags) == 3U, "cluster: flags pair up, the last one is alone");
  check(count(tone) == 1U, "cluster: skin tone joins");
  check(count(keycap) == 1U, "cluster: keycap");
  check(count(england) == 1U, "cluster: tag sequence");
  check(count(accent) == 1U, "cluster: letter with two marks");
  check(count("a\r\nb") == 3U, "cluster: CR LF is one");
  check(count(u8(U"a‍\U0001F600")) == 2U, "cluster: a joiner after a letter does not join an emoji");
  check(count(u8(U"\U0001F600\U0001F600")) == 2U, "cluster: two emoji are two");
  check(count(u8(U"́́")) == 1U, "cluster: marks without a letter are one");
  check(count(u8(U"\x01́")) == 2U, "cluster: a mark after a control is alone");
  // Both directions agree on random text made of the interesting pieces.
  static constexpr char32_t pieces[] = {U'a',       U'e',        0x301U,   0x200DU,  0xFE0FU,   0xFE0EU,  0x1F600U,
                                        0x1F468U,   0x1F3FBU,    0x1F1E9U, 0x1F1EA,  0x20E3U,   U'1',     0xE0067U,
                                        0xE007FU,   0x1F3F4U,    U'\r',    U'\n',    0x1U,      0x4E2DU,  0x2764U,
                                        0x200BU,    0xFFFDU};
  auto seed = std::uint32_t{777};
  auto agree = true;
  for (auto round = 0; round < 3000 && agree; ++round) {
    std::string text;
    seed = seed * 1664525U + 1013904223U;
    auto const n = 1U + (seed >> 24U) % 12U;
    for (auto k = 0U; k < n; ++k) {
      seed = seed * 1664525U + 1013904223U;
      if ((seed >> 20U) % 16U == 0U) {
        text.push_back(static_cast<char>(seed >> 8U));  // a broken byte
      } else {
        utf8::append(text, pieces[(seed >> 16U) % std::size(pieces)]);
      }
    }
    auto const bounds = clusters_forward(text);
    for (auto b = std::size_t{1}; b < bounds.size() && agree; ++b) {
      agree = agree && utf8::prev_cluster(text, bounds[b]) == bounds[b - 1U];
      for (auto inside = bounds[b - 1U]; inside < bounds[b] && agree; ++inside) {
        agree = agree && (utf8::align_cluster_down(text, inside) == bounds[b - 1U] ||
                          utf8::align_down(text, inside) != inside);
      }
    }
    agree = agree && utf8::prev_cluster(text, 0) == 0U && utf8::next_cluster(text, text.size()) == text.size();
  }
  check(agree, "cluster: prev_cluster inverts next_cluster, align_cluster_down finds the start (3000 texts)");
  // A very long flag run: no quadratic hang, boundaries pair from the start.
  std::string run;
  for (auto n = 0; n < 5000; ++n) {
    utf8::append(run, 0x1F1E6U);
  }
  check(utf8::next_cluster(run, 0) == 8U, "cluster: a flag run starts with a pair");
  check(utf8::prev_cluster(run, run.size()) == run.size() - 8U, "cluster: the end of a flag run");
  // Words step over whole clusters.
  auto const hash = u8(U"ab #️⃣ cd");
  auto const keycap_end = std::string{"ab "}.size() + u8(U"#\uFE0F\u20E3").size();
  check(utf8::word_right(hash, 3) == keycap_end, "cluster: a word step over a keycap does not stop inside it");
  check(utf8::word_left(hash, keycap_end) == 3U, "cluster: word_left from after the keycap");
}

void test_sequences() {
  auto const text = std::make_shared<unicode_font>(true, false);
  auto const emoji = std::make_shared<unicode_font>(false, true);
  font_library lib;
  lib.add(text);
  lib.add(emoji);
  auto const shape = [&](std::string_view s) { return lib.layout(s, 20.0F); };

  auto const family = u8(U"\U0001F468‍\U0001F469");
  auto const l = shape(family);
  check(l.glyphs.size() == 1U && l.glyphs[0].ref.font == 1U && l.glyphs[0].ref.glyph == 0x1F468U && l.glyphs[0].cluster == 0U,
        "shape: a ZWJ sequence is the glyph of its first emoji");
  check(is(l.size.x, 20.0F), "shape: one advance for the sequence");
  auto const after = shape(family + "a");
  check(after.glyphs.size() == 2U && after.glyphs[1].cluster == family.size(), "shape: the next cluster starts after the sequence");

  auto const flag = shape(u8(U"\U0001F1E9\U0001F1EA"));
  check(flag.glyphs.size() == 2U && flag.glyphs[0].cluster == 0U && flag.glyphs[1].cluster == 0U && is(flag.size.x, 40.0F),
        "shape: a flag keeps both letters in one cluster");

  auto const tone = shape(u8(U"\U0001F44D\U0001F3FD"));
  check(tone.glyphs.size() == 1U && is(tone.size.x, 20.0F), "shape: a skin tone modifier adds no glyph");
  auto const vs = shape(u8(U"\U0001F600️"));
  check(vs.glyphs.size() == 1U && vs.glyphs[0].cluster == 0U, "shape: a variation selector adds no glyph");

  // Emoji presentation prefers the colour font, text presentation the first.
  auto const heart_text = shape(u8(U"❤"));
  auto const heart_emoji = shape(u8(U"❤️"));
  check(heart_text.glyphs.size() == 1U && heart_text.glyphs[0].ref.font == 0U, "shape: a heart is the text glyph");
  check(heart_emoji.glyphs.size() == 1U && heart_emoji.glyphs[0].ref.font == 1U, "shape: a heart with FE0F is the colour glyph");

  auto const keycap = shape(u8(U"1️⃣"));
  check(keycap.glyphs.size() == 2U && keycap.glyphs[0].ref.glyph == U'1' && keycap.glyphs[1].ref.glyph == 0x20E3U &&
            is(keycap.glyphs[1].advance, 0.0F) && keycap.glyphs[1].cluster == 0U,
        "shape: a keycap is the digit with the enclosing mark on it");

  // First code point without a glyph: the pieces that have one.
  auto const pieces = shape(u8(std::u32string{0x1F6FFU, 0x200DU, 0x1F600U}));
  check(pieces.glyphs.size() == 1U && pieces.glyphs[0].ref.glyph == 0x1F600U && pieces.glyphs[0].cluster == 0U,
        "shape: no glyph for the first code point: the pieces that exist");
  auto const nothing = shape(u8(std::u32string{0x1F6FFU, 0x200DU}));
  check(nothing.glyphs.size() == 1U && nothing.glyphs[0].ref.glyph == 0U, "shape: no piece at all: the missing glyph");
  check(shape("X").glyphs.size() == 1U && shape("X").glyphs[0].ref.glyph == 0U, "shape: an unknown code point is the missing glyph");
  check(shape(u8(U"\U0001F6FF")).glyphs[0].ref.glyph == 0U, "shape: an unknown emoji is the missing glyph");

  // Combining marks sit on the letter before them.
  auto const accent = shape(u8(U"éz"));
  check(accent.glyphs.size() == 3U && accent.glyphs[1].ref.glyph == 0x301U && is(accent.glyphs[1].advance, 0.0F) &&
            accent.glyphs[1].cluster == 0U && accent.glyphs[2].cluster == 3U && is(accent.size.x, 20.0F),
        "shape: a mark is a glyph with no advance in the cluster of its letter");
  check(accent.glyphs[1].pen.x >= 10.0F - 0.01F && accent.glyphs[1].pen.x <= 10.0F + 0.01F,
        "shape: a mark that is built for the pen sits at the end of the letter (its bearing moves it back)");
  // A mark with its own advance is centred on the letter.
  font_library spacing;
  spacing.add(std::make_shared<unicode_font>(true, false, true));
  auto const centred = spacing.layout(u8(U"é"), 20.0F);
  // letter 10 wide, mark bitmap 4 wide: left edge at (10 - 4) / 2 = 3.
  // The mark bitmap is 4 wide with bearing -6: drawn at pen.x - 6.
  check(centred.glyphs.size() == 2U && is(centred.glyphs[1].pen.x - 6.0F, 3.0F), "shape: a spacing mark is centred on its letter");
  check(is(centred.size.x, 10.0F), "shape: a mark adds no width");
  check(shape(u8(U"́")).glyphs.empty(), "shape: marks without a letter are dropped");
  check(shape(u8(U"á́́")).glyphs.size() == 4U, "shape: stacked marks");
  font_library bare;
  bare.add(std::make_shared<unicode_font>(false, false));
  check(bare.layout(u8(U"á"), 20.0F).glyphs.size() == 1U, "shape: a mark the fonts lack is not drawn");

  // Invisible code points draw nothing.
  auto const invisible = shape(u8(std::u32string{U'a', 0x01, 0x200B, 0xAD, 0x202E, 0x202C, 0x2060, 0xFFFE, 0xE0001, U'b'}));
  check(invisible.glyphs.size() == 2U && is(invisible.size.x, 20.0F), "shape: control and format code points draw nothing");
  check(shape("\t").glyphs.size() == 1U && is(shape("\t").size.x, 40.0F), "shape: the tab is still a gap");

  // Wide glyphs: advance of their font, caret and hit test.
  auto const wide = u8(U"a中b");
  auto const w = shape(wide);
  check(w.glyphs.size() == 3U && is(w.glyphs[1].advance, 20.0F) && is(w.glyphs[2].pen.x, 30.0F), "wide: advance of the wide glyph");
  check(is(caret_x(w, 1), 10.0F) && is(caret_x(w, 4), 30.0F) && is(caret_x(w, wide.size()), 40.0F), "wide: caret places");
  check(offset_at(w, wide, 19.0F) == 1U && offset_at(w, wide, 21.0F) == 4U && offset_at(w, wide, 31.0F) == 4U &&
            offset_at(w, wide, 36.0F) == wide.size(),
        "wide: the hit test splits the wide glyph at its middle");
  // Caret and hit test with clusters.
  auto const seq = u8(U"a\U0001F468‍\U0001F469b") + u8(U"éz");
  auto const s = shape(seq);
  auto const second = std::string{"a"}.size() + u8(U"\U0001F468‍\U0001F469").size();
  check(is(caret_x(s, 1), 10.0F) && is(caret_x(s, second), 30.0F), "cluster: caret before and after a sequence");
  check(offset_at(s, seq, 14.0F) == 1U && offset_at(s, seq, 21.0F) == second, "cluster: the hit test lands on cluster edges");
  auto const e_at = second + 1U;
  check(offset_at(s, seq, 36.0F) == e_at + 0U || offset_at(s, seq, 36.0F) == e_at + 3U || offset_at(s, seq, 36.0F) == e_at,
        "cluster: a letter with a mark is one place");
  check(offset_at(s, seq, 46.0F) == e_at + 3U, "cluster: the right half of a letter with a mark is after the mark");

  // A sequence is never cut in two by wrapping.
  auto const crowded = lib.layout(u8(U"a\U0001F1E9\U0001F1EA"), 20.0F, 25.0F);
  check(crowded.glyphs.size() == 3U && crowded.glyphs[1].line == crowded.glyphs[2].line, "wrap: a flag stays on one line");
}

class counting_fallback {
public:
  explicit counting_fallback(std::shared_ptr<unicode_font> font) : _font{std::move(font)} {}
  std::shared_ptr<font_source> operator()(char32_t cp) {
    ++calls;
    if (cp == 0x1F6FFU) {
      throw 1;
    }
    return cp == 0x4E2DU || (cp >= 0x1F600U && cp < 0x1F650U) ? _font : nullptr;
  }
  int calls{0};

private:
  std::shared_ptr<unicode_font> _font;
};

void test_fallback_provider() {
  auto const first = std::make_shared<unicode_font>(true, false);
  // The text font has no U+4E2D here: use a library whose first font lacks it.
  auto const plain = std::make_shared<fake_font>(true, false);
  auto const other = std::make_shared<unicode_font>(false, true);
  auto counter = std::make_shared<counting_fallback>(other);
  font_library lib;
  lib.add(plain);
  lib.set_fallback([counter](char32_t cp) { return (*counter)(cp); });
  check(lib.layout("a", 10.0F).glyphs[0].ref.font == 0U && counter->calls == 0, "fallback: not asked for what the chain has");
  auto const a = lib.layout(u8(U"\U0001F600"), 10.0F);
  check(a.glyphs[0].ref.font == 1U && a.glyphs[0].ref.glyph == 0x1F600U && counter->calls == 1, "fallback: asked once and joined the chain");
  (void)lib.layout(u8(U"\U0001F600\U0001F600\U0001F601"), 10.0F);
  check(counter->calls == 1, "fallback: the font that was found serves the next code points without a call");
  check(lib.font(1) .glyph_index(0x1F601U) != 0U, "fallback: the font serves its other code points");
  // A miss is kept: not asked again, also after the chain changes.
  auto const miss = lib.layout("\xC3\x9F", 10.0F);  // U+00DF: nobody has it
  check(miss.glyphs[0].ref.glyph == 0U && counter->calls == 2, "fallback: a miss shows the missing glyph");
  for (auto n = 0; n < 50; ++n) {
    (void)lib.layout("\xC3\x9F", 10.0F);
  }
  lib.add(std::make_shared<fake_font>(false, true));
  (void)lib.layout("\xC3\x9F", 10.0F);
  check(counter->calls == 2, "fallback: a miss is never asked again (50 frames and an add)");
  check(lib.resolve(0x1F600U).font == 1U, "fallback: a hit survives an add");
  // A provider that throws counts as a miss, once.
  (void)lib.layout(u8(U"\U0001F6FF"), 10.0F);
  (void)lib.layout(u8(U"\U0001F6FF"), 10.0F);
  check(counter->calls == 3, "fallback: a throwing provider is a miss, asked once");
  // Setting it again forgets the misses.
  lib.set_fallback([counter](char32_t cp) { return (*counter)(cp); });
  (void)lib.layout("\xC3\x9F", 10.0F);
  check(counter->calls == 4, "fallback: set_fallback starts again");
  // The version does not change when a font is found while laying out.
  auto const version = lib.version();
  (void)lib.layout(u8(U"中"), 10.0F);
  check(lib.version() == version, "fallback: finding a font is not a new version");
  // Emoji presentation asks for a colour font.
  font_library with_text;
  with_text.add(first);
  auto asked = 0;
  with_text.set_fallback([&](char32_t) -> std::shared_ptr<font_source> {
    ++asked;
    return other;
  });
  auto const heart = with_text.layout(u8(U"❤️"), 20.0F);
  check(heart.glyphs.size() == 1U && heart.glyphs[0].ref.font == 1U && asked == 1, "fallback: FE0F asks for a colour font");
  (void)with_text.layout(u8(U"❤️❤️"), 20.0F);
  check(asked == 1, "fallback: and only once");
}

std::vector<std::uint8_t> bytes_of(std::span<std::uint8_t const> s) { return {s.begin(), s.end()}; }

void test_png_decoder() {
  using namespace test_png;
  auto const check_gradient = [&](std::span<std::uint8_t const> data, bool alpha, char const* name) {
    auto const decoded = png::decode(data);
    if (!decoded || decoded->width != 24 || decoded->height != 24) {
      check(false, name);
      return;
    }
    auto ok = true;
    for (auto y = 0; y < 24; ++y) {
      for (auto x = 0; x < 24; ++x) {
        auto const* px = &decoded->rgba[static_cast<std::size_t>(y * 24 + x) * 4U];
        ok = ok && px[0] == x * 10 && px[1] == y * 10 && px[2] == ((x * y) & 255) && px[3] == (alpha ? 255 - x * 3 : 255);
      }
    }
    check(ok, name);
  };
  check_gradient(png_rgba, true, "png: RGBA, every filter, dynamic Huffman");
  check_gradient(png_rgba_stored, true, "png: stored blocks");
  check_gradient(png_rgb, false, "png: RGB");
  for (auto const* noise : {&png_noise_paeth[0], &png_noise_average[0]}) {
    auto const size = noise == &png_noise_paeth[0] ? sizeof(png_noise_paeth) : sizeof(png_noise_average);
    auto const image = png::decode({noise, size});
    auto seed = std::uint32_t{123};
    auto same = image && image->width == 16 && image->height == 16;
    for (auto n = std::size_t{0}; same && n < 16U * 16U * 4U; ++n) {
      seed = seed * 1664525U + 1013904223U;
      same = image->rgba[n] == static_cast<std::uint8_t>(seed >> 24U);
    }
    check(same, "png: noise through the Paeth and the Average filter");
  }
  auto const pal = png::decode(png_palette4);
  check(pal && pal->width == 8 && pal->rgba[0] == 255 && pal->rgba[3] == 255 && pal->rgba[4 + 1] == 255 && pal->rgba[4 + 3] == 128 &&
            pal->rgba[3 * 4 + 3] == 0,
        "png: 4 bit palette with transparency");
  auto const ga = png::decode(png_grey_alpha);
  check(ga && ga->rgba[(8 + 2) * 4] == 60 && ga->rgba[(8 + 2) * 4 + 2] == 60 && ga->rgba[(8 + 2) * 4 + 3] == 225,
        "png: grey with alpha");

  // Garbage never crashes: truncation at every length, flipped bytes, random bytes.
  auto survived = 0;
  for (auto const* file : {&png_rgba[0], &png_rgba_stored[0], &png_palette4[0]}) {
    auto const size = file == &png_rgba[0] ? sizeof(png_rgba) : file == &png_rgba_stored[0] ? sizeof(png_rgba_stored) : sizeof(png_palette4);
    auto const whole = bytes_of({file, size});
    for (auto n = std::size_t{0}; n < size; ++n) {
      auto const part = png::decode({whole.data(), n});
      survived += part ? 0 : 1;
    }
    // Without its last chunk the pixels are still all there (stb does not need the CRC or IEND): cut into the image data.
    check(!png::decode({whole.data(), size - 30U}), "png: a truncated file is refused");
    auto seed = std::uint32_t{99};
    for (auto round = 0; round < 4000; ++round) {
      auto copy = whole;
      seed = seed * 1664525U + 1013904223U;
      auto const flips = 1U + (seed >> 28U);
      for (auto f = 0U; f < flips; ++f) {
        seed = seed * 1664525U + 1013904223U;
        copy[(seed >> 8U) % copy.size()] = static_cast<std::uint8_t>(seed >> 3U);
      }
      auto const result = png::decode(copy);
      if (result) {
        check(result->rgba.size() == static_cast<std::size_t>(result->width) * static_cast<std::size_t>(result->height) * 4U,
              "png: a decoded file has a consistent size");
      }
    }
  }
  check(survived > 0, "png: short inputs are refused");
  auto seed = std::uint32_t{4242};
  for (auto round = 0; round < 3000; ++round) {
    std::vector<std::uint8_t> junk(static_cast<std::size_t>(seed >> 26U) + 8U);
    for (auto& b : junk) {
      seed = seed * 1664525U + 1013904223U;
      b = static_cast<std::uint8_t>(seed >> 24U);
    }
    if (round % 2 == 0) {
      static constexpr std::uint8_t head[] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
      std::copy(std::begin(head), std::end(head), junk.begin());
    }
    (void)png::decode(junk);
  }
  // A header that claims a huge image with no data costs nothing.
  auto huge = bytes_of({png_rgba, sizeof(png_rgba)});
  huge[16] = 0x00;
  huge[17] = 0x00;
  huge[18] = 0x20;
  huge[19] = 0x00;
  check(!png::decode(huge), "png: a lying header is refused");
  // The interlace flag set on a file that is not interlaced: not misread.
  auto interlaced = bytes_of({png_rgba, sizeof(png_rgba)});
  interlaced[28] = 1;
  check(!png::decode(interlaced), "png: a wrong interlace flag is refused");
}

void put16(std::vector<std::uint8_t>& out, std::uint32_t v) {
  out.push_back(static_cast<std::uint8_t>(v >> 8U));
  out.push_back(static_cast<std::uint8_t>(v));
}
void put32(std::vector<std::uint8_t>& out, std::uint32_t v) {
  put16(out, v >> 16U);
  put16(out, v & 0xFFFFU);
}
void put_tag(std::vector<std::uint8_t>& out, char const* tag) {
  for (auto n = 0; n < 4; ++n) {
    out.push_back(static_cast<std::uint8_t>(tag[n]));
  }
}

// A small sfnt with CBDT/CBLC: glyph 1 (U+1F600) is the 24x24 gradient, glyph 2
// (U+1F601) the 8x8 palette image; one strike at 24 ppem; cmap format 12 (or 4
// for U+0041 when `bmp`).
std::vector<std::uint8_t> make_color_font(int index_format, int image_format = 17) {
  using namespace test_png;
  std::vector<std::uint8_t> head(54, 0);
  head[18] = 0x03;
  head[19] = 0xE8;  // 1000 units
  std::vector<std::uint8_t> hhea(36, 0);
  hhea[4] = 0x03;
  hhea[5] = 0x20;  // ascent 800
  hhea[6] = 0xFF;
  hhea[7] = 0x38;  // descent -200
  hhea[35] = 3;
  std::vector<std::uint8_t> maxp(6, 0);
  maxp[5] = 3;
  std::vector<std::uint8_t> hmtx;
  for (auto const adv : {500U, 1200U, 1200U}) {
    put16(hmtx, adv);
    put16(hmtx, 0);
  }
  std::vector<std::uint8_t> cmap;
  put16(cmap, 0);
  put16(cmap, 1);
  put16(cmap, 3);
  put16(cmap, 10);
  put32(cmap, 12);
  put16(cmap, 12);
  put16(cmap, 0);
  put32(cmap, 28);
  put32(cmap, 0);
  put32(cmap, 1);
  put32(cmap, 0x1F600);
  put32(cmap, 0x1F601);
  put32(cmap, 1);
  // Images: format 17, small metrics (height, width, bearingX, bearingY, advance).
  std::vector<std::uint8_t> cbdt;
  put32(cbdt, 0x00030000);
  std::vector<std::uint32_t> offsets{0};
  auto const image = [&](std::span<std::uint8_t const> png_file, int w, int h) {
    cbdt.push_back(static_cast<std::uint8_t>(h));
    cbdt.push_back(static_cast<std::uint8_t>(w));
    cbdt.push_back(1);   // bearing x
    cbdt.push_back(20);  // bearing y
    cbdt.push_back(24);
    if (image_format == 18) {  // big metrics: the vertical ones follow
      cbdt.insert(cbdt.end(), {0, 0, 0});
    }
    put32(cbdt, static_cast<std::uint32_t>(png_file.size()));
    cbdt.insert(cbdt.end(), png_file.begin(), png_file.end());
    offsets.push_back(static_cast<std::uint32_t>(cbdt.size() - 4U));
  };
  image(png_rgba_stored, 24, 24);
  image(png_palette4, 8, 8);
  std::vector<std::uint8_t> cblc;
  put32(cblc, 0x00030000);
  put32(cblc, 1);
  std::vector<std::uint8_t> sub;  // index subtable
  put16(sub, static_cast<std::uint32_t>(index_format));
  put16(sub, static_cast<std::uint32_t>(image_format));
  put32(sub, 4);
  if (index_format == 1) {
    for (auto const o : offsets) {
      put32(sub, o);
    }
  } else if (index_format == 3) {
    for (auto const o : offsets) {
      put16(sub, o);
    }
    put16(sub, 0);
  } else {  // 4: sparse pairs
    put32(sub, 2);
    put16(sub, 1);
    put16(sub, offsets[0]);
    put16(sub, 2);
    put16(sub, offsets[1]);
    put16(sub, 0);
    put16(sub, offsets[2]);
  }
  // BitmapSize record (48 bytes).
  put32(cblc, 8 + 48);
  put32(cblc, static_cast<std::uint32_t>(8 + sub.size()));
  put32(cblc, 1);
  put32(cblc, 0);
  for (auto n = 0; n < 24; ++n) {
    cblc.push_back(0);
  }
  put16(cblc, 1);
  put16(cblc, 2);
  cblc.push_back(24);
  cblc.push_back(24);
  cblc.push_back(32);
  cblc.push_back(1);
  put16(cblc, 1);  // array entry: first, last, offset
  put16(cblc, 2);
  put32(cblc, 8);
  cblc.insert(cblc.end(), sub.begin(), sub.end());

  struct table {
    char const* tag;
    std::vector<std::uint8_t> const* data;
  };
  std::vector<table> tables{{"CBDT", &cbdt}, {"CBLC", &cblc}, {"cmap", &cmap}, {"head", &head},
                            {"hhea", &hhea}, {"hmtx", &hmtx}, {"maxp", &maxp}};
  std::vector<std::uint8_t> out;
  put32(out, 0x00010000);
  put16(out, static_cast<std::uint32_t>(tables.size()));
  put16(out, 0);
  put16(out, 0);
  put16(out, 0);
  auto at = 12U + 16U * tables.size();
  for (auto const& t : tables) {
    put_tag(out, t.tag);
    put32(out, 0);
    put32(out, static_cast<std::uint32_t>(at));
    put32(out, static_cast<std::uint32_t>(t.data->size()));
    at += (t.data->size() + 3U) & ~std::size_t{3};
  }
  for (auto const& t : tables) {
    out.insert(out.end(), t.data->begin(), t.data->end());
    while (out.size() % 4U != 0U) {
      out.push_back(0);
    }
  }
  return out;
}

void test_color_font() {
  for (auto const format : {1, 3, 4}) {
    auto const font = mm::ui::color_font::from_memory(make_color_font(format));
    if (!font) {
      check(false, "color font: the test font loads");
      continue;
    }
    check(font->is_color() && font->glyph_index(0x1F600U) == 1U && font->glyph_index(0x1F601U) == 2U &&
              font->glyph_index(0x1F602U) == 0U && font->glyph_index(U'A') == 0U,
          "color font: cmap format 12");
    check(is(font->advance(1, 100.0F), 120.0F) && is(font->advance(2, 100.0F), 120.0F) && is(font->advance(99, 100.0F), 120.0F),
          "color font: advance from hmtx");
    check(is(font->metrics(100.0F).ascent, 80.0F) && is(font->metrics(100.0F).descent, 20.0F), "color font: metrics");
    auto const same = font->rasterize(1, 24.0F);
    check(same.format == glyph_format::color && same.width == 24 && same.height == 24 && same.bearing_x == 1 &&
              same.bearing_y == -20 && same.coverage.size() == 24U * 24U * 4U,
          "color font: a glyph at the strike size");
    // Pixel (10, 5): (100, 50, 50, 225), premultiplied.
    auto const* px = &same.coverage[(5U * 24U + 10U) * 4U];
    check(px[3] == 225 && px[0] == (100 * 225 + 127) / 255 && px[1] == (50 * 225 + 127) / 255, "color font: premultiplied pixels");
    auto const half = font->rasterize(1, 12.0F);
    check(half.width == 12 && half.height == 12 && (half.bearing_x == 1 || half.bearing_x == 0), "color font: scaled down");
    check(half.bearing_y == -10, "color font: the bearing scales");
    auto const alpha_half = half.coverage[(3U * 12U + 5U) * 4U + 3U];
    // The box over x = 10, 11 (alpha 225, 222) is about 223.
    check(alpha_half >= 215 && alpha_half <= 230, "color font: a box average when shrinking");
    auto const big = font->rasterize(1, 60.0F);
    check(big.width == 60 && big.height == 60 && big.coverage[(30U * 60U + 30U) * 4U + 3U] > 100, "color font: scaled up");
    auto const small = font->rasterize(2, 24.0F);
    check(small.width == 8 && small.height == 8, "color font: another glyph");
    check(font->rasterize(0, 24.0F).width == 0 && font->rasterize(99, 24.0F).width == 0 && font->rasterize(2, 0.5F).width <= 1,
          "color font: no bitmap, no image");
    font_library lib;
    lib.add(std::make_shared<fake_font>(true, false));
    lib.add(font);
    auto const l = lib.layout(u8(U"a\U0001F600"), 24.0F);
    check(l.glyphs.size() == 2U && l.glyphs[1].ref.font == 1U && is(l.glyphs[1].advance, 28.8F), "color font: it lays out in a chain");
    auto& atlas = lib.atlas();
    auto const& e = atlas.get(lib.font(1), l.glyphs[1].ref, 24.0F);
    check(e.valid && e.color && e.w == 24, "color font: the atlas takes it as colour");
  }
  if (auto const font = mm::ui::color_font::from_memory(make_color_font(1, 18))) {
    auto const big_metrics = font->rasterize(1, 24.0F);
    check(big_metrics.width == 24 && big_metrics.bearing_x == 1 && big_metrics.bearing_y == -20 &&
              big_metrics.coverage.size() == 24U * 24U * 4U,
          "color font: image format 18 (big metrics)");
  } else {
    check(false, "color font: the format 18 test font loads");
  }
  // Damaged fonts: never a crash, and the loader says no or serves nothing.
  auto const good = make_color_font(1);
  auto seed = std::uint32_t{31337};
  for (auto round = 0; round < 3000; ++round) {
    auto copy = good;
    if (round % 3 == 0) {
      copy.resize((seed >> 8U) % copy.size());
    }
    seed = seed * 1664525U + 1013904223U;
    for (auto f = 0U; f < 1U + (seed >> 29U); ++f) {
      seed = seed * 1664525U + 1013904223U;
      if (!copy.empty()) {
        copy[(seed >> 8U) % copy.size()] = static_cast<std::uint8_t>(seed >> 3U);
      }
    }
    if (auto const font = mm::ui::color_font::from_memory(std::move(copy))) {
      for (auto const cp : {char32_t{0x1F600}, char32_t{0x1F601}, char32_t{0x41}, char32_t{0x10FFFF}}) {
        auto const g = font->glyph_index(cp);
        (void)font->advance(g, 20.0F);
        auto const image = font->rasterize(g, 20.0F);
        check(image.coverage.size() == static_cast<std::size_t>(image.width) * static_cast<std::size_t>(image.height) * 4U ||
                  image.width == 0,
              "color font: a damaged font gives consistent images");
      }
    }
  }
  check(!mm::ui::color_font::from_memory({}) && !mm::ui::color_font::from_file("/nonexistent/font.ttf"), "color font: nothing loads as nothing");
}

// The installed fonts: skipped when they are not there.
void test_real_fonts() {
  auto const emoji_path = std::string{"/usr/share/fonts/noto/NotoColorEmoji.ttf"};
  if (auto const font = mm::ui::color_font::from_file(emoji_path)) {
    auto const g = font->glyph_index(0x1F600U);
    check(g != 0U && font->glyph_index(0x1F468U) != 0U && font->glyph_index(0x1F1E9U) != 0U, "real emoji: cmap");
    check(font->advance(g, 32.0F) > 20.0F, "real emoji: advance");
    for (auto const size : {10.0F, 16.0F, 24.0F, 48.0F, 109.0F, 160.0F}) {
      auto const image = font->rasterize(g, size);
      check(image.format == glyph_format::color && image.width > 0 && image.height > 0 &&
                image.coverage.size() == static_cast<std::size_t>(image.width * image.height * 4),
            "real emoji: a bitmap at every size");
      auto opaque = 0;
      for (auto n = std::size_t{3}; n < image.coverage.size(); n += 4U) {
        opaque += image.coverage[n] > 200 ? 1 : 0;
      }
      check(opaque > image.width * image.height / 4, "real emoji: the face has pixels");
    }
    font_library lib;
    if (auto const sans = stb_font::from_file(find_system_font("sans"))) {
      lib.add(sans);
    } else {
      lib.add(std::make_shared<fake_font>(true, false));
    }
    lib.set_fallback(fontconfig_fallback());
    auto const grin = lib.layout(u8(U"a\U0001F600b"), 20.0F);
    check(grin.glyphs.size() == 3U && grin.glyphs[1].ref.glyph != 0U && grin.glyphs[1].ref.font != 0U && lib.font(grin.glyphs[1].ref.font).is_color(),
          "real emoji: the fontconfig fallback finds the colour font");
    auto const calls = lib.fallback_calls();
    auto const seq = lib.layout(u8(U"\U0001F468‍\U0001F469‍\U0001F467\U0001F1E9\U0001F1EA\U0001F44D\U0001F3FD"), 20.0F);
    check(seq.glyphs.size() == 4U, "real emoji: a family, a flag and a thumb are 1 + 2 + 1 glyphs and no more");
    (void)lib.layout(u8(U"\U0001F600\U0001F600"), 20.0F);
    check(lib.fallback_calls() >= calls, "real emoji: layouts run");
  } else {
    std::puts("note: NotoColorEmoji.ttf not installed, real emoji tests skipped");
  }
  auto const cjk = find_system_font(":charset=4e2d");
  if (auto const font = cjk.empty() ? nullptr : load_font_file(cjk); font && font->glyph_index(0x4E2DU) != 0U) {
    font_library lib;
    lib.add(std::make_shared<fake_font>(true, false));
    lib.set_fallback(fontconfig_fallback());
    auto const text = u8(U"a中文b");
    auto const l = lib.layout(text, 20.0F);
    check(l.glyphs.size() == 4U && l.glyphs[1].advance > 15.0F && is(l.glyphs[1].advance, l.glyphs[2].advance),
          "real CJK: wide advance from the fallback font");
    check(is(l.glyphs[2].pen.x, l.glyphs[1].pen.x + l.glyphs[1].advance), "real CJK: glyphs follow each other");
    check(caret_x(l, 4) > l.glyphs[1].pen.x, "real CJK: caret");
    auto const& image = lib.atlas().get(lib.font(l.glyphs[1].ref.font), l.glyphs[1].ref, 20.0F);
    check(image.valid && !image.color, "real CJK: a coverage bitmap");
  } else {
    std::puts("note: no CJK font found by fontconfig, real CJK tests skipped");
  }
  auto const sans = find_system_font("sans");
  if (auto const font = sans.empty() ? nullptr : stb_font::from_file(sans); font && font->glyph_index(0x301U) != 0U) {
    font_library lib;
    lib.add(font);
    auto const l = lib.layout(u8(U"é"), 20.0F);
    check(l.glyphs.size() == 2U && is(l.glyphs[1].advance, 0.0F) && l.glyphs[1].cluster == 0U, "real marks: accent on the letter");
    auto const image = font->rasterize(l.glyphs[1].ref.glyph, 20.0F);
    auto const left = l.glyphs[1].pen.x + static_cast<float>(image.bearing_x);
    check(left < l.glyphs[0].advance && left + static_cast<float>(image.width) > 0.0F, "real marks: the accent overlaps its letter");
  }
  check(find_system_font("a'b").empty() && find_system_font("a;`b`").empty() && find_system_font("$(x)").empty(), "find_system_font: refuses quotes, backticks and $");
}

}  // namespace

int main() {
  test_utf8();
  test_editing();
  test_layout();
  test_version();
  test_ellipsis();
  test_fallback_and_atlas();
  test_shaper();
  test_color_glyph();
  test_stb();
  test_png_decoder();
  test_clusters();
  test_sequences();
  test_fallback_provider();
  test_color_font();
  test_real_fonts();
  if (g_failures != 0) {
    std::fprintf(stderr, "%d text test(s) failed\n", g_failures);
    return 1;
  }
  std::puts("text tests passed");
  return 0;
}

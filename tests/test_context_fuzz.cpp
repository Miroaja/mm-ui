// Randomized test of the context: random UIs and random event streams, with
// the checks of what must always hold. Run it with the sanitizers:
//   make fuzz        (AddressSanitizer + UBSan, many seeds)
//   make check       (the same without sanitizers, few seeds)
//
// What is random: nesting, sizes (zero, huge, fixed, growing), padding, gaps,
// floating nodes, clips, pinned and snapped motion, widgets (also with empty
// ranges), splitters, panes (with and without the context in the body, with
// and without a host for native windows), repeated names, layout reads (the
// dry pass), a dock space with panels (dragged, torn off, closed, saved and
// loaded back, also as damaged text), the theme, the size and the scale of the window, and pointer
// events anywhere, also far outside the window and in any order. Text fields
// get random keys (editing, selection, clipboard, undo) and random typed text,
// values with broken UTF-8 and huge values, a clipboard with garbage, or none.
//
// What must hold: nothing crashes or reads outside a buffer, every drawn
// rectangle is finite, the draw list is consistent, the same seed gives the
// same result, and a UI that is balanced does not report misuse.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <mm/ui.hpp>

namespace {

using namespace mm::ui;

struct rng {
  std::uint64_t state;
  explicit rng(std::uint64_t seed) : state{seed * 0x9e3779b97f4a7c15ULL + 7U} {}
  std::uint64_t next() {
    state ^= state << 13U;
    state ^= state >> 7U;
    state ^= state << 17U;
    return state;
  }
  float unit() { return static_cast<float>(next() >> 40U) / 16777216.0F; }
  int below(int n) { return static_cast<int>(next() % static_cast<std::uint64_t>(n)); }
  bool chance(int percent) { return below(100) < percent; }
};

std::uint64_t mix(std::uint64_t h, std::uint64_t v) {
  h ^= v + 0x9e3779b97f4a7c15ULL + (h << 6U) + (h >> 2U);
  return h;
}

std::uint64_t bits(float v) { return std::bit_cast<std::uint32_t>(v); }

int g_failures = 0;

// What the run exercised, to see that the random UIs are not trivial.
struct coverage {
  std::uint64_t frames{0};
  std::uint64_t vertices{0};
  std::uint64_t hook_calls{0};
  std::uint64_t dry_frames{0};
  std::uint64_t pointer_wanted{0};
  std::uint64_t limits{0};
  std::uint64_t field_changes{0};
  std::uint64_t docked{0};  // panels in the dock tree, summed over frames
} g_cover;
void fail(char const* what, int seed, int frame) {
  ++g_failures;
  if (g_failures <= 12) {
    std::fprintf(stderr, "FAIL (seed %d, frame %d): %s\n", seed, frame, what);
  }
}

sizing random_sizing(rng& r) {
  switch (r.below(7)) {
    case 0: return px(r.chance(10) ? 0.0F : r.unit() * 300.0F);
    case 1: return px(r.chance(50) ? 1.0e6F : r.unit() * 40.0F);
    case 2: return fit();
    case 3: return grow(r.chance(15) ? 0.0F : r.unit() * 3.0F, r.chance(30) ? r.unit() * 80.0F : 0.0F,
                        r.chance(30) ? 60.0F + r.unit() * 200.0F : infinity);
    case 4: return percent(r.unit() * 1.5F);
    case 5: return grow();
    default: return fit(r.unit() * 30.0F, 40.0F + r.unit() * 100.0F);
  }
}

alignment random_alignment(rng& r) {
  switch (r.below(4)) {
    case 0: return alignment::start;
    case 1: return alignment::center;
    case 2: return alignment::end;
    default: return alignment::space_between;
  }
}

motion random_motion(rng& r) {
  switch (r.below(3)) {
    case 0: return motion::smooth;
    case 1: return motion::none;
    default: return motion::pinned;
  }
}

// A name from a small set: names repeat on purpose.
std::string random_name(rng& r) { return "n" + std::to_string(r.below(6)); }

// Squares of different widths; code points above U+3000 are not in it.
class fuzz_font final : public font_source {
public:
  std::uint32_t glyph_index(char32_t cp) const override { return cp < 0x3000U ? static_cast<std::uint32_t>(cp) : 0U; }
  float advance(std::uint32_t glyph, float size) const override { return size * (0.4F + static_cast<float>(glyph % 3U) * 0.2F); }
  font_metrics metrics(float size) const override { return {size * 0.8F, size * 0.25F, size * 0.1F}; }
  glyph_image rasterize(std::uint32_t glyph, float size) const override {
    glyph_image image;
    if (glyph % 7U == 0U) {
      return image;
    }
    image.width = std::max(1, static_cast<int>(size * 0.5F));
    image.height = std::max(1, static_cast<int>(size * 0.7F));
    image.bearing_y = -image.height;
    image.coverage.assign(static_cast<std::size_t>(image.width) * static_cast<std::size_t>(image.height), 200U);
    return image;
  }
};

// A colour font with some emoji; another font offers the rest through the
// fallback provider (some code points are refused, some throw).
class fuzz_emoji_font final : public font_source {
public:
  bool is_color() const override { return true; }
  std::uint32_t glyph_index(char32_t cp) const override {
    return (cp >= 0x1F600U && cp < 0x1F680U) || (cp >= 0x1F1E6U && cp <= 0x1F1FFU) ? static_cast<std::uint32_t>(cp) : 0U;
  }
  float advance(std::uint32_t, float size) const override { return size * 1.2F; }
  font_metrics metrics(float size) const override { return {size * 0.9F, size * 0.2F, 0.0F}; }
  glyph_image rasterize(std::uint32_t glyph, float size) const override {
    glyph_image image;
    if (glyph % 5U == 0U) {
      return image;
    }
    image.format = glyph_format::color;
    image.width = std::max(1, static_cast<int>(size));
    image.height = image.width;
    image.bearing_y = -image.height;
    image.coverage.assign(static_cast<std::size_t>(image.width) * static_cast<std::size_t>(image.height) * 4U, 120U);
    return image;
  }
};

// Pieces of emoji sequences and combining marks.
char32_t random_piece(rng& r) {
  static constexpr char32_t pieces[] = {0x301U,   0x323U,   0x200DU,  0xFE0FU,  0xFE0EU, 0x20E3U,  0x1F600U, 0x1F64FU,
                                        0x1F468U, 0x1F3FBU, 0x1F3FFU, 0x1F1E6U, 0x1F1FFU, 0xE0067U, 0xE007FU, 0x1F3F4U,
                                        0x2764U,  0x4E2DU,  U'1',     U'#',     0x200BU,  0x00ADU,  0xFFFEU,  0x1F6FFU};
  return pieces[r.below(static_cast<int>(std::size(pieces)))];
}

bool valid_utf8(std::string_view text) {
  for (std::size_t i = 0; i < text.size();) {
    auto const start = i;
    if (utf8::decode(text, i) == utf8::replacement && text.substr(start, i - start) != "\xEF\xBF\xBD") {
      return false;
    }
  }
  return true;
}

// Random text, with broken UTF-8 on purpose. The strings live in a ring: the
// options are used at once.
std::string_view random_text(rng& r) {
  static std::string ring[64];
  static std::size_t next = 0;
  auto& s = ring[next++ % 64U];
  s.clear();
  auto const length = r.below(24);
  for (auto n = 0; n < length; ++n) {
    if (r.chance(15)) {
      utf8::append(s, random_piece(r));
      continue;
    }
    switch (r.below(6)) {
      case 0: s.push_back(static_cast<char>(r.below(256))); break;
      case 1: utf8::append(s, static_cast<char32_t>(r.below(0x4000))); break;
      case 2: s.push_back(' '); break;
      case 3: s.push_back('\n'); break;
      case 4: utf8::append(s, static_cast<char32_t>(0xE000 + r.below(0x100))); break;
      default: s.push_back(static_cast<char>('a' + r.below(26))); break;
    }
  }
  return s;
}

node_options random_options(rng& r) {
  node_options o;
  if (r.chance(15)) {
    o.text = text_style{.content = random_text(r), .size = r.chance(50) ? 0.0F : r.unit() * 40.0F,
                        .align = static_cast<alignment>(r.below(3))};
    if (r.chance(40)) {
      o.text->wrap = text_wrap_style{r.chance(30) ? r.unit() * 120.0F : 0.0F};
    }
    if (r.chance(40)) {
      o.text->ellipsis = ellipsis_style{r.chance(50) ? U'\u2026' : static_cast<char32_t>(0xE000 + r.below(0x100))};
    }
  }
  if (r.chance(60)) {
    o.id = {};
  }
  o.width = random_sizing(r);
  o.height = random_sizing(r);
  if (r.chance(50)) {
    o.padding = edges{r.unit() * 12.0F, r.unit() * 12.0F, r.unit() * 12.0F, r.unit() * 12.0F};
  }
  o.gap = r.chance(50) ? r.unit() * 10.0F : 0.0F;
  o.justify = random_alignment(r);
  o.align_items = random_alignment(r);
  o.clip = r.chance(20);
  o.content = {r.chance(30) ? r.unit() * 50.0F : 0.0F, r.chance(30) ? r.unit() * 30.0F : 0.0F};
  o.floating = r.chance(12);
  o.offset = {r.unit() * 500.0F - 50.0F, r.unit() * 400.0F - 50.0F};
  o.fill = {r.unit(), r.unit(), r.unit(), r.chance(8) ? 0.0F : 1.0F};
  if (r.chance(30)) {
    o.border = border_style{.tint = {r.unit(), r.unit(), r.unit(), 1.0F}, .width = r.unit() * 4.0F};
  }
  o.radius = r.chance(40) ? r.unit() * 30.0F : 0.0F;
  o.interactive = r.chance(30);
  o.blocks_pointer = r.chance(8);
  o.visible = !r.chance(10);
  o.layout_motion = random_motion(r);
  o.keep_inside = !r.chance(30);
  if (r.chance(5)) {
    o.limits_window = window_limit{.padding = r.unit() * 20.0F};
  }
  if (!r.chance(30)) {
    o.shadow = shadow_style{};
  }
  o.drives_layout = r.chance(5);
  if (r.chance(15)) {
    o.margin = edges{r.unit() * 10.0F, r.unit() * 10.0F, r.unit() * 10.0F, r.unit() * 10.0F};
  }
  if (r.chance(8)) {
    o.aspect = aspect_style{.ratio = 0.2F + r.unit() * 3.0F,
                            .follow = r.chance(50) ? aspect_follow::height : aspect_follow::width};
  }
  if (r.chance(12)) {
    o.shrink = shrink_style{.weight = r.chance(10) ? 0.0F : r.unit() * 3.0F};
  }
  if (r.chance(10)) {
    o.wrap = wrap_style{.line_gap = r.chance(50) ? r.unit() * 8.0F : 0.0F, .line_align = random_alignment(r)};
  }
  if (r.chance(8)) {
    grid_style g;
    for (auto n = r.below(5); n > 0; --n) {
      g.columns.push_back(random_sizing(r));
    }
    for (auto n = r.below(4); n > 0; --n) {
      g.rows.push_back(random_sizing(r));
    }
    g.row_gap = r.chance(50) ? r.unit() * 8.0F : 0.0F;
    g.auto_row = r.chance(50) ? fit() : random_sizing(r);
    o.grid = std::move(g);
  }
  if (r.chance(10)) {
    o.cell = grid_cell{.column_span = 1 + r.below(3), .row_span = 1 + r.below(2)};
  }
  if (r.chance(5)) {
    o.focus_scope = focus_scope_style{.autofocus = r.chance(60), .restore = r.chance(60)};
  }
  if (r.chance(4)) {
    o.uses_keys = static_cast<key_use>(r.below(32));
  }
  return o;
}

struct program {
  std::uint64_t seed;
  rng r;
  bool flags[6]{};
  float values[6]{};
  float sizes[3]{100.0F, 150.0F, 200.0F};
  std::string fields[4];  // the first two start as valid UTF-8, the others as anything
  std::string clipboard;
  std::map<std::string, std::unique_ptr<context>> hosted;  // native windows
  int hook_calls{0};
  bool balanced{true};
  bool dock_open[4]{true, true, true, true};
  int dock_mode{0};  // drop, outer and maximize options of the dock space
  std::size_t list_count{0};
  float list_height{24.0F};
  std::size_t list_overscan{2};
  std::vector<std::size_t> list_declared;  // the rows of the last pass
  explicit program(std::uint64_t s) : seed{s}, r{s} {}
};

void build(context& ui, program& p, int depth, int& budget);

void build_leaf(context& ui, program& p) {
  auto& r = p.r;
  switch (r.below(11)) {
    case 0: ui.box(random_options(r)); break;
    case 1: (void)ui.button(random_name(r), random_options(r)); break;
    case 2: (void)ui.checkbox(random_name(r), p.flags[r.below(6)]); break;
    case 3: {
      auto& v = p.values[r.below(6)];
      auto const low = r.unit() * 4.0F - 2.0F;
      auto const high = r.chance(15) ? low : low + r.unit() * 6.0F;  // also an empty range
      (void)ui.slider(random_name(r), v, low, high);
      break;
    }
    case 4: {
      auto const direction = r.chance(50) ? axis::row : axis::column;
      auto const low = r.unit() * 80.0F;
      (void)ui.splitter(random_name(r), p.sizes[r.below(3)], direction, low, low + r.unit() * 200.0F);
      break;
    }
    case 5: (void)ui.rect_of(random_name(r)); break;  // makes a dry pass
    case 9: {
      auto o = random_options(r);
      if (r.chance(40)) {
        o.placeholder = placeholder_style{.content = random_text(r)};
      }
      g_cover.field_changes += ui.text_field(random_name(r), p.fields[r.below(4)], o) ? 1U : 0U;
      break;
    }
    case 6: ui.box({.width = px(r.unit() * 40.0F), .height = px(r.unit() * 40.0F), .fill = ui.theme.accent}); break;
    case 7: (void)ui.presented_of(random_name(r)); break;
    default: ui.box({}); break;
  }
}

void build_pane(context& ui, program& p, int depth, int& budget) {
  auto& r = p.r;
  window_options o;
  o.at = {r.unit() * 400.0F - 20.0F, r.unit() * 300.0F - 20.0F};
  o.size = r.chance(30) ? vec2{40.0F + r.unit() * 200.0F, 30.0F + r.unit() * 150.0F} : vec2{};
  if (r.chance(30)) {
    o.resizable = r.chance(50);
  }
  if (r.chance(10)) {
    o.placement = placement::native;
    o.fit = r.chance(50);
    o.floating = r.chance(50);
  }
  auto const name = random_name(r);
  if (r.chance(50)) {
    ui.window(name, o, [&](context& inside) { build(inside, p, depth + 1, budget); });
  } else {
    ui.window(name, o, [&] { build(ui, p, depth + 1, budget); });
  }
}

// A dock space with four panels (two take the context, so they can tear off).
// It uses no random numbers: the passes of a frame must declare the same.
void build_dock(context& ui, program& p) {
  dock_options options{.width = px(500.0F), .height = px(350.0F), .min_size = 40.0F};
  if ((p.dock_mode & 1) != 0) {
    options.drop.reset();
  }
  if ((p.dock_mode & 2) != 0) {
    options.outer = dock::outer_drop_options{};
  }
  if ((p.dock_mode & 4) != 0) {
    options.maximize = maximize_options{.double_click = (p.dock_mode & 8) == 0, .button = true};
  }
  if ((p.dock_mode & 16) != 0) {
    options.maximize.reset();
  }
  ui.dock_space("dock", options, [&] {
    for (auto i = 0; i < 4; ++i) {
      auto const name = std::string{"d"} + std::to_string(i);
      window_options o;
      o.at = {20.0F + 30.0F * static_cast<float>(i), 30.0F};
      o.dock = dock_style{.title = i == 3 ? std::string_view{} : std::string_view{"tab"},
                          .open = i == 0 ? nullptr : &p.dock_open[i],
                          .start_docked = i % 2 == 0};
      if (i % 2 == 0) {
        ui.window(name, o, [&](context& inside) { inside.label("docked", {.id = "l"}); });
      } else {
        ui.window(name, o, [&] { ui.box({.width = px(60.0F), .height = px(40.0F), .fill = ui.theme.accent}); });
      }
    }
  });
}

// A virtualised list. It uses no random numbers (the passes must declare the same).
void build_list(context& ui, program& p) {
  p.list_declared.clear();
  ui.list("vlist", {.width = px(200.0F), .height = px(150.0F), .floating = true, .offset = {560.0F, 60.0F}},
          p.list_count, list_style{.item_height = p.list_height, .overscan = p.list_overscan}, [&](std::size_t i) {
            p.list_declared.push_back(i);
            if (i % 3U == 0U) {
              (void)ui.button("b", {.width = grow(), .height = px(p.list_height * 0.5F)});
            } else {
              ui.box({.width = px(30.0F), .height = px(4.0F), .fill = ui.theme.accent});
            }
          });
}

void build(context& ui, program& p, int depth, int& budget) {
  auto& r = p.r;
  auto const count = 1 + r.below(4);
  for (auto i = 0; i < count && budget > 0; ++i) {
    --budget;
    auto const kind = r.below(12);
    std::optional<context::id_guard> key;
    if (r.chance(10)) {
      if (r.chance(50)) {
        key.emplace(ui.scoped_id(r.below(5)));
      } else {
        key.emplace(ui.scoped_id(std::string_view{random_name(r)}));
      }
    }
    if (depth >= 7 || kind < 4) {
      build_leaf(ui, p);
    } else if (kind == 11) {
      build_pane(ui, p, depth, budget);
    } else if (kind == 10) {
      if (r.chance(50)) {
        ui.panel(random_options(r), [&] { build(ui, p, depth + 1, budget); });
      } else {
        // A scroll region: a size is needed, and it nests.
        auto o = random_options(r);
        o.width = r.chance(50) ? px(40.0F + r.unit() * 260.0F) : grow();
        o.height = px(30.0F + r.unit() * 150.0F);
        ui.scroll(random_name(r), o, [&] { build(ui, p, depth + 1, budget); });
      }
    } else {
      auto const o = random_options(r);
      auto const body = [&] { build(ui, p, depth + 1, budget); };
      switch (kind % 4) {
        case 0: ui.row(o, body); break;
        case 1: ui.column(o, body); break;
        case 2: ui.stack(o, body); break;
        default: ui.grid(o, body); break;
      }
    }
  }
}

// Runs one seed. Returns a hash of everything that was drawn.
// What can be seen: for every quad of the draw list whose box meets its clip
// and the window, a hash of its corners and colours (in order). Culling may
// only drop what cannot be seen, so this is the same with it on or off.
std::uint64_t visible_hash(draw_list const& draw, vec2 size, std::size_t* count) {
  std::uint64_t h = 0;
  auto const view = rect{0.0F, 0.0F, size.x, size.y};
  auto const items = draw.instances();
  for (auto const& command : draw.commands()) {
    if (command.texture == glyph_texture) {
      continue;  // a tiny atlas drops glyphs that were asked for: culling asks for fewer
    }
    for (auto k = command.first; k < command.first + command.count; ++k) {
      auto const corners = draw.expand(items[k]);
      auto const& a = corners[0];
      auto const& c = corners[2];
      auto const box = rect{std::min(a.position.x, c.position.x), std::min(a.position.y, c.position.y),
                            std::abs(c.position.x - a.position.x), std::abs(c.position.y - a.position.y)};
      if (intersect(intersect(box, command.clip), view).empty()) {
        continue;
      }
      ++*count;
      for (auto q = 0U; q < 4U; ++q) {
        auto const& v = corners[q];
        h = mix(h, bits(v.position.x));
        h = mix(h, bits(v.position.y));
        h = mix(h, bits(v.local.x));
        h = mix(h, bits(v.local.y));
        h = mix(h, v.fill);
        h = mix(h, v.border_color);
      }
      // The index of a blur shifts when an earlier node is culled: hash what it is.
      if (command.blur != 0U) {
        auto const& blur = draw.blurs()[command.blur - 1U];
        h = mix(h, bits(blur.radius));
        h = mix(h, static_cast<std::uint64_t>(blur.mode));
        h = mix(h, static_cast<std::uint64_t>(blur.algorithm));
      }
    }
  }
  for (auto const& b : draw.blurs()) {
    if (b.scope_end == ~std::uint32_t{0} && b.mode == blur_mode::mask) {
      h = mix(h, 0xDEADU);  // an open scope would show up as a difference
    }
  }
  return h;
}

std::vector<std::uint64_t>* g_trace = nullptr;
bool g_cull = true;
std::size_t g_visible_quads = 0;

std::uint64_t run(int seed, int frames) {
  program p{static_cast<std::uint64_t>(seed)};
  for (auto& v : p.values) {
    v = p.r.unit();
  }
  for (auto n = 0; n < 4; ++n) {
    auto& field = p.fields[n];
    auto const length = p.r.chance(2) ? 600 : p.r.below(40);  // some are long
    for (auto k = 0; k < length; ++k) {
      if (n >= 2 && p.r.chance(15)) {
        field.push_back(static_cast<char>(p.r.below(256)));  // broken UTF-8
      } else if (p.r.chance(20)) {
        utf8::append(field, static_cast<char32_t>(0x80 + p.r.below(0x3000)));
      } else if (p.r.chance(20)) {
        utf8::append(field, random_piece(p.r));
      } else {
        field.push_back(p.r.chance(12) ? ' ' : static_cast<char>('a' + p.r.below(26)));
      }
    }
  }
  font_library fonts{32, 64};
  fonts.add(std::make_shared<fuzz_font>());
  if (p.r.chance(60)) {
    auto const emoji = std::make_shared<fuzz_emoji_font>();
    fonts.set_fallback([emoji](char32_t cp) -> std::shared_ptr<font_source> {
      if (cp % 11U == 0U) {
        throw 1;
      }
      return cp % 3U == 0U ? nullptr : emoji;
    });
  }
  context ui;
  ui.theme.cull = g_cull;
  ui.set_fonts(&fonts);
  if (!p.r.chance(25)) {
    // A clipboard with garbage, sometimes huge; some seeds have none (the context's own).
    ui.set_clipboard(
      [&p] { return p.clipboard; }, [&p](std::string_view text) { p.clipboard = text.substr(0, 100000); });
    p.clipboard = std::string{random_text(p.r)} + std::string(p.r.chance(5) ? 1500U : 0U, 'x') + "\xFF\n\t\x01";
  }
  context* current_host = nullptr;
  ui.set_native_window_hook([&](std::string_view id, window_options const&, std::function<void(context&)> body) {
    ++p.hook_calls;
    auto& host = p.hosted[std::string{id}];
    if (!host) {
      host = std::make_unique<context>();
      host->set_fonts(&fonts);
    }
    current_host = host.get();
    host->frame(static_cast<double>(p.hook_calls) / 60.0, {300.0F, 200.0F}, 1.0F, [&] { body(*host); });
  });
  (void)current_host;

  static constexpr float scales[] = {1.0F, 4.0F / 3.0F, 2.0F, 0.5F, 1.5F, 1.25F};
  std::uint64_t hash = 0;
  double time = 0.0;
  for (auto frame = 0; frame < frames; ++frame) {
    auto& r = p.r;
    if (frame == frames / 2) {
      fonts.add(std::make_shared<fuzz_font>());  // layouts made before are stale
    }
    // The window: sometimes it changes size or scale.
    auto const size = r.chance(10) ? vec2{40.0F + r.unit() * 1400.0F, 30.0F + r.unit() * 900.0F}
                                   : vec2{800.0F, 500.0F};
    auto const scale = scales[r.chance(5) ? r.below(6) : 0];
    if (r.chance(5)) {
      ui.theme.key_acceleration = r.chance(25) ? std::optional<key_acceleration_style>{}
                                               : key_acceleration_style{.delay = r.unit(), .ramp = r.chance(10) ? 0.0F : r.unit(),
                                                                        .max_factor = r.below(12)};
    }
    if (r.chance(5)) {
      ui.theme.motion_scale = r.chance(50) ? 0.0F : 1.0F;
      ui.theme.panel_opacity = r.chance(50) ? 1.0F : 0.4F;
    }
    // The application changes a text value by itself: shorter, longer, or broken.
    if (r.chance(6)) {
      auto const k = r.below(4);
      auto& field = p.fields[k];
      if (k < 2) {
        field = r.chance(40) ? std::string{} : std::string(static_cast<std::size_t>(r.below(10)), 'q');
      } else if (r.chance(50)) {
        field.resize(static_cast<std::size_t>(r.below(static_cast<int>(field.size()) + 1)));  // may cut a sequence
      } else {
        field = random_text(r);
      }
    }
    // The application opens a closed panel again, saves and loads the layout (also damaged).
    if (r.chance(5)) {
      p.dock_open[r.below(4)] = true;
    }
    if (r.chance(6)) {
      auto text = ui.save_dock("dock");
      switch (r.below(4)) {
        case 0: break;
        case 1:
          for (auto n = 1 + r.below(5); n > 0 && !text.empty(); --n) {
            auto const at = static_cast<std::size_t>(r.below(static_cast<int>(text.size())));
            if (r.chance(50)) {
              text[at] = static_cast<char>(r.below(256));
            } else {
              text.erase(at, 1U + static_cast<std::size_t>(r.below(6)));
            }
          }
          break;
        case 2: text = "mm-dock 1\ns r 0.4\nt 0 1 2\nt 1 " + std::to_string(ui.id_of("d1")) + "\n"; break;
        default: text = random_text(r); break;
      }
      ui.load_dock("dock", text);
      if (auto* tree = ui.dock_tree("dock"); tree != nullptr && !tree->valid()) {
        fail("a loaded dock tree is not valid", seed, frame);
      }
    }
    if (r.chance(4)) {
      p.dock_mode = r.below(32);
      if (r.chance(30)) {
        ui.theme.dock = r.chance(50) ? std::nullopt
                                     : std::optional<dock_theme>{dock_theme{.tab_height = r.unit() * 50.0F,
                                                                            .tab_inset = r.unit() * 20.0F,
                                                                            .preview_inset = r.unit() * 30.0F,
                                                                            .pull_out_distance = r.unit() * 30.0F}};
      }
    }
    // Escape, double clicks and drags along the tab bars.
    if (r.chance(8)) {
      ui.push(key_changed{key::escape, true, false, {}}, time);
    }
    if (r.chance(8)) {
      auto const at = vec2{r.unit() * 500.0F, 14.0F};
      for (auto n = 0; n < 2; ++n) {
        ui.push(pointer_moved{at}, time);
        ui.push(pointer_button_changed{pointer_button::left, true}, time);
        ui.push(pointer_button_changed{pointer_button::left, false}, time);
      }
    }
    if (r.chance(10)) {
      auto const y = 14.0F;
      ui.push(pointer_moved{{r.unit() * 500.0F, y}}, time);
      ui.push(pointer_button_changed{pointer_button::left, true}, time);
      ui.push(pointer_moved{{r.unit() * 500.0F, y + r.unit() * 6.0F}}, time);
      if (r.chance(80)) {
        ui.push(pointer_button_changed{pointer_button::left, false}, time);
      }
    }
    // Drags over the dock space, from a pane bar or a tab, to anywhere in it.
    if (r.chance(25)) {
      auto const from = vec2{r.unit() * 500.0F, r.unit() * 40.0F + (r.chance(50) ? 0.0F : r.unit() * 300.0F)};
      ui.push(pointer_moved{from}, time);
      ui.push(pointer_button_changed{pointer_button::left, true}, time);
      for (auto n = r.below(4); n > 0; --n) {
        ui.push(pointer_moved{{r.unit() * 560.0F - 30.0F, r.unit() * 400.0F - 20.0F}}, time);
      }
      if (r.chance(75)) {
        ui.push(pointer_button_changed{pointer_button::left, false}, time);
      }
    }
    // Events: anywhere, in any order.
    auto const events = r.below(8);
    for (auto e = 0; e < events; ++e) {
      switch (r.below(10)) {
        case 0:
        case 1:
          // Mostly in the window, sometimes far outside it.
          ui.push(r.chance(80) ? pointer_moved{{r.unit() * 800.0F, r.unit() * 500.0F}}
                               : pointer_moved{{r.unit() * 1600.0F - 400.0F, r.unit() * 1100.0F - 300.0F}},
                  time);
          break;
        case 2: ui.push(pointer_button_changed{static_cast<pointer_button>(r.below(3)), true}, time); break;
        case 3: ui.push(pointer_button_changed{static_cast<pointer_button>(r.below(3)), false}, time); break;
        case 4: ui.push(wheel_scrolled{{r.unit() * 4.0F - 2.0F, r.unit() * 4.0F - 2.0F}}, time); break;
        case 5:
          if (r.chance(70)) {
            ui.push(pointer_left{}, time);
          } else {
            ui.push(window_focus_changed{r.chance(60)}, time);
          }
          break;
        case 8:
        case 9:
          // A click or a drag on the fixed text field at the top left, which most seeds have.
          ui.push(pointer_moved{{12.0F + r.unit() * 300.0F, 20.0F}}, time);
          ui.push(pointer_button_changed{pointer_button::left, true}, time);
          if (r.chance(50)) {
            ui.push(pointer_moved{{12.0F + r.unit() * 300.0F, 20.0F}}, time);
          }
          ui.push(pointer_button_changed{pointer_button::left, r.chance(30)}, time);
          break;
        case 6: {
          // A key: navigation, activation, steps, anything, with modifiers.
          static constexpr key keys[] = {key::tab, key::enter, key::space, key::escape, key::left, key::right,
                                         key::up,  key::down,  key::home,  key::end,    key::backspace, key::a, key::f5,
                                         key::delete_key, key::c, key::x, key::v, key::z, key::y,
                                         key::left, key::right, key::backspace, key::delete_key,
                                         key::page_up, key::page_down, key::left, key::right, key::up, key::down};
          ui.push(key_changed{keys[r.below(29)], !r.chance(20), r.chance(30),
                              {r.chance(30), r.chance(30), r.chance(10), r.chance(5)}},
                  time);
          break;
        }
        default:
          switch (r.below(8)) {
            case 0: ui.push(text_entered{static_cast<char32_t>(r.below(0x30))}, time); break;  // controls too
            case 1: ui.push(text_entered{static_cast<char32_t>(0xD7F0 + r.below(0x1000))}, time); break;  // surrogates
            case 2: ui.push(text_entered{static_cast<char32_t>(0x10FF00 + r.below(0x200))}, time); break;  // past the end
            case 3: ui.push(text_entered{U' '}, time); break;
            case 4: ui.push(text_entered{random_piece(r)}, time); break;
            case 5: ui.push(text_entered{random_piece(r)}, time); break;
            default: ui.push(text_entered{static_cast<char32_t>(r.chance(50) ? 'a' + r.below(26) : 0x20ac + r.below(50))}, time); break;
          }
          break;
      }
    }
    time += 1.0 / 60.0 + (r.chance(3) ? 0.5 : 0.0);  // sometimes a long pause
    if (r.chance(8)) {
      static constexpr std::size_t counts[] = {0, 1, 3, 7, 50, 1000, 1000000};
      p.list_count = counts[r.below(7)];
      p.list_height = r.chance(10) ? 0.3F + r.unit() * 3.0F : 4.0F + r.unit() * 60.0F;
      p.list_overscan = static_cast<std::size_t>(r.below(5));
    }
    if (r.chance(30)) {
      ui.push(pointer_moved{{640.0F, 100.0F}}, time);
      for (auto n = r.below(40); n > 0; --n) {
        ui.push(wheel_scrolled{{0.0F, r.unit() * 6.0F - 3.0F}}, time);
      }
    }
    auto budget = 0;
    // The same program is declared each time the callable runs (dry pass,
    // live pass, settle pass): the random state is kept apart for it.
    auto const saved = p.r;
    p.list_declared.clear();
    auto first = true;
    ui.frame(time, size, scale, [&] {
      p.r = saved;
      budget = 60 + static_cast<int>(saved.state % 120U);
      (void)first;
      first = false;
      if (saved.state % 8U != 0U) {
        g_cover.field_changes += ui.text_field("fixed", p.fields[0], {.width = px(300.0F), .floating = true,
                                                                       .offset = {10.0F, 10.0F}}) ? 1U : 0U;
      }
      if (saved.state % 3U != 0U) {
        build_dock(ui, p);
      }
      if (saved.state % 4U != 1U) {
        build_list(ui, p);
      }
      build(ui, p, 0, budget);
    });
    // The random generator moves on once per frame, whatever the passes did.
    p.r = saved;
    (void)p.r.next();

    // What must hold.
    if (!p.list_declared.empty()) {
      auto const& rows = p.list_declared;
      auto ordered = rows.back() < p.list_count && rows.size() <= 700U;
      for (std::size_t k = 1; k < rows.size(); ++k) {
        ordered = ordered && rows[k] == rows[k - 1] + 1U;
      }
      if (!ordered) {
        fail("a virtual list declared rows out of range, out of order or too many", seed, frame);
      }
    }
    if (ui.had_misuse()) {
      fail("a balanced UI reported misuse", seed, frame);
    }
    auto const& draw = ui.draw_data();
    auto const instances = draw.instances();
    std::size_t covered = 0;
    for (auto const& command : draw.commands()) {
      covered += command.count;
      if (static_cast<std::size_t>(command.first) + command.count > instances.size()) {
        fail("a draw command is outside the instances", seed, frame);
      }
      if (!(command.clip.w >= 0.0F) || !(command.clip.h >= 0.0F)) {
        fail("a clip has a negative size", seed, frame);
      }
    }
    if (covered != instances.size()) {
      fail("the draw commands do not cover the instances", seed, frame);
    }
    for (auto const& item : instances) {
      if (item.style >= draw.styles().size()) {
        fail("a style index is outside the style table", seed, frame);
        break;
      }
    }
    for (auto const& item : instances) {
      if (item.style >= draw.styles().size()) {
        break;
      }
      auto bad = false;
      for (auto const& v : draw.expand(item)) {
        if (!std::isfinite(v.position.x) || !std::isfinite(v.position.y) || !std::isfinite(v.local.x) ||
            !std::isfinite(v.local.y) || !std::isfinite(v.radius) || !std::isfinite(v.border)) {
          bad = true;
        }
        hash = mix(hash, bits(v.position.x));
        hash = mix(hash, bits(v.position.y));
        hash = mix(hash, v.fill);
      }
      if (bad) {
        fail("a vertex is not finite", seed, frame);
        break;
      }
    }
    if (auto const* tree = ui.dock_tree("dock"); tree != nullptr) {
      if (!tree->valid()) {
        fail("the dock tree is not valid", seed, frame);
      }
      auto const* layout = ui.dock_layout("dock");
      for (auto const& group : layout != nullptr ? layout->groups : std::vector<dock::group_box>{}) {
        if (!std::isfinite(group.area.x) || !std::isfinite(group.area.w) || !std::isfinite(group.area.h) ||
            group.area.w < 0.0F || group.area.h < 0.0F) {
          fail("a dock group is not a rectangle", seed, frame);
        }
      }
      if (layout != nullptr && layout->groups.size() == 1U && !layout->dividers.empty()) {
        fail("a dock layout has dividers but one group", seed, frame);
      }
      hash = mix(hash, std::hash<std::string>{}(ui.save_dock("dock")));
      g_cover.docked += tree->panel_count();
    }
    if (ui.ghost_count() > 256U) {
      fail("more ghosts than the limit", seed, frame);
    }
    // The focus is on something that exists, or on nothing. The ring never
    // shows in a window that does not have the focus.
    if (!ui.window_focused() && ui.focus_ring_visible()) {
      fail("the focus ring shows in a window without the focus", seed, frame);
    }
    hash = mix(hash, ui.focused_id());
    hash = mix(hash, ui.active_focus_scope());
    hash = mix(hash, ui.window_focused() ? 1U : 0U);
    (void)ui.typed();
    auto const need = ui.min_viewport_size();
    if (!std::isfinite(need.x) || !std::isfinite(need.y) || need.x < 0.0F || need.y < 0.0F) {
      fail("the window limit is not a size", seed, frame);
    }
    auto const content = ui.content_size();
    if (!std::isfinite(content.x) || !std::isfinite(content.y)) {
      fail("the content size is not finite", seed, frame);
    }
    if (g_trace != nullptr) {
      // A ghost of a node that was never drawn (culled) is not made: frames
      // with ghosts are not compared.
      g_trace->push_back(ui.ghost_count() > 0U ? ~std::uint64_t{0} : visible_hash(draw, size, &g_visible_quads));
    }
    hash = mix(hash, instances.size() + draw.styles().size());
    hash = mix(hash, ui.wants_pointer() ? 1U : 0U);
    hash = mix(hash, ui.wants_redraw() ? 1U : 0U);
    for (auto n = 0; n < 4; ++n) {
      auto const& field = p.fields[n];
      hash = mix(hash, field.size());
      for (std::size_t k = 0; k < field.size(); k += 1U + field.size() / 64U) {
        hash = mix(hash, static_cast<std::uint8_t>(field[k]));
      }
      if (n < 2 && !valid_utf8(field)) {
        fail("a text field that started as valid UTF-8 holds broken UTF-8", seed, frame);
      }
    }
    ++g_cover.frames;
    g_cover.vertices += instances.size();
    g_cover.pointer_wanted += ui.wants_pointer() ? 1U : 0U;
    g_cover.limits += (need.x > 0.0F || need.y > 0.0F) ? 1U : 0U;
  }
  g_cover.hook_calls += static_cast<std::uint64_t>(p.hook_calls);
  return hash;
}

}  // namespace

int main(int argc, char** argv) {
  auto const seeds = argc > 1 ? std::atoi(argv[1]) : 40;
  auto const frames = argc > 2 ? std::atoi(argv[2]) : 60;
  for (auto seed = 1; seed <= seeds; ++seed) {
    auto const first = run(seed, frames);
    auto const second = run(seed, frames);
    if (first != second) {
      fail("the same seed gave different drawing", seed, -1);
    }
    // Culling on and off: the same things can be seen, frame by frame.
    std::vector<std::uint64_t> on;
    std::vector<std::uint64_t> off;
    g_trace = &on;
    g_cull = true;
    (void)run(seed, frames);
    g_trace = &off;
    g_cull = false;
    (void)run(seed, frames);
    g_trace = nullptr;
    g_cull = true;
    for (std::size_t k = 0; k < on.size() && k < off.size(); ++k) {
      if (on[k] != off[k] && on[k] != ~std::uint64_t{0} && off[k] != ~std::uint64_t{0}) {
        fail("culling changed what can be seen", seed, static_cast<int>(k));
        break;
      }
    }
  }
  if (g_failures == 0) {
    std::printf("context fuzz passed (%d seeds, %d frames)\n", seeds, frames);
    std::printf("  text fields changed %llu times\n", static_cast<unsigned long long>(g_cover.field_changes));
    std::printf("  docked panels: %.2f in the tree per frame\n",
                static_cast<double>(g_cover.docked) / static_cast<double>(std::max<std::uint64_t>(1U, g_cover.frames)));
    std::printf("  drawn: %.0f instances per frame, %llu native window frames, pointer over UI in %.0f %% of frames, "
                "window limits in %.0f %%\n",
                static_cast<double>(g_cover.vertices) / static_cast<double>(std::max<std::uint64_t>(1U, g_cover.frames)),
                static_cast<unsigned long long>(g_cover.hook_calls),
                100.0 * static_cast<double>(g_cover.pointer_wanted) / static_cast<double>(std::max<std::uint64_t>(1U, g_cover.frames)),
                100.0 * static_cast<double>(g_cover.limits) / static_cast<double>(std::max<std::uint64_t>(1U, g_cover.frames)));
  } else {
    std::fprintf(stderr, "%d failures\n", g_failures);
  }
  return g_failures == 0 ? 0 : 1;
}

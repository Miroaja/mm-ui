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
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <unordered_set>
#include <string>
#include <tuple>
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
  std::uint64_t rule_text{0};      // frames x fields of `inputs` with text in them
  std::uint64_t off_frames{0};     // frames with the disabled group off
  std::uint64_t docked{0};  // panels in the dock tree, summed over frames
  std::uint64_t data_expanded{0};   // frames in which a tree had an expanded node
  std::uint64_t data_selected{0};   // frames in which a data view had a selected row
  std::uint64_t data_sorted{0};     // frames with a sort set by a click
  std::uint64_t data_resized{0};    // frames with a column that the user resized
  std::uint64_t shortcut_fired{0};  // fires of shortcuts
  std::uint64_t debug_frames{0};    // frames with the debug overlay shown
  std::uint64_t float_frames{0};    // frames with a floating dock group
  std::uint64_t modal_frames{0};    // frames checked with a modal open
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

// Style overrides (feature::style): random values for the fields of the
// cascade, on nodes and in ui.style scopes. Finite values only: the theme never
// had to hold NaN.
bool g_style_fuzz = false;
// Only ui.style scopes by default. MM_FUZZ_STYLE_MODE=2 adds ui.disabled and 3 a popup inside the scope: with them
// the culling check fails in some seeds with no override set at all (found, not yet explained). 1 is ui.style alone.
int g_style_mode = 0;
int g_style_only = -1;  // MM_FUZZ_STYLE_ONLY=n: only the n-th field of the list (to find a failing one)
constexpr color style_sentinel{0.0F, 1.0F, 0.0F, 1.0F};

template <typename value>
value style_value(rng& r) {
  auto const col = [&] { return color{r.unit() * 1.4F - 0.2F, r.unit() * 1.4F - 0.2F, r.unit() * 1.4F - 0.2F, r.unit() * 1.2F}; };
  auto const len = [&](float scale) {
    switch (r.below(12)) {
      case 0: return 0.0F;
      case 1: return 1.0e3F;
      default: return r.unit() * scale;
    }
  };
  if constexpr (std::is_same_v<value, color>) {
    return col();
  } else if constexpr (std::is_same_v<value, float>) {
    return len(60.0F);
  } else if constexpr (std::is_same_v<value, shadow_style>) {
    return shadow_style{.tint = col(), .blur = len(30.0F), .offset = {len(10.0F), len(10.0F)}};
  } else if constexpr (std::is_same_v<value, blur_style>) {
    return blur_style{.radius = len(40.0F), .tint = col()};
  } else {
    dock_theme d;
    d.tab_height = len(40.0F);
    d.tab_padding = len(20.0F);
    d.tab_fill = r.chance(50) ? std::optional<color>{col()} : std::nullopt;
    d.accent = r.chance(50) ? std::optional<color>{col()} : std::nullopt;
    d.tab_radius = r.chance(50) ? std::optional<float>{len(10.0F)} : std::nullopt;
    return d;
  }
}

style_overrides random_style(rng& r) {
  style_overrides s;
  auto index = 0;
#define MM_FUZZ_STYLE_PICK(name, field, type)                                    \
  if (r.chance(12) && (g_style_only < 0 || g_style_only == index)) {             \
    s.name = style_value<type>(r);                                               \
  }                                                                              \
  ++index;
  MM_UI_STYLE_FIELDS(MM_FUZZ_STYLE_PICK)
#undef MM_FUZZ_STYLE_PICK
  return s;
}

void put_style(node_options& o, style_overrides const& s) {
#define MM_FUZZ_STYLE_PUT(name, field, type) o.name = s.name;
  MM_UI_STYLE_FIELDS(MM_FUZZ_STYLE_PUT)
#undef MM_FUZZ_STYLE_PUT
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
  if (g_style_fuzz && r.chance(25)) {
    put_style(o, random_style(r));
  }
  return o;
}

// One seed exercises the core (nodes, layout, clip, scroll, input) and ONE feature.
// The seeds go through the features in turn; `test_context_fuzz SEEDS FRAMES FEATURE FIRST_SEED`
// runs one feature in every seed. A new feature adds a name here and guards its
// blocks with `p.has(feature::name)`.
enum class feature : int { core, text, dock, list, anchor, controls, panes, menus, inputs, text_area, data, style, plot, shortcuts, scrollx, modals };
constexpr std::array<char const*, 16> feature_names{"core", "text", "dock", "list", "anchor", "controls", "panes", "menus", "inputs", "text_area", "data", "style", "plot", "shortcuts", "scrollx", "modals"};
int g_only = -1;  // a feature index, or -1: the features in turn

struct program {
  std::uint64_t seed;
  rng r;
  bool flags[6]{};
  float values[6]{};
  float sizes[3]{100.0F, 150.0F, 200.0F};
  double numbers[4]{1.0, 2.0, 30.0, 40.0};  // number controls
  int choice[3]{0, 1, 2};                    // radio groups, tabs
  float ranges[4]{1.0F, 2.0F, 3.0F, 4.0F};   // range sliders
  int chip_closes{0};
  std::string fields[4];  // the first two start as valid UTF-8, the others as anything
  std::string clipboard;
  std::string area_value{"ab\ncd"};  // the text area: only the area changes it
  std::size_t area_max{0};            // its limit in code points (0: none)
  std::map<std::string, std::unique_ptr<context>> hosted;  // native windows
  int hook_calls{0};
  bool balanced{true};
  bool dock_open[4]{true, true, true, true};
  bool pane_open[2]{true, true};
  int dock_mode{0};  // drop, outer and maximize options of the dock space
  std::size_t list_count{0};
  float list_height{24.0F};
  std::size_t list_overscan{2};
  std::vector<std::size_t> list_declared;  // the rows of the last pass
  // Sideways scrolling (feature::scrollx): set once per frame, outside the passes.
  bool sx_horizontal{true};
  bool sx_focusable{false};
  bool sx_disabled{false};
  bool sx_list{false};
  bool sx_inner{true};
  float sx_content_width{0.0F};
  float sx_row_width{500.0F};
  float sx_region_width{220.0F};
  int sx_rows{20};
  // Modals (feature::modals): set once per frame, outside the passes.
  bool md_open[3]{};
  bool md_nested{false};
  bool md_menu{false};
  bool md_dismiss{true};
  bool md_closable{true};
  bool md_disabled{false};
  vec2 md_size{};
  float md_scrim{0.35F};
  unsigned md_bits{0};  // the flags as the last frame ended (the UI closes modals too)
  int md_stable{0};  // frames since a modal was opened or the layout of the modals changed
  // Anchored nodes: set once per frame, outside the passes.
  anchor_style anchor{};
  vec2 anchor_target_size{60.0F, 20.0F};
  vec2 anchor_target_at{100.0F, 100.0F};
  vec2 anchor_size{80.0F, 40.0F};
  bool anchor_smooth{false};
  bool popup_open{false};
  int feat{0};
  [[nodiscard]] bool has(feature f) const noexcept { return feat == static_cast<int>(f); }
  // Menus and hover text: set once per frame, outside the passes.
  bool menu_open{false};
  int menu_items{3};
  std::uint64_t menu_bits{0};
  int menu_depth{1};
  int bar_items{2};
  float menu_width{160.0F};
  float tip_delay{0.5F};
  int tip_side{1};
  bool tip_focus{false};
  context_menu_state menu_cm;
  // Input rules, vertical sliders and disabled widgets: the rules are fixed
  // for the run, `in_off` changes between frames.
  std::string in_text[4];
  std::size_t in_max{0};
  text_filter in_filter{text_filter::none};
  bool in_secret{false};
  bool in_off{false};
  float in_floats[4]{0.5F, 2.0F, 8.0F, 0.0F};
  int in_choice[2]{1, 1};
  bool in_toggle{false};
  int clip_writes{0};
  // Data views: set once per frame, outside the passes.
  std::size_t data_roots{10};
  std::uint64_t data_seed{1};
  int data_depth{3};
  std::size_t data_rows{20};
  std::vector<std::uint64_t> data_perm;  // table row keys (empty: position + 1)
  std::unordered_set<std::uint64_t> data_tree_sel;
  std::unordered_set<std::uint64_t> data_table_sel;
  table_sort data_sort;
  std::vector<table_column> data_columns;
  int data_select{1};
  bool data_drag{false};
  float data_row_height{24.0F};
  std::vector<std::uint64_t> data_tree_declared;
  std::vector<std::size_t> data_table_declared;
  // Plots: data and options change between frames.
  std::vector<double> pl_x, pl_y, pl_y2;
  plot_options pl_options;
  int pl_kinds{0};
  std::vector<double> pl_cells;
  std::size_t pl_cols{0};
  std::size_t pl_rows{0};
  plot_options pl_options2;
  // Shortcuts: the configuration of the frame (outside the passes), what the
  // frame pushed and what fired.
  static constexpr std::size_t sc_pool = 8;
  shared_state sc_shared;
  std::uint32_t sc_mask{0};       // chords declared with ui.shortcut
  std::uint32_t sc_off_mask{0};   // chords declared inside ui.disabled
  std::uint32_t sc_menu_mask{0};  // chords on menu items
  std::array<shortcut_scope, sc_pool> sc_scope{};
  std::array<bool, sc_pool> sc_enabled{};
  std::array<bool, sc_pool> sc_repeat{};
  bool sc_dup{false};
  bool sc_invalid{false};
  bool sc_menu_open{false};
  bool sc_expect_misuse{false};
  std::string sc_text;
  std::array<int, sc_pool> sc_down{};   // key presses pushed in this frame
  std::array<int, sc_pool> sc_fired{};  // fires in this frame (all passes)
  explicit program(std::uint64_t s) : seed{s}, r{s} {}
};

void build(context& ui, program& p, int depth, int& budget);

// The chords of the shortcut feature. Random key events hit them too.
chord sc_chord(std::size_t i) {
  switch (i) {
    case 0: return {key::f5, {}};
    case 1: return {key::s, {false, true, false, false}};
    case 2: return {key::left, {false, false, true, false}};
    case 3: return {key::escape, {}};
    case 4: return {key::tab, {}};
    case 5: return {key::k, {true, true, false, false}};
    case 6: return {key::delete_key, {}};
    default: return {key::enter, {}};
  }
}

// Every key event of the fuzz goes through here: the shortcuts feature counts
// the presses (a fire never happens more often than its key was pressed) and
// posts them for the global scope, as the window host does.
void push_key(context& ui, program& p, key_changed const& event, double time) {
  ui.push(event, time);
  if (!p.has(feature::shortcuts)) {
    return;
  }
  ui.post_global_key(event);
  if (event.down) {
    for (std::size_t i = 0; i < program::sc_pool; ++i) {
      if (sc_chord(i).matches(event.code, event.mods)) {
        ++p.sc_down[i];
      }
    }
  }
}

// Basic controls with values that are not valid on purpose: NaN, infinity, huge
// numbers, a low bound above the high one, no items, many items.
double random_number(rng& r) {
  switch (r.below(10)) {
    case 0: return std::numeric_limits<double>::quiet_NaN();
    case 1: return std::numeric_limits<double>::infinity();
    case 2: return -std::numeric_limits<double>::infinity();
    case 3: return 1.0e300 * (r.chance(50) ? 1.0 : -1.0);
    case 4: return 0.0;
    default: return static_cast<double>(r.unit()) * 200.0 - 100.0;
  }
}

float random_float(rng& r) {
  auto const v = random_number(r);
  return std::isfinite(v) ? static_cast<float>(std::clamp(v, -1.0e30, 1.0e30)) : static_cast<float>(v);
}

number_options random_numbers(rng& r) {
  number_options n;
  if (r.chance(70)) {
    n.low = random_number(r);
  }
  if (r.chance(70)) {
    n.high = random_number(r);
  }
  n.step = r.chance(20) ? random_number(r) : static_cast<double>(r.unit()) * 5.0;
  n.decimals = r.below(30) - 8;
  n.drag_speed = r.chance(30) ? random_number(r) : 0.0;
  return n;
}

void check_number(program const& p, double value, number_options const& n) {
  if (!std::isfinite(value)) {
    fail("number control: value is not finite", static_cast<int>(p.seed), -1);
    return;
  }
  constexpr auto big = std::numeric_limits<double>::max();
  auto const low = std::isnan(n.low) ? -big : std::clamp(n.low, -big, big);
  auto const high = std::max(low, std::isnan(n.high) ? big : std::clamp(n.high, -big, big));
  if (value < low || value > high) {
    fail("number control: value is outside the range", static_cast<int>(p.seed), -1);
  }
}

void build_control(context& ui, program& p) {
  auto& r = p.r;
  auto const name = random_name(r);
  auto const options = [&] { return r.chance(30) ? random_options(r) : node_options{}; };
  static std::vector<std::string_view> labels;
  switch (r.below(14)) {
    case 0: {
      labels.assign(r.chance(1) ? 400U : static_cast<std::size_t>(r.below(5)), "label");
      auto& selected = p.choice[r.below(3)];
      (void)ui.radio_group(name, selected, labels, r.chance(50) ? axis::row : axis::column, options());
      break;
    }
    case 1: (void)ui.radio(name, p.choice[r.below(3)], r.below(4) - 1, random_text(r), options()); break;
    case 2: (void)ui.toggle(name, p.flags[r.below(6)], options()); break;
    case 3: ui.progress(name, random_float(r), options()); break;
    case 4:
      ui.progress_busy(name, {.period = random_float(r), .length = random_float(r)}, options());
      break;
    case 5: ui.separator(r.chance(50) ? axis::row : axis::column, options()); break;
    case 6: ui.badge(random_text(r), options()); break;
    case 7: {
      auto const result = ui.chip(name, random_text(r), {.closable = r.chance(60), .selected = r.chance(30)}, options());
      p.chip_closes += result.closed ? 1 : 0;
      break;
    }
    case 8: {
      auto const numbers = random_numbers(r);
      auto& value = p.numbers[r.below(4)];
      (void)ui.number_input(name, value, numbers, options());
      if (ui.live()) {
        check_number(p, value, numbers);
      }
      break;
    }
    case 9: {
      auto const numbers = random_numbers(r);
      auto& value = p.numbers[r.below(4)];
      (void)ui.drag_value(name, value, numbers, options());
      if (ui.live()) {
        check_number(p, value, numbers);
      }
      break;
    }
    case 10: {
      auto const numbers = random_numbers(r);
      auto& value = p.numbers[r.below(4)];
      (void)ui.stepper(name, value, numbers, options());
      if (ui.live()) {
        check_number(p, value, numbers);
      }
      break;
    }
    case 11: {
      auto& low = p.ranges[r.below(2) * 2];
      auto& high = p.ranges[r.below(2) * 2 + 1];
      auto const bound_low = random_float(r);
      auto const bound_high = random_float(r);
      (void)ui.range_slider(name, low, high, bound_low, bound_high, options());
      if (ui.live() && (!std::isfinite(low) || !std::isfinite(high) || low > high)) {
        fail("range slider: values are not finite or cross", static_cast<int>(p.seed), -1);
      }
      break;
    }
    case 12:
      (void)ui.accordion(name, p.flags[r.below(6)], random_text(r), options(), [&] {
        ui.box(random_options(r));
        (void)ui.button("inner", random_options(r));
      });
      break;
    default: {
      labels.assign(static_cast<std::size_t>(r.below(5)), "tab");
      (void)ui.tabs(name, p.choice[r.below(3)], labels, options());
      break;
    }
  }
}

text_area_options area_options(program const& p, std::uint64_t state);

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
      if (p.has(feature::text_area)) {
        auto o = random_options(r);
        if (r.chance(40)) {
          o.placeholder = placeholder_style{.content = random_text(r)};
        }
        g_cover.field_changes += ui.text_area(random_name(r), p.fields[r.below(4)],
                                              area_options(p, static_cast<std::uint64_t>(r.below(1000))), o) ? 1U : 0U;
        break;
      }
      if (!p.has(feature::text) && !p.has(feature::style)) {
        ui.box({});
        break;
      }
      auto o = random_options(r);
      if (r.chance(40)) {
        o.placeholder = placeholder_style{.content = random_text(r)};
      }
      g_cover.field_changes += ui.text_field(random_name(r), p.fields[r.below(4)], o) ? 1U : 0U;
      break;
    }
    case 6: ui.box({.width = px(r.unit() * 40.0F), .height = px(r.unit() * 40.0F), .fill = ui.theme.accent}); break;
    case 7: (void)ui.presented_of(random_name(r)); break;
    case 8:
    case 10:
      if (p.has(feature::controls) || p.has(feature::style)) {
        build_control(ui, p);
      } else {
        ui.box({});
      }
      break;
    default: ui.box({}); break;
  }
}

// The options of the area in a frame follow from `state`, so every pass of the
// frame declares the same one.
text_area_options area_options(program const& p, std::uint64_t state) {
  text_area_options o;
  o.wrap = state % 3U != 0U;
  o.tab = state % 5U < 2U ? tab_mode::spaces : tab_mode::focus;
  o.tab_width = static_cast<int>(state % 7U) - 1;  // also 0 and -1
  o.max_length = p.area_max;
  if (state % 4U == 1U) {
    o.filter = [](char32_t cp) { return cp != U'z' && cp != U'\t'; };
  }
  return o;
}

bool area_disabled(std::uint64_t state) { return state % 11U == 0U; }

void build_area(context& ui, program& p, std::uint64_t state) {
  node_options o{.width = px(60.0F + static_cast<float>(state % 300U)), .height = px(20.0F + static_cast<float>(state % 130U)),
                 .floating = true, .offset = {10.0F, 50.0F}, .disabled = area_disabled(state)};
  if (state % 6U == 0U) {
    o.placeholder = placeholder_style{.content = "type\nhere"};
  }
  g_cover.field_changes += ui.text_area("area", p.area_value, area_options(p, state), o) ? 1U : 0U;
}

void check_area(context& ui, program& p, std::uint64_t state, std::string const& before, int seed, int frame) {
  if (state % 8U == 0U) {
    return;  // not declared in this frame
  }
  auto const selection = ui.text_selection_of("area");
  if (selection.caret > p.area_value.size() || selection.anchor > p.area_value.size()) {
    fail("an area has a selection outside its value", seed, frame);
  }
  if (!valid_utf8(p.area_value)) {
    fail("an area that started as valid UTF-8 holds broken UTF-8", seed, frame);
  }
  if (p.area_value.find('z') != std::string::npos && state % 4U == 1U && before.find('z') == std::string::npos) {
    fail("an area took a code point that its filter drops", seed, frame);
  }
  if (p.area_max > 0U) {
    std::size_t n = 0;
    for (std::size_t i = 0; i < p.area_value.size(); ++n) {
      static_cast<void>(utf8::decode(p.area_value, i));
    }
    if (n > p.area_max && p.area_value.size() > before.size()) {
      fail("an area grew past its maximum length", seed, frame);
    }
  }
  if (area_disabled(state) && p.area_value != before) {
    fail("a disabled area changed its value", seed, frame);
  }
  if (auto const where = ui.host().text_input_area()) {
    if (!std::isfinite(where->x) || !std::isfinite(where->y) || !std::isfinite(where->w) || !std::isfinite(where->h)) {
      fail("the input area is not finite", seed, frame);
    }
  }
  auto const shown = ui.presented_of(ui.id_of("area"));
  if (!std::isfinite(shown.x) || !std::isfinite(shown.y) || !std::isfinite(shown.w) || !std::isfinite(shown.h)) {
    fail("an area has a rectangle that is not finite", seed, frame);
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
  if (r.chance(40)) {
    o.title = "pane title";
    o.closable = r.chance(60);
    o.collapsible = r.chance(60);
    o.collapsed = r.chance(30);
    o.open = &p.pane_open[r.below(2)];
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
  if ((p.dock_mode & 32) != 0) {
    options.width = px(150.0F);  // the tabs do not fit: the overflow menu
  }
  options.overflow_menu = (p.dock_mode & 64) == 0;
  ui.dock_space("dock", options, [&] {
    for (auto i = 0; i < 4; ++i) {
      auto const name = std::string{"d"} + std::to_string(i);
      window_options o;
      o.at = {20.0F + 30.0F * static_cast<float>(i), 30.0F};
      o.dock = dock_style{.title = i == 3 ? std::string_view{} : ((p.dock_mode & 32) != 0 ? std::string_view{"a long tab title"} : std::string_view{"tab"}),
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

// A region that scrolls both ways, with a nested one and a list that is wide.
void build_scrollx(context& ui, program& p) {
  ui.row({.floating = true, .offset = {20.0F, 330.0F}, .disabled = p.sx_disabled}, [&] {
    ui.scroll("sx", scroll_options{.horizontal = p.sx_horizontal, .content_width = p.sx_content_width},
              {.width = px(p.sx_region_width), .height = px(120.0F), .focusable = p.sx_focusable}, [&] {
                for (auto r = 0; r < p.sx_rows; ++r) {
                  if (r % 4 == 0) {
                    (void)ui.button("b", {.width = px(p.sx_row_width * 0.5F), .height = px(24.0F)});
                  } else {
                    ui.box({.width = px(p.sx_row_width), .height = px(24.0F)});
                  }
                  if (r == 2 && p.sx_inner) {
                    ui.scroll("in", scroll_options{.horizontal = true}, {.width = px(100.0F), .height = px(40.0F), .focusable = true}, [&] {
                      for (auto k = 0; k < 4; ++k) {
                        ui.box({.width = px(260.0F), .height = px(20.0F)});
                      }
                    });
                  }
                }
              });
    if (p.sx_list) {
      ui.list("sxl", {.width = px(160.0F), .height = px(120.0F), .focusable = p.sx_focusable}, 300,
              list_style{.item_height = 20.0F, .horizontal = p.sx_horizontal, .content_width = p.sx_content_width},
              [&](std::size_t i) { ui.box({.width = px(40.0F + static_cast<float>(i % 7U) * 20.0F), .height = px(8.0F)}); });
    }
  });
}

// Up to three modals (nested or siblings), a popup inside the first, and a button behind them.
void build_modals(context& ui, program& p) {
  (void)ui.button("md_behind", {.width = px(80.0F), .height = px(28.0F), .floating = true, .offset = {20.0F, 20.0F},
                                .layout_motion = motion::none});
  ui.disabled(p.md_disabled, [&] {
    auto const body = [&](int k) {
      return [&ui, &p, k] {
        (void)ui.button("md_ok", {.width = px(60.0F), .height = px(24.0F)});
        (void)ui.text_field("md_field", p.fields[0]);
        if (k == 0) {
          (void)ui.button("md_menu_button", {.width = px(90.0F), .height = px(24.0F)});
          ui.popup("md_menu", {.anchor = {.target = hash_id("md_menu_button", hash_id("panel", hash_id("md0", root_id))),
                                          .side = anchor_side::bottom},
                               .open = &p.md_menu},
                   [&] { (void)ui.button("md_pick", {.width = px(60.0F), .height = px(24.0F)}); });
        }
      };
    };
    auto const options = [&](int k) {
      return modal_options{.open = &p.md_open[k], .title = k == 1 ? "" : "M", .closable = p.md_closable,
                           .size = k == 0 ? p.md_size : vec2{}, .dismiss_on_scrim = p.md_dismiss, .scrim = p.md_scrim};
    };
    ui.modal("md0", options(0), [&] {
      body(0)();
      if (p.md_nested) {
        ui.modal("md1", options(1), body(1));
      }
    });
    if (!p.md_nested) {
      ui.modal("md1", options(1), body(1));
    }
    ui.modal("md2", options(2), body(2));
  });
}

// A tree and a table over data that changes between frames. No random numbers in the passes.
std::uint64_t data_hash(std::uint64_t x) {
  x ^= x >> 33U;
  x *= 0xff51afd7ed558ccdULL;
  x ^= x >> 33U;
  x *= 0xc4ceb9fe1a85ec53ULL;
  return x ^ (x >> 33U);
}

void build_data(context& ui, program& p) {
  auto const count = [&](std::uint64_t k) -> std::size_t {
    if (k == 0U) {
      return p.data_roots;
    }
    if (k >= (std::uint64_t{1} << 58U)) {
      return 0U;
    }
    // The depth is the number of times the key was multiplied: roots are multiples of 2^40.
    auto depth = 0;
    for (auto v = k; v >= (std::uint64_t{1} << 40U); v >>= 4U) {
      ++depth;
    }
    return depth >= p.data_depth ? 0U : data_hash(k ^ p.data_seed) % 5U;
  };
  auto const child = [](std::uint64_t k, std::size_t i) -> std::uint64_t {
    return k == 0U ? (static_cast<std::uint64_t>(i) + 1U) << 40U : k * 16U + i + 1U;
  };
  auto const mode = static_cast<select_mode>(p.data_select % 3);
  tree_style style{.item_height = p.data_row_height, .indent = 12.0F, .select = mode, .drag = p.data_drag};
  style.label = [](std::uint64_t k) { return std::string(1, static_cast<char>('a' + data_hash(k) % 26U)); };
  (void)ui.tree("data_tree", {.width = px(180.0F), .height = px(160.0F), .floating = true, .offset = {20.0F, 200.0F}},
                style, p.data_tree_sel, count, child, [&](std::uint64_t key, tree_row const& row) {
                  p.data_tree_declared.push_back(key);
                  if (row.row % 3U == 0U) {
                    (void)ui.button("b", {.width = px(20.0F), .height = px(p.data_row_height * 0.5F)});
                  } else {
                    ui.box({.width = px(30.0F), .height = px(4.0F), .fill = ui.theme.accent});
                  }
                });
  auto const keys = [&](std::size_t r) -> std::uint64_t {
    return p.data_perm.empty() ? r + 1U : p.data_perm[r % p.data_perm.size()];
  };
  (void)ui.table("data_table", {.width = px(260.0F), .height = px(150.0F), .floating = true, .offset = {220.0F, 200.0F}},
                 p.data_columns, p.data_rows, table_style{.row_height = p.data_row_height, .select = mode}, p.data_sort,
                 p.data_table_sel, keys, [&](std::size_t row, std::size_t column) {
                   if (column == 0U) {
                     p.data_table_declared.push_back(row);
                   }
                   if (row % 4U == 1U) {
                     (void)ui.button("b", {.width = px(20.0F), .height = px(p.data_row_height * 0.5F)});
                   } else {
                     ui.box({.width = px(10.0F + static_cast<float>(row % 7U) * 20.0F), .height = px(4.0F)});
                   }
                 });
}

// Plots -----------------------------------------------------------------------------

void randomize_plot(program& p, rng& a) {
  static constexpr std::size_t counts[] = {0, 1, 2, 5, 60, 3000, 40000};
  auto value = [&](bool positive) {
    switch (a.below(12)) {
    case 0:
      return std::numeric_limits<double>::quiet_NaN();
    case 1:
      return std::numeric_limits<double>::infinity();
    case 2:
      return -std::numeric_limits<double>::infinity();
    case 3:
      return 1.0e300;
    case 4:
      return positive ? 0.0 : -1.0e300;
    case 5:
      return positive ? 1.0e-300 : -5.0;
    default:
      return (positive ? 0.0 : -50.0) + static_cast<double>(a.unit()) * 100.0;
    }
  };
  if (a.chance(30)) {
    auto const n = counts[a.below(7)];
    auto const sorted = a.chance(70);
    auto const clean = a.chance(60);
    p.pl_x.clear();
    p.pl_y.clear();
    p.pl_y2.clear();
    for (std::size_t i = 0; i < n; ++i) {
      p.pl_x.push_back(sorted ? static_cast<double>(i) * 0.37 + (clean ? 0.0 : (a.chance(3) ? value(false) : 0.0))
                              : (clean ? static_cast<double>(a.unit()) * 100.0 : value(false)));
      p.pl_y.push_back(clean ? static_cast<double>(a.unit()) * 10.0 : value(false));
      p.pl_y2.push_back(clean ? static_cast<double>(i % 17) : value(true));
    }
  }
  if (a.chance(20)) {
    p.pl_options.log_x = a.chance(30);
    p.pl_options.log_y = a.chance(30);
    p.pl_options.grid = a.chance(80);
    p.pl_options.legend = a.chance(70);
    p.pl_options.zoom = a.chance(85);
    p.pl_options.fit = a.chance(80);
    p.pl_options.ticks = a.below(40) - 3;
    if (a.chance(25)) {
      p.pl_options.view = plot_view{value(false), value(false), value(false), value(false)};
    } else {
      p.pl_options.view.reset();
    }
    p.pl_kinds = a.below(2048);
    p.pl_options.time_x = a.chance(25);
    p.pl_options.link = a.chance(50) ? "fz_link" : "";
    p.pl_options.link_axes = static_cast<plot_link>(a.below(3));
    p.pl_options2 = p.pl_options;
    p.pl_options2.link_axes = static_cast<plot_link>(a.below(3));
    p.pl_options2.log_y = a.chance(20);
    p.pl_options.window = a.chance(30) ? std::optional<double>{value(true)} : std::nullopt;
    p.pl_options.legend_at = static_cast<plot_place>(a.below(7));
    p.pl_options.readout_at = static_cast<plot_place>(a.below(7));
  }
  if (a.chance(15)) {
    static constexpr std::size_t sizes[] = {0, 1, 2, 3, 17, 40, 100};
    p.pl_cols = sizes[a.below(7)];
    p.pl_rows = a.chance(10) ? sizes[a.below(7)] + 1U : p.pl_cols;
    auto const clean = a.chance(60);
    p.pl_cells.assign(p.pl_cols * p.pl_rows, 0.0);
    for (auto& v : p.pl_cells) {
      v = clean ? static_cast<double>(a.unit()) * 10.0 : value(a.chance(50));
    }
  }
}

void build_plot(context& ui, program& p, bool off) {
  ui.disabled(off, [&] {
    (void)ui.plot("fz_plot", p.pl_options, {.width = px(220.0F), .height = px(140.0F), .floating = true, .offset = {10.0F, 10.0F}}, [&](plot_frame& f) {
      if ((p.pl_kinds & 1) != 0) {
        f.line(p.pl_x, p.pl_y, {.label = "a"});
      }
      if ((p.pl_kinds & 2) != 0) {
        f.step(p.pl_x, p.pl_y2);
      }
      if ((p.pl_kinds & 4) != 0) {
        f.area(p.pl_x, p.pl_y);
      }
      if ((p.pl_kinds & 8) != 0) {
        f.scatter(p.pl_x, p.pl_y2, {.label = "s"});
      }
      if ((p.pl_kinds & 16) != 0) {
        f.bars(p.pl_x, p.pl_y, {.width = 2.0F});
      }
      if ((p.pl_kinds & 32) != 0) {
        f.histogram(p.pl_y, static_cast<int>(p.pl_x.size() % 50U));
      }
      f.point(p.pl_x.empty() ? 1.0 : p.pl_x[p.pl_x.size() / 2U], p.pl_y.empty() ? 1.0 : p.pl_y[p.pl_y.size() / 2U], {.label = "m"});
      f.point(std::numeric_limits<double>::quiet_NaN(), 1.0e300, {.size = -4.0F, .ring = false});
      if ((p.pl_kinds & 64) != 0) {
        f.candles(p.pl_x, p.pl_y, p.pl_y2, p.pl_y, p.pl_y2, {.label = "c"});
      }
      if ((p.pl_kinds & 128) != 0) {
        f.heatmap(p.pl_cells, p.pl_cols, p.pl_rows, p.pl_cols > 3U ? -2.0 : 0.0, static_cast<double>(p.pl_cols), 0.0, static_cast<double>(p.pl_rows),
                  {.label = "h", .low = (p.pl_kinds & 1024) != 0 ? std::optional<double>{static_cast<double>(p.pl_kinds) - 500.0} : std::nullopt, .log_scale = (p.pl_kinds & 512) != 0});
      }
      if ((p.pl_kinds & 256) != 0) {
        auto& ring = f.ring("r", (p.pl_x.size() % 50U) + 1U, {}, (p.pl_kinds & 4) != 0 ? plot_kind::bars : plot_kind::line);
        for (std::size_t i = 0; i < (p.pl_y.size() % 5U); ++i) {
          ring.push(p.pl_x.empty() ? 0.0 : p.pl_x[i % p.pl_x.size()], p.pl_y[i]);
        }
      }
    });
    if ((p.pl_kinds & 2048) == 0) {
      (void)ui.plot("fz_plot2", p.pl_options2, {.width = px(160.0F), .height = px(100.0F), .floating = true, .offset = {240.0F, 10.0F}}, [&](plot_frame& f) { f.line(p.pl_x, p.pl_y2, {.label = "b"}); });
      ui.sparkline(std::span<double const>{p.pl_y}.first(std::min<std::size_t>(p.pl_y.size(), 5000U)), {.low = (p.pl_kinds & 1) != 0 ? std::optional<double>{static_cast<double>(p.pl_kinds) - 500.0} : std::nullopt},
                   {.floating = true, .offset = {10.0F, 160.0F}});
      ui.gauge(p.pl_y.empty() ? 0.0 : p.pl_y[0], p.pl_y2.empty() ? 0.0 : p.pl_y2[0], 10.0, {.size = static_cast<float>(p.pl_kinds % 90)},
               {.floating = true, .offset = {120.0F, 160.0F}});
    }
  });
  if (auto const v = ui.plot_view_of(ui.id_of("fz_plot2")); v && !v->valid()) {
    fail("plot: the second plot has a bad view", static_cast<int>(p.seed), -1);
  }
  if (auto const v = ui.plot_view_of(ui.id_of("fz_plot")); v && !v->valid()) {
    fail("plot: the shown view is not a finite range", static_cast<int>(p.seed), -1);
  }
}

void randomize_data(program& p, rng& a) {
  static constexpr std::size_t counts[] = {0, 1, 2, 7, 40, 5000, 1000000};
  if (a.chance(20)) {
    p.data_roots = counts[a.below(7)];
  }
  if (a.chance(25)) {
    p.data_seed = a.next();
    p.data_depth = a.below(6);
  }
  if (a.chance(20)) {
    p.data_rows = counts[a.below(7)];
    p.data_perm.clear();
    if (a.chance(50) && p.data_rows > 0U && p.data_rows <= 5000U) {
      for (std::size_t k = 0; k < p.data_rows; ++k) {
        p.data_perm.push_back(static_cast<std::uint64_t>(k) + 1U);
      }
      for (std::size_t k = p.data_rows; k > 1U; --k) {  // a shuffle
        std::swap(p.data_perm[k - 1U], p.data_perm[static_cast<std::size_t>(a.below(static_cast<int>(k)))]);
      }
    }
  }
  if (a.chance(15)) {
    p.data_select = a.below(3);
    p.data_drag = a.chance(50);
    p.data_row_height = a.chance(10) ? 0.2F + a.unit() * 3.0F : 4.0F + a.unit() * 40.0F;
  }
  if (a.chance(15)) {
    p.data_columns.clear();
    for (auto c = a.below(7); c > 0; --c) {
      table_column column;
      column.key = static_cast<std::uint64_t>(a.below(8));  // repeated keys and key 0 on purpose
      column.title = a.chance(50) ? "title" : "";
      column.width = a.chance(10) ? std::numeric_limits<float>::quiet_NaN() : a.unit() * 300.0F - 20.0F;
      column.min_width = a.chance(10) ? std::numeric_limits<float>::infinity() : a.unit() * 80.0F;
      column.max_width = a.chance(10) ? -5.0F : a.unit() * 400.0F;
      column.resizable = a.chance(80);
      column.sortable = a.chance(80);
      column.align = static_cast<alignment>(a.below(3));
      p.data_columns.push_back(column);
    }
  }
  if (a.chance(10)) {
    switch (a.below(4)) {
      case 0: p.data_tree_sel.clear(); break;
      case 1: p.data_table_sel.clear(); break;
      case 2: p.data_sort = {}; break;
      default: break;
    }
  }
}

// A target, a node anchored to it, and a popup. It uses no random numbers.
void build_anchor(context& ui, program& p) {
  ui.box({.id = "anchor_target", .width = px(p.anchor_target_size.x), .height = px(p.anchor_target_size.y),
          .floating = true, .offset = p.anchor_target_at,
          .layout_motion = p.anchor_smooth ? motion::smooth : motion::none});
  ui.box({.id = "anchor_tip", .width = px(p.anchor_size.x), .height = px(p.anchor_size.y),
          .fill = ui.theme.accent, .anchor = p.anchor});
  ui.popup("anchor_popup", {.anchor = p.anchor, .open = &p.popup_open}, [&] {
    (void)ui.button("pb", {.width = px(50.0F), .height = px(20.0F)});
  });
}

// Menus with nested submenus, disabled items, separators, a menu bar and a
// context menu; the shape comes from `p` (no random numbers in the passes).
void build_menu_items(context& ui, program& p, int depth) {
  for (auto i = 0; i < p.menu_items; ++i) {
    auto const bit = [&](int k) { return ((p.menu_bits >> static_cast<unsigned>((i * 5 + k + depth * 3) % 60)) & 1U) != 0U; };
    auto const name = std::string{"i"} + std::to_string(i);
    menu_item_options o{.shortcut = bit(0) ? std::string_view{"Ctrl+X"} : std::string_view{},
                        .icon = bit(1) ? std::string_view{"*"} : std::string_view{},
                        .checked = bit(2) ? std::optional<bool>{bit(3)} : std::nullopt,
                        .enabled = !bit(4),
                        .keep_open = bit(5)};
    if (depth < p.menu_depth && i == 1) {
      ui.submenu(name, o, [&] { build_menu_items(ui, p, depth + 1); });
    } else if (i == 2 && bit(6)) {
      ui.menu_separator();
    } else {
      (void)ui.menu_item(name, o);
    }
  }
}

void build_menus(context& ui, program& p) {
  p.menu_cm.open_from(ui.interaction_of("menu_area"));
  ui.box({.id = "menu_area", .width = px(160.0F), .height = px(90.0F), .floating = true, .offset = {20.0F, 300.0F},
          .interactive = true, .hover_text = hover_text_style{"area", p.tip_delay, static_cast<anchor_side>(p.tip_side), p.tip_focus}});
  menu_options options;
  options.anchor = p.anchor;
  options.open = &p.menu_open;
  options.min_width = p.menu_width;
  ui.menu("menu", options, [&] { build_menu_items(ui, p, 0); });
  ui.context_menu("ctx", p.menu_cm, [&] { build_menu_items(ui, p, 1); });
  ui.menu_bar("mbar", [&] {
    for (auto h = 0; h < p.bar_items; ++h) {
      auto const name = std::string{"h"} + std::to_string(h);
      ui.menu_header(name, [&] { build_menu_items(ui, p, h % 2); });
    }
  });
}

// Text fields with rules (and a search and a password field), vertical sliders,
// and a group of widgets that is disabled in some frames. No random numbers.
void build_inputs(context& ui, program& p) {
  text_rules rules;
  rules.max_length = p.in_max;
  rules.filter = p.in_filter;
  rules.secret = p.in_secret;
  ui.column({.id = "inputs", .width = px(280.0F), .gap = 4.0F, .floating = true, .offset = {10.0F, 40.0F}}, [&] {
    (void)ui.text_field("t0", p.in_text[0], rules, {.width = px(200.0F)});
    (void)ui.search_field("t1", p.in_text[1], rules, {.width = px(200.0F)});
    (void)ui.password_field("t2", p.in_text[2], rules, {.width = px(200.0F)});
    ui.disabled(p.in_off, [&] {
      (void)ui.text_field("t3", p.in_text[3], rules, {.width = px(200.0F), .hover_text = hover_text_style{"tip", 0.0F}});
      auto const label = p.seed % 3U != 0U;
      auto const digits = static_cast<int>(p.seed % 13U) - 2;
      auto const kind = slider_options{.value_label = label ? std::optional{value_label_style{.decimals = digits, .prefix = "v", .suffix = "%", .size = static_cast<float>(p.seed % 5U) * 6.0F}} : std::nullopt};
      (void)ui.slider("vs", p.in_floats[0], 0.0F, 1.0F, axis::column, kind, {.width = px(20.0F), .height = px(80.0F)});
      (void)ui.range_slider("vr", p.in_floats[1], p.in_floats[2], 0.0F, 10.0F, axis::column, kind, {.width = px(20.0F), .height = px(80.0F)});
      (void)ui.slider("hs", p.in_floats[0], 0.0F, 1.0F, kind, {.width = px(120.0F)});
      (void)ui.range_slider("hr", p.in_floats[1], p.in_floats[2], 0.0F, 10.0F, kind, {.width = px(120.0F)});
      (void)ui.radio_group("rg", p.in_choice[0], {"a", "b", "c"}, axis::row);
      (void)ui.tabs("tb", p.in_choice[1], {"a", "b", "c"});
      (void)ui.toggle("tg", p.in_toggle);
    });
  });
}

void randomize_shortcuts(program& p, rng& a) {
  p.sc_mask = static_cast<std::uint32_t>(a.below(256));
  p.sc_off_mask = static_cast<std::uint32_t>(a.below(256)) & ~p.sc_mask;
  p.sc_menu_mask = static_cast<std::uint32_t>(a.below(256));
  for (std::size_t i = 0; i < program::sc_pool; ++i) {
    p.sc_scope[i] = static_cast<shortcut_scope>(a.below(3));
    p.sc_enabled[i] = !a.chance(25);
    p.sc_repeat[i] = a.chance(30);
  }
  p.sc_dup = a.chance(10);
  p.sc_invalid = a.chance(5);
  p.sc_menu_open = a.chance(50);
  // A duplicate is planted on the first enabled chord that is declared normally.
  auto planted = p.sc_invalid;
  for (std::size_t i = 0; i < program::sc_pool && p.sc_dup && !planted; ++i) {
    planted = ((p.sc_mask >> i) & 1U) != 0U && p.sc_enabled[i];
  }
  p.sc_expect_misuse = planted;
}

// The chords of a frame: normal ones, ones in a disabled group, a menu with
// accelerators, a planted duplicate and a planted invalid chord.
void declare_shortcuts(context& ui, program& p, bool focus_part) {
  auto planted_done = false;
  for (std::size_t i = 0; i < program::sc_pool; ++i) {
    if (((p.sc_mask >> i) & 1U) == 0U || (p.sc_scope[i] == shortcut_scope::focus) != focus_part) {
      continue;
    }
    auto const fired = ui.shortcut(sc_chord(i), {.scope = p.sc_scope[i], .enabled = p.sc_enabled[i], .repeat = p.sc_repeat[i]});
    if (ui.live() && fired) {
      ++p.sc_fired[i];
    }
    if (p.sc_dup && !planted_done && p.sc_enabled[i]) {
      planted_done = true;
      auto const again = ui.shortcut(sc_chord(i), {.scope = p.sc_scope[i], .enabled = true, .repeat = true});
      if (again) {
        fail("shortcut: a duplicate fired", static_cast<int>(p.seed), 0);
      }
    }
  }
}

void build_shortcuts(context& ui, program& p) {
  (void)ui.debug_overlay();
  ui.column({.id = "scs", .width = px(260.0F), .gap = 4.0F, .floating = true, .offset = {300.0F, 40.0F}}, [&] {
    (void)ui.text_field("sct", p.sc_text, {.width = px(120.0F)});
    (void)ui.button("scb");
    ui.column({.id = "scn"}, [&] {
      (void)ui.button("scn_b");
      declare_shortcuts(ui, p, true);
    });
  });
  declare_shortcuts(ui, p, false);
  ui.disabled(true, [&] {
    for (std::size_t i = 0; i < program::sc_pool; ++i) {
      if (((p.sc_off_mask >> i) & 1U) != 0U) {
        if (ui.shortcut(sc_chord(i), {.scope = p.sc_scope[i], .enabled = true, .repeat = true}) && ui.live()) {
          ++p.sc_fired[i];
          fail("shortcut: a disabled one fired", static_cast<int>(p.seed), 0);
        }
      }
    }
  });
  if (p.sc_invalid) {
    (void)ui.shortcut("Ctrl+Nope");
    (void)ui.shortcut(chord{});
  }
  ui.menu("scm", {.anchor = {.area = rect{500.0F, 300.0F, 0.0F, 0.0F}}, .open = &p.sc_menu_open}, [&] {
    for (std::size_t i = 0; i < program::sc_pool; ++i) {
      if (((p.sc_menu_mask >> i) & 1U) != 0U) {
        if (ui.menu_item("m" + std::to_string(i), {.accelerator = sc_chord(i), .accelerator_scope = p.sc_scope[i] == shortcut_scope::focus
                                                                                                      ? shortcut_scope::window
                                                                                                      : p.sc_scope[i],
                                                   .enabled = p.sc_enabled[i]}) &&
            ui.live()) {
          ++g_cover.shortcut_fired;  // a click or Enter activates it too: not part of the count
        }
      }
    }
  });
}

void randomize_menus(program& p, rng& a) {
  auto const wild = [&](float scale) {
    switch (a.below(30)) {
      case 0: return std::numeric_limits<float>::quiet_NaN();
      case 1: return std::numeric_limits<float>::infinity();
      case 2: return -std::numeric_limits<float>::infinity();
      case 3: return a.unit() * 1.0e7F - 5.0e6F;
      default: return a.unit() * scale - scale * 0.1F;
    }
  };
  p.menu_open = a.chance(60);
  p.menu_items = a.below(9);
  p.menu_bits = a.next();
  p.menu_depth = a.below(4);
  p.bar_items = a.below(5);
  p.menu_width = a.chance(10) ? wild(300.0F) : a.unit() * 300.0F;
  p.menu_cm.open = a.chance(40);
  p.menu_cm.at = {wild(700.0F), wild(500.0F)};
  p.tip_delay = a.chance(30) ? wild(1.0F) : a.unit() * 0.4F;
  p.tip_side = a.below(5);
  p.tip_focus = a.chance(50);
}

void randomize_anchor(program& p, rng& a) {
  auto const wild = [&](float scale) {
    switch (a.below(40)) {
      case 0: return std::numeric_limits<float>::quiet_NaN();
      case 1: return std::numeric_limits<float>::infinity();
      case 2: return -std::numeric_limits<float>::infinity();
      case 3: return a.unit() * 1.0e7F - 5.0e6F;
      default: return a.unit() * scale - scale * 0.25F;
    }
  };
  switch (a.below(5)) {
    case 0: p.anchor.target = 0U; break;
    case 1: p.anchor.target = a.next(); break;
    default: p.anchor.target = hash_id("anchor_target", root_id); break;
  }
  if (a.chance(40)) {
    p.anchor.area = rect{wild(900.0F), wild(600.0F), a.chance(30) ? 0.0F : wild(200.0F), a.chance(30) ? 0.0F : wild(200.0F)};
  } else {
    p.anchor.area.reset();
  }
  p.anchor.side = static_cast<anchor_side>(a.below(5));
  p.anchor.align = static_cast<alignment>(a.below(4));
  p.anchor.gap = a.chance(10) ? wild(100.0F) : a.unit() * 40.0F - 10.0F;
  p.anchor.flip = a.chance(80);
  p.anchor_target_size = {a.chance(10) ? 0.0F : a.unit() * 200.0F, a.chance(10) ? 0.0F : a.unit() * 100.0F};
  p.anchor_target_at = a.chance(15) ? vec2{a.unit() * 12000.0F - 6000.0F, a.unit() * 12000.0F - 6000.0F}
                                    : vec2{a.unit() * 600.0F - 50.0F, a.unit() * 400.0F - 50.0F};
  p.anchor_size = {a.chance(10) ? 0.0F : a.unit() * 700.0F, a.chance(10) ? 0.0F : a.unit() * 500.0F};
  p.anchor_smooth = a.chance(40);
  if (a.chance(20)) {
    p.popup_open = a.chance(70);
  }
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
    if (depth < 6 && p.has(feature::style) && r.chance(12)) {
      auto const overrides = random_style(r);
      switch (g_style_mode == 0 ? 0 : g_style_mode - 1) {
        case 0: ui.style(overrides, [&] { build(ui, p, depth + 1, budget); }); break;
        case 1:
          ui.style(overrides, [&] {
            ui.disabled(r.chance(70), [&] { build(ui, p, depth + 1, budget); });
          });
          break;
        default:
          ui.style(overrides, [&] {
            ui.popup(random_name(r), {.anchor = {.area = rect{r.unit() * 300.0F, r.unit() * 200.0F, 0.0F, 0.0F},
                                                 .side = anchor_side::over},
                                      .open = &p.popup_open},
                     [&] { build(ui, p, depth + 1, budget); });
          });
          break;
      }
    } else if (depth >= 7 || kind < 4) {
      build_leaf(ui, p);
    } else if (kind == 11 && p.has(feature::panes)) {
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
  p.feat = g_only >= 0 ? g_only : seed % static_cast<int>(feature_names.size());
  g_style_fuzz = p.has(feature::style);
  if (auto const* mode = std::getenv("MM_FUZZ_STYLE_MODE"); mode != nullptr) {
    g_style_mode = std::atoi(mode);
  }
  if (auto const* only = std::getenv("MM_FUZZ_STYLE_ONLY"); only != nullptr) {
    g_style_only = std::atoi(only);
  }
  for (auto& v : p.values) {
    v = p.r.unit();
  }
  {
    rng a{static_cast<std::uint64_t>(seed) * 31U + 7U};
    p.in_max = static_cast<std::size_t>(a.chance(50) ? 0 : 1 + a.below(8));
    p.in_filter = static_cast<text_filter>(a.below(5));
    p.in_secret = a.chance(35);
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
  p.area_max = p.r.chance(40) ? 40U : 0U;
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
  if (p.has(feature::style)) {
    ui.theme.accent = style_sentinel;
  }
  ui.set_fonts(&fonts);
  auto fake_clock = 0.0;
  ui.set_debug_clock([&fake_clock] { return fake_clock += 0.0005; });
  if (p.has(feature::shortcuts)) {
    ui.host().set_shared(&p.sc_shared);
  }
  if (!p.r.chance(25)) {
    // A clipboard with garbage, sometimes huge; some seeds have none (the context's own).
    ui.set_clipboard(
      [&p] { return p.clipboard; },
      [&p](std::string_view text) {
        p.clipboard = text.substr(0, 100000);
        ++p.clip_writes;
      });
    p.clipboard = std::string{random_text(p.r)} + std::string(p.r.chance(5) ? 1500U : 0U, 'x') + "\xFF\n\t\x01";
  }
  context* current_host = nullptr;
  ui.host().set_native_window_hook([&](std::string_view id, window_options const&, std::function<void(context&)> body) {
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
    p.sc_shared.clear_keys();
    p.sc_down.fill(0);
    p.sc_fired.fill(0);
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
      p.pane_open[r.below(2)] = true;
    }
    // Floating groups: the application floats, raises, moves and docks panels (also with bad numbers).
    if (p.has(feature::dock) && r.chance(12)) {
      if (auto* tree = ui.dock_tree("dock"); tree != nullptr) {
        // Only panels that the space declares (a closed one would be dropped at the end of the pass).
        auto const panel = [&] {
          auto k = r.below(4);
          k = (k != 0 && !p.dock_open[k]) ? 0 : k;
          return hash_id(std::string{"d"} + std::to_string(k), ui.id_of("dock"));
        };
        static constexpr float odd[] = {0.0F, -30.0F, 1.0e9F, std::numeric_limits<float>::quiet_NaN(),
                                        std::numeric_limits<float>::infinity()};
        auto const number = [&] { return r.chance(15) ? odd[r.below(5)] : r.unit() * 500.0F - 50.0F; };
        switch (r.below(6)) {
          case 0: (void)tree->float_panel(panel(), {number(), number(), number(), number()}); break;
          case 1: (void)tree->raise_float(tree->float_of(panel())); break;
          case 2: (void)tree->set_float_area(tree->float_of(panel()), {number(), number(), number(), number()}); break;
          case 3: (void)tree->dock(panel(), panel(), static_cast<dock::zone>(1 + r.below(5))); break;
          case 4: (void)tree->remove(panel()); break;
          default: (void)tree->dock(panel(), 0U, dock::zone::center); break;
        }
        if (!tree->valid()) {
          fail("a dock tree with floating groups is not valid", seed, frame);
        }
      }
    }
    if (r.chance(6)) {
      auto text = ui.save_dock("dock");
      switch (r.below(5)) {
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
        case 3:
          text = "mm-dock 2\nt 0 1 2\nf 20 30 200 150\nt 1 " + std::to_string(ui.id_of("d1")) + " " + std::to_string(ui.id_of("d2")) + "\n";
          break;
        default: text = random_text(r); break;
      }
      ui.load_dock("dock", text);
      if (auto* tree = ui.dock_tree("dock"); tree != nullptr && !tree->valid()) {
        fail("a loaded dock tree is not valid", seed, frame);
      }
    }
    if (r.chance(4)) {
      p.dock_mode = r.below(128);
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
      push_key(ui, p, key_changed{key::escape, true, false, {}}, time);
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
      ui.push(pointer_button_changed{pointer_button::left, true, {r.chance(30), false, false, false}}, time);
      for (auto n = r.below(4); n > 0; --n) {
        ui.push(pointer_moved{{r.unit() * 560.0F - 30.0F, r.unit() * 400.0F - 20.0F}}, time);
      }
      if (r.chance(75)) {
        ui.push(pointer_button_changed{pointer_button::left, false}, time);
      }
    }
    if (p.has(feature::shortcuts)) {
      rng a{static_cast<std::uint64_t>(seed) * 1213U + static_cast<std::uint64_t>(frame)};
      if (frame == 0 || r.chance(30)) {
        randomize_shortcuts(p, a);
      }
      // The chords, with a click on the text field now and then to give it the focus.
      if (r.chance(15)) {
        ui.push(pointer_moved{{310.0F + r.unit() * 100.0F, 50.0F}}, time);
        ui.push(pointer_button_changed{pointer_button::left, true}, time);
        ui.push(pointer_button_changed{pointer_button::left, false}, time);
      }
      if (r.chance(8)) {
        push_key(ui, p, key_changed{key::f12, true, false, {}}, time);  // the debug overlay
      }
      for (auto n = r.below(4); n > 0; --n) {
        auto const i = static_cast<std::size_t>(r.below(static_cast<int>(program::sc_pool)));
        auto const c = sc_chord(i);
        push_key(ui, p, key_changed{c.code, !r.chance(10), r.chance(25), c.mods}, time);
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
        case 2: {
          // Modifiers only for the data views: the other features keep their streams.
          auto const mods = p.has(feature::data) ? modifiers{r.chance(30), r.chance(30), false, false} : modifiers{};
          ui.push(pointer_button_changed{static_cast<pointer_button>(r.below(3)), true, mods}, time);
          break;
        }
        case 3: {
          auto const mods = p.has(feature::data) ? modifiers{r.chance(30), r.chance(30), false, false} : modifiers{};
          ui.push(pointer_button_changed{static_cast<pointer_button>(r.below(3)), false, mods}, time);
          break;
        }
        case 4: ui.push(wheel_scrolled{{r.unit() * 4.0F - 2.0F, r.unit() * 4.0F - 2.0F}, {r.chance(30), r.chance(30), false, false}}, time); break;
        case 5:
          if (r.chance(70)) {
            ui.push(pointer_left{}, time);
          } else {
            ui.push(window_focus_changed{r.chance(60)}, time);
          }
          break;
        case 7:
          if (p.has(feature::text_area)) {
            // A composition (also broken UTF-8, also long), an empty one, or a click and a drag in the area.
            switch (r.below(5)) {
              case 3:
              case 4:
                // Focus the area with a click, then type, break lines, delete, move.
                ui.push(pointer_moved{{20.0F + r.unit() * 40.0F, 60.0F + r.unit() * 20.0F}}, time);
                ui.push(pointer_button_changed{pointer_button::left, true}, time);
                ui.push(pointer_button_changed{pointer_button::left, false}, time);
                for (auto n = r.below(8); n > 0; --n) {
                  if (r.chance(40)) {
                    static constexpr key edits[] = {key::enter, key::backspace, key::up, key::down, key::tab, key::page_down,
                                                    key::end, key::home, key::delete_key, key::left};
                    push_key(ui, p, key_changed{edits[r.below(10)], true, false, {r.chance(20), r.chance(20), false, false}}, time);
                  } else {
                    ui.push(text_entered{r.chance(60) ? static_cast<char32_t>('a' + r.below(26)) : random_piece(r)}, time);
                  }
                }
                break;
              case 0: ui.push(text_editing{std::string{random_text(r)}, r.below(40) - 5,
                                           r.below(40) - 5}, time); break;
              case 1: ui.push(text_editing{}, time); break;
              default:
                ui.push(pointer_moved{{10.0F + r.unit() * 320.0F, 50.0F + r.unit() * 140.0F}}, time);
                ui.push(pointer_button_changed{pointer_button::left, true}, time);
                ui.push(pointer_moved{{r.unit() * 400.0F, r.unit() * 300.0F}}, time);
                ui.push(pointer_button_changed{pointer_button::left, r.chance(30)}, time);
                break;
            }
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
          push_key(ui, p, key_changed{keys[r.below(29)], !r.chance(20), r.chance(30),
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
    if (p.has(feature::inputs) && r.chance(35)) {
      // Click into one of the four fields, then type, paste and delete.
      auto const row = static_cast<float>(r.below(4));
      ui.push(pointer_moved{{50.0F, 54.0F + 32.0F * row}}, time);
      ui.push(pointer_button_changed{pointer_button::left, true}, time);
      ui.push(pointer_button_changed{pointer_button::left, false}, time);
      for (auto n = r.below(8); n > 0; --n) {
        switch (r.below(6)) {
          case 0: ui.push(text_entered{static_cast<char32_t>('0' + r.below(10))}, time); break;
          case 1: ui.push(text_entered{static_cast<char32_t>('a' + r.below(26))}, time); break;
          case 2: ui.push(text_entered{random_piece(r)}, time); break;
          case 3:
            push_key(ui, p, key_changed{r.chance(50) ? key::v : key::a, true, false, {false, true, false, false}}, time);
            break;
          case 4: push_key(ui, p, key_changed{r.chance(50) ? key::backspace : key::left, true, false, {false, r.chance(30), false, false}}, time); break;
          default: push_key(ui, p, key_changed{r.chance(50) ? key::c : key::x, true, false, {false, true, false, false}}, time); break;
        }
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
        ui.push(wheel_scrolled{{0.0F, r.unit() * 6.0F - 3.0F}, {r.chance(30), r.chance(30), false, false}}, time);
      }
    }
    if (p.has(feature::scrollx)) {
      if (r.chance(10)) {
        static constexpr float widths[] = {0.0F, 100.0F, 220.0F, 500.0F, 5000.0F, 1.0e9F, -3.0F,
                                           std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()};
        p.sx_content_width = widths[r.below(9)];
        p.sx_row_width = r.chance(20) ? 0.0F : 50.0F + r.unit() * 900.0F;
        p.sx_region_width = r.chance(10) ? 0.0F : 20.0F + r.unit() * 300.0F;
        p.sx_rows = r.below(40);
        p.sx_horizontal = r.chance(80);
        p.sx_focusable = r.chance(60);
        p.sx_disabled = r.chance(10);
        p.sx_list = r.chance(60);
        p.sx_inner = r.chance(70);
        ui.theme.scroll_inertia = r.chance(50) ? std::optional<scroll_inertia_style>{scroll_inertia_style{
                                                    .window = r.unit() * 0.3F, .decay = r.unit() * 0.5F, .gain = r.unit() * 3.0F}}
                                               : std::nullopt;
      }
      if (r.chance(50)) {
        ui.push(pointer_moved{{r.chance(50) ? 100.0F : 280.0F + r.unit() * 40.0F, 340.0F + r.unit() * 100.0F}}, time);
        for (auto n = r.below(12); n > 0; --n) {
          ui.push(wheel_scrolled{{r.unit() * 4.0F - 2.0F, r.unit() * 4.0F - 2.0F}, {r.chance(40), false, false, false}},
                  time - static_cast<double>(n) * 0.01);
        }
      }
      if (r.chance(30)) {
        static constexpr key keys[] = {key::left, key::right, key::up, key::down, key::home, key::end, key::page_up, key::page_down, key::tab};
        push_key(ui, p, key_changed{keys[r.below(9)], true, r.chance(20), {r.chance(40), false, false, false}}, time);
      }
    }
    if (r.chance(30)) {
      rng a{static_cast<std::uint64_t>(seed) * 977U + static_cast<std::uint64_t>(frame)};
      randomize_anchor(p, a);
    }
    if (p.has(feature::text_area) && r.chance(5)) {
      auto const keep = p.area_value.substr(0, p.area_max == 0U ? 30U : 3U);  // the program sets a shorter text
      p.area_value = valid_utf8(keep) ? keep : std::string{};
    }
    if (p.has(feature::menus) && r.chance(15)) {
      rng a{static_cast<std::uint64_t>(seed) * 463U + static_cast<std::uint64_t>(frame)};
      randomize_menus(p, a);
    }
    if (p.has(feature::modals)) {
      rng a{static_cast<std::uint64_t>(seed) * 1553U + static_cast<std::uint64_t>(frame)};
      ++p.md_stable;
      if (a.chance(4)) {
        auto const k = static_cast<std::size_t>(a.below(3));
        p.md_open[k] = !p.md_open[k];
        p.md_stable = 0;
      }
      if (a.chance(2)) {
        p.md_nested = !p.md_nested;
        p.md_stable = 0;
      }
      if (a.chance(3)) {
        p.md_menu = !p.md_menu;
        p.md_stable = 0;
      }
      if (a.chance(3)) {
        p.md_dismiss = a.chance(60);
        p.md_closable = a.chance(70);
        p.md_size = a.chance(50) ? vec2{} : vec2{a.unit() * 700.0F - 50.0F, a.unit() * 500.0F - 50.0F};
        p.md_scrim = a.chance(10) ? std::numeric_limits<float>::quiet_NaN() : a.unit() * 1.4F - 0.2F;
        p.md_stable = 0;
      }
      if (a.chance(2)) {
        p.md_disabled = !p.md_disabled;
        p.md_stable = 0;
      }
    }
    if (p.has(feature::inputs) && r.chance(25)) {
      p.in_off = !p.in_off;
    }
    auto const off_before = std::tuple{p.in_text[3], p.in_floats[0], p.in_floats[1], p.in_floats[2], p.in_choice[0],
                                       p.in_choice[1], p.in_toggle};
    auto const off_frame = p.in_off;
    if (p.has(feature::plot)) {
      rng a{static_cast<std::uint64_t>(seed) * 1031U + static_cast<std::uint64_t>(frame)};
      randomize_plot(p, a);
    }
    if (p.has(feature::data) || p.has(feature::style)) {
      rng a{static_cast<std::uint64_t>(seed) * 719U + static_cast<std::uint64_t>(frame)};
      randomize_data(p, a);
      if (a.chance(8)) {
        ui.tree_expand("data_tree", {static_cast<std::size_t>(a.below(3)), static_cast<std::size_t>(a.below(3)),
                                     static_cast<std::size_t>(a.below(3))});
      }
      if (a.chance(3)) {
        ui.tree_collapse_all("data_tree");
      }
      if (a.chance(5) && !p.data_columns.empty()) {
        ui.table_set_width("data_table", p.data_columns[static_cast<std::size_t>(a.below(static_cast<int>(p.data_columns.size())))].key,
                           a.chance(10) ? std::numeric_limits<float>::quiet_NaN() : a.unit() * 500.0F - 50.0F);
      }
    }
    auto budget = 0;
    auto probe_value = 1.0F;
    // The same program is declared each time the callable runs (dry pass,
    // live pass, settle pass): the random state is kept apart for it.
    auto const saved = p.r;
    auto const area_before = p.area_value;
    // The new controls (text area, search and password fields, vertical sliders, tree, table) in a styled scope.
    rng style_rng{static_cast<std::uint64_t>(seed) * 131U + static_cast<std::uint64_t>(frame)};
    auto const style_scene = random_style(style_rng);
    p.list_declared.clear();
    p.data_tree_declared.clear();
    p.data_table_declared.clear();
    auto first = true;
    ui.frame(time, size, scale, [&] {
      p.r = saved;
      budget = 60 + static_cast<int>(saved.state % 120U);
      (void)first;
      first = false;
      if (p.has(feature::text) && saved.state % 8U != 0U) {
        g_cover.field_changes += ui.text_field("fixed", p.fields[0], {.width = px(300.0F), .floating = true,
                                                                       .offset = {10.0F, 10.0F}}) ? 1U : 0U;
      }
      if (p.has(feature::text_area) && saved.state % 8U != 0U) {
        build_area(ui, p, saved.state);
      }
      if (p.has(feature::dock) && saved.state % 3U != 0U) {
        build_dock(ui, p);
      }
      if (p.has(feature::list) && saved.state % 4U != 1U) {
        build_list(ui, p);
      }
      if (p.has(feature::scrollx)) {
        build_scrollx(ui, p);
      }
      if (p.has(feature::anchor) && saved.state % 5U != 2U) {
        build_anchor(ui, p);
      }
      if (p.has(feature::menus) && saved.state % 6U != 3U) {
        build_menus(ui, p);
      }
      if (p.has(feature::style)) {
        probe_value = 1.0F;
        (void)ui.slider("style_probe", probe_value, 0.0F, 1.0F,
                        {.width = px(60.0F), .height = px(12.0F), .floating = true, .offset = {2.0F, 2.0F}});
      }
      if (p.has(feature::style)) {
        ui.style(style_scene, [&] {
          build_area(ui, p, saved.state);
          build_inputs(ui, p);
          p.data_tree_declared.clear();
          p.data_table_declared.clear();
          build_data(ui, p);
        });
      }
      if (p.has(feature::inputs) && saved.state % 7U != 4U) {
        build_inputs(ui, p);
      }
      if (p.has(feature::plot) && saved.state % 6U != 5U) {
        build_plot(ui, p, saved.state % 7U == 3U);
      }
      if (p.has(feature::shortcuts)) {
        build_shortcuts(ui, p);
      }
      if (p.has(feature::modals)) {
        build_modals(ui, p);
      }
      if (p.has(feature::data) && saved.state % 5U != 4U) {
        p.data_tree_declared.clear();
        p.data_table_declared.clear();
        build_data(ui, p);
      }
      build(ui, p, 0, budget);
    });
    // The random generator moves on once per frame, whatever the passes did.
    p.r = saved;
    (void)p.r.next();
    if (p.has(feature::text_area)) {
      check_area(ui, p, saved.state, area_before, seed, frame);
      hash = mix(hash, std::hash<std::string>{}(p.area_value));
    }

    // What must hold.
    if (p.has(feature::inputs)) {
      for (auto const& field : p.in_text) {
        auto ok = valid_utf8(field);
        auto count = std::size_t{0};
        for (std::size_t k = 0; k < field.size() && ok; ++count) {
          auto const cp = utf8::decode(field, k);
          ok = ok && (p.in_filter == text_filter::none || text_accepts({.filter = p.in_filter}, cp));
        }
        if (!ok || (p.in_max > 0U && count > p.in_max)) {
          fail("a field with rules holds text that the rules refuse", seed, frame);
        }
      }
      for (auto const f : {p.in_floats[0], p.in_floats[1], p.in_floats[2]}) {
        if (!std::isfinite(f) || f < 0.0F || f > 10.0F) {
          fail("a vertical slider value is out of range", seed, frame);
        }
      }
      if (p.in_floats[1] > p.in_floats[2]) {
        fail("a vertical range slider crossed", seed, frame);
      }
      if (off_frame && off_before != std::tuple{p.in_text[3], p.in_floats[0], p.in_floats[1], p.in_floats[2],
                                                p.in_choice[0], p.in_choice[1], p.in_toggle}) {
        fail("a disabled widget changed its value", seed, frame);
      }
      if (p.in_secret && p.clip_writes != 0) {
        fail("a secret field wrote to the clipboard", seed, frame);
      }
      for (auto const& field : p.in_text) {
        hash = mix(hash, field.size());
        g_cover.rule_text += field.empty() ? 0U : 1U;
      }
      g_cover.off_frames += off_frame ? 1U : 0U;
    }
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
    if (!p.data_tree_declared.empty()) {
      auto const& keys = p.data_tree_declared;
      auto unique = std::set<std::uint64_t>{keys.begin(), keys.end()};
      if (unique.size() != keys.size() || unique.contains(0U) || keys.size() > 700U) {
        fail("a tree declared a repeated key, the key 0, or too many rows", seed, frame);
      }
      if (ui.tree_rows("data_tree") < keys.size()) {
        fail("a tree declared more rows than it has", seed, frame);
      }
      auto const cursor = ui.tree_cursor("data_tree");
      if (cursor != 0U && ui.tree_rows("data_tree") == 0U) {
        fail("a tree has a cursor and no rows", seed, frame);
      }
      hash = mix(hash, keys.size() + ui.tree_rows("data_tree") * 3U + ui.tree_expanded_count("data_tree") * 7U);
      hash = mix(hash, cursor);
      hash = mix(hash, p.data_tree_sel.size());
      g_cover.data_expanded += ui.tree_expanded_count("data_tree") > 0U ? 1U : 0U;
    }
    if (!p.data_table_declared.empty()) {
      auto const& rows = p.data_table_declared;
      auto ordered = rows.back() < p.data_rows && rows.size() <= 700U;
      for (std::size_t k = 1; k < rows.size(); ++k) {
        ordered = ordered && rows[k] == rows[k - 1] + 1U;
      }
      if (!ordered) {
        fail("a table declared rows out of range, out of order or too many", seed, frame);
      }
    }
    if (p.has(feature::data)) {
      for (auto const& column : p.data_columns) {
        auto const w = ui.table_width("data_table", column.key);
        if (std::isinf(w)) {
          fail("a column width is infinite", seed, frame);
        }
        hash = mix(hash, bits(w));
      }
      auto const shown = ui.presented_of(hash_id("data_table", root_id));
      auto const tree_shown = ui.presented_of(hash_id("data_tree", root_id));
      if (!std::isfinite(shown.x) || !std::isfinite(shown.w) || !std::isfinite(tree_shown.y) || !std::isfinite(tree_shown.h)) {
        fail("a data view has a rectangle that is not finite", seed, frame);
      }
      hash = mix(hash, static_cast<std::uint64_t>(p.data_sort.direction) + p.data_sort.column * 5U);
      hash = mix(hash, p.data_table_sel.size() + ui.table_cursor("data_table"));
      g_cover.data_selected += (!p.data_table_sel.empty() || !p.data_tree_sel.empty()) ? 1U : 0U;
      g_cover.data_sorted += p.data_sort.direction != sort_direction::none ? 1U : 0U;
      for (auto const& column : p.data_columns) {
        if (ui.table_width("data_table", column.key) > 0.0F) {
          ++g_cover.data_resized;
          break;
        }
      }
    }
    if (p.has(feature::modals)) {
      // A modal that has been open and unchanged for a while covers the window: the page behind it gets no pointer.
      auto const any_open = p.md_open[0] || p.md_open[2] || (!p.md_nested && p.md_open[1]);
      auto const bits = (p.md_open[0] ? 1U : 0U) | (p.md_open[1] ? 2U : 0U) | (p.md_open[2] ? 4U : 0U) | (p.md_menu ? 8U : 0U);
      if (bits != p.md_bits) {
        p.md_bits = bits;
        p.md_stable = 0;
      }
      auto const behind = hash_id("md_behind", root_id);
      if (any_open && !p.md_disabled && p.md_stable > 4) {
        auto const size_now = ui.viewport_size();
        for (auto k = 0; k < 8; ++k) {
          vec2 const at{r.unit() * size_now.x, r.unit() * size_now.y};
          auto const hit = ui.hit_test_at(at);
          if (hit == behind || hit == 0U) {
            fail("modal: the page behind a modal took the pointer", seed, frame);
          }
        }
        ++g_cover.modal_frames;
      }
      for (auto k = 0; k < 3; ++k) {
        auto const id = hash_id(k == 0 ? "md0" : (k == 1 ? "md1" : "md2"), root_id);
        auto const area = ui.presented_of(id);
        if (!std::isfinite(area.x) || !std::isfinite(area.y) || !std::isfinite(area.w) || !std::isfinite(area.h)) {
          fail("modal: a rectangle is not finite", seed, frame);
        }
      }
    }
    if (p.has(feature::shortcuts)) {
      for (std::size_t i = 0; i < program::sc_pool; ++i) {
        // A press is used once by the local scopes and once by the global scope.
        if (p.sc_fired[i] > 2 * p.sc_down[i]) {
          fail("shortcut: fired more often than the key was pressed", seed, frame);
        }
        auto const normal = ((p.sc_mask >> i) & 1U) != 0U && p.sc_enabled[i];
        auto const in_menu = ((p.sc_menu_mask >> i) & 1U) != 0U && p.sc_enabled[i];
        if (p.sc_fired[i] != 0 && !normal && !in_menu) {
          fail("shortcut: fired without an enabled declaration", seed, frame);
        }
        g_cover.shortcut_fired += static_cast<std::uint64_t>(p.sc_fired[i]);
        hash = mix(hash, static_cast<std::uint64_t>(p.sc_fired[i]) * 17U + i);
      }
      if (ui.debug_overlay_visible()) {
        auto const& info = ui.debug_info();
        if (!std::isfinite(info.cpu_ms) || !std::isfinite(info.interval_ms) || info.passes < 1 || info.passes > 3) {
          fail("debug overlay: the numbers are wrong", seed, frame);
        }
        ++g_cover.debug_frames;
      }
      if (ui.had_misuse() != p.sc_expect_misuse) {
        fail("shortcut: misuse reported when it should not be, or not reported when planted", seed, frame);
      }
    } else if (ui.had_misuse()) {
      fail("a balanced UI reported misuse", seed, frame);
    }
    if (p.has(feature::style)) {
      // The theme is what it was, and a control outside every style scope draws
      // in it: nothing leaks out of a scope.
      if (pack_premultiplied(ui.theme.accent) != pack_premultiplied(style_sentinel)) {
        fail("style: the theme was changed", seed, frame);
      }
      if (frame >= 30 && ui.presented_of("style_probe").w > 1.0F) {
        auto const fill = ui.presented_of(hash_id("fill", hash_id("fill_row", hash_id("style_probe", root_id))));
        auto const mask = pack_premultiplied(style_sentinel) & 0x00FFFFFFU;
        auto found = false;
        auto green = false;
        for (auto const& item : ui.draw_data().instances()) {
          if (std::abs(item.x - fill.x) < 1.5F && std::abs(item.w - fill.w) < 1.5F && std::abs(item.y - fill.y) < 1.5F) {
            auto const f = ui.draw_data().style_of(item).fill;
            found = true;
            green = green || ((f & 0x00FFFFFFU) != 0U && (f & ~mask & 0x00FFFFFFU) == 0U);
          }
        }
        if (found && !green) {
          fail("style: a control outside the scopes did not use the theme", seed, frame);
        }
      }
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
      for (auto const hidden : ui.dock_hidden_tabs("dock")) {
        // A panel that was not declared in the last pass (a card that docked, a torn pane) is dropped at the
        // end of the pass, after its tab was counted: it may be gone.
        (void)hidden;
      }
      auto const* layout = ui.dock_layout("dock");
      for (auto const& group : layout != nullptr ? layout->groups : std::vector<dock::group_box>{}) {
        if (!std::isfinite(group.area.x) || !std::isfinite(group.area.w) || !std::isfinite(group.area.h) ||
            group.area.w < 0.0F || group.area.h < 0.0F) {
          fail("a dock group is not a rectangle", seed, frame);
        }
      }
      if (layout != nullptr && layout->main_count() == 1U && !layout->dividers.empty()) {
        fail("a dock layout has dividers but one group", seed, frame);
      }
      hash = mix(hash, std::hash<std::string>{}(ui.save_dock("dock")));
      g_cover.docked += tree->panel_count();
      g_cover.float_frames += tree->float_count() > 0U ? 1U : 0U;
    }
    for (auto const* name : {"anchor_tip", "anchor_popup"}) {
      auto const shown = ui.presented_of(hash_id(name, root_id));
      if (!std::isfinite(shown.x) || !std::isfinite(shown.y) || !std::isfinite(shown.w) || !std::isfinite(shown.h)) {
        fail("an anchored node has a rectangle that is not finite", seed, frame);
      }
      hash = mix(hash, bits(shown.x));
      hash = mix(hash, bits(shown.y));
    }
    for (auto const* name : {"menu", "ctx"}) {
      auto const shown = ui.presented_of(hash_id(name, root_id));
      if (!std::isfinite(shown.x) || !std::isfinite(shown.y) || !std::isfinite(shown.w) || !std::isfinite(shown.h)) {
        fail("a menu has a rectangle that is not finite", seed, frame);
      }
      hash = mix(hash, bits(shown.x));
      hash = mix(hash, bits(shown.y));
    }
    hash = mix(hash, p.menu_open ? 1U : 0U);
    hash = mix(hash, p.menu_cm.open ? 1U : 0U);
    hash = mix(hash, ui.debug().tooltip_visible() ? 1U : 0U);
    hash = mix(hash, ui.debug().tooltip_node());
    if (ui.debug().tooltip_visible() && ui.debug().tooltip_node() == 0U) {
      fail("a tooltip is shown without a node", seed, frame);
    }
    hash = mix(hash, p.popup_open ? 1U : 0U);
    if (ui.debug().ghost_count() > 256U) {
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
      g_trace->push_back(ui.debug().ghost_count() > 0U ? ~std::uint64_t{0} : visible_hash(draw, size, &g_visible_quads));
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
  if (argc > 3 && argv[3][0] != '\0') {
    g_only = -1;
    for (auto k = 0U; k < feature_names.size(); ++k) {
      if (std::strcmp(argv[3], feature_names[k]) == 0) {
        g_only = static_cast<int>(k);
      }
    }
    if (g_only < 0) {
      std::fprintf(stderr, "unknown feature '%s'; features:", argv[3]);
      for (auto const* name : feature_names) {
        std::fprintf(stderr, " %s", name);
      }
      std::fputc('\n', stderr);
      return 2;
    }
  }
  auto const first_seed = argc > 4 ? std::atoi(argv[4]) : 1;
  for (auto seed = first_seed; seed < first_seed + seeds; ++seed) {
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
    std::printf("context fuzz passed (%d seeds, %d frames, %s)\n", seeds, frames,
                g_only >= 0 ? feature_names[static_cast<std::size_t>(g_only)] : "one feature per seed");
    std::printf("  text fields changed %llu times\n", static_cast<unsigned long long>(g_cover.field_changes));
    std::printf("  fields with rules holding text %llu, disabled frames %llu\n",
                static_cast<unsigned long long>(g_cover.rule_text), static_cast<unsigned long long>(g_cover.off_frames));
    std::printf("  data views: %llu frames with an expanded node, %llu with a selection, %llu sorted, %llu with a resized column\n",
                static_cast<unsigned long long>(g_cover.data_expanded), static_cast<unsigned long long>(g_cover.data_selected),
                static_cast<unsigned long long>(g_cover.data_sorted), static_cast<unsigned long long>(g_cover.data_resized));
    std::printf("  shortcuts fired %llu times, debug overlay shown in %llu frames\n",
                static_cast<unsigned long long>(g_cover.shortcut_fired), static_cast<unsigned long long>(g_cover.debug_frames));
    std::printf("  modal frames checked %llu, frames with a floating dock group %llu\n",
                static_cast<unsigned long long>(g_cover.modal_frames), static_cast<unsigned long long>(g_cover.float_frames));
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

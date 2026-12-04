#pragma once

// The UI context: frame loop, node tree, animation state, input routing and
// the basic widgets.
//
// A frame is `ctx.frame(time, size, scale, [&] { ...declare the UI... })`.
// The callable declares nodes. The context may run it twice (see below).
//
// Guarantees
//   * Everything that happens before frame() is called shows in the pixels
//     of that frame. Nodes are drawn after the layout solve, from the final
//     tree of the frame.
//   * Pointer hit-testing uses the rectangles the user saw: the animated
//     rectangles of the last frame, in z-order.
//   * Animation: every visual change goes through springs. The motion
//     starts in the frame of the cause.
//
// Passes
//   The context may run the callable up to three times in one frame. The
//   callable must change application state only through widget results.
//   1. Dry pass, only if the callable read layout (rect_of) in the last
//      frame. `live() == false`: widgets return no interaction. Its solved
//      layout gives rect_of exact values in the next pass.
//   2. Live pass. Widgets deliver the input events of the frame.
//   3. Settle pass, only if a widget delivered a result in the live pass
//      (a click, a toggle, a slider change). The application has changed its
//      state after it declared some nodes. The pass declares the tree again
//      with the new state, and the events are already consumed. Without it
//      the effect of a click would show one frame late.
//   Only the tree of the last pass is solved, animated and drawn.

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <climits>
#include <cmath>
#include <deque>
#include <concepts>
#include <cstdint>
#include <deque>
#include <initializer_list>
#include <limits>
#include <span>
#include <optional>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

// Heavy to parse and used only in function bodies.
#ifdef MM_UI_BODIES
#include <chrono>
#include <format>
#endif

#include "anim.hpp"
#include "data_view.hpp"
#include "plot.hpp"
#include "dock.hpp"
#include "draw.hpp"
#include "image.hpp"
#include "input.hpp"
#include "shortcut.hpp"
#include "layout.hpp"
#include "layout_save.hpp"
#include "math.hpp"
#include "text.hpp"

namespace mm::ui {

using id_type = std::uint64_t;

inline constexpr id_type root_id = 14695981039346656037ULL;  // FNV-1a, 64 bit

// FNV-1a with 64 bits (32 bits collide for names that differ: two widgets
// would share their state). Zero means "no widget", so it is never returned.
[[nodiscard]] constexpr id_type hash_id(std::string_view text,
                                        id_type seed = root_id) noexcept {
  auto h = seed;
  for (auto const ch : text) {
    h ^= static_cast<std::uint8_t>(ch);
    h *= 1099511628211ULL;
  }
  return h == 0U ? 1U : h;
}

[[nodiscard]] constexpr id_type hash_combine(id_type seed,
                                             std::uint32_t value) noexcept {
  auto h = seed;
  for (auto i = 0U; i < 4U; ++i) {
    h ^= (value >> (8U * i)) & 0xffU;
    h *= 1099511628211ULL;
  }
  return h == 0U ? 1U : h;
}

// How a node follows its place in the layout when that changes. The rule is:
// the owner of a value animates it, and what is a function of that value is
// computed from the animated value, never animated on its own.
enum class motion : std::uint8_t {
  // The node has its own spring for its offset in the parent and for its size.
  // For a change of the layout that the node does not own: a sibling comes or
  // goes, a size that the parent gives it. All smooth nodes move the same way
  // (same spring), so neighbors stay together.
  smooth,
  // The node is always at its place in the layout. For a value that the
  // pointer sets directly (a pane being dragged): no animation.
  none,
  // The node is a part of its parent (the handle of a slider, the mark of a
  // check box): its place is the layout of the parent solved again in the
  // animated size of the parent, every frame. It has no spring, so it can
  // never be out of step with the parent. It is also instant when the part
  // changes by itself (the value of the slider). Its children are pinned too.
  pinned
};

// Settings of one feature live in a struct held by a std::optional in the
// options: no value means the feature is off, a value means it is on.

// A soft shadow under a node. It follows the shape of the node (its radius).
struct shadow_style {
  color tint{0.0F, 0.0F, 0.0F, 0.5F};
  float blur{14.0F};
  vec2 offset{0.0F, 4.0F};
};

struct border_style {
  color tint{0.28F, 0.28F, 0.34F, 1.0F};
  float width{1.0F};
};

// The window must be big enough to show the node: its natural size plus
// `padding` on every side.
struct window_limit {
  float padding{0.0F};
};

// One size follows the other: height = width / ratio, or with
// `follow = aspect_follow::width` width = height * ratio. The ratio is
// width / height. The follower's own limits apply, its size kind does not.
struct aspect_style {
  float ratio{1.0F};
  aspect_follow follow{aspect_follow::height};
};

// The node gives up space when its children do not fit in it (row and column
// only, along the main axis of its parent), in proportion to weight * size,
// down to its minimum content size. A node that clips can give up all of its
// content, down to its padding (and its min). See ui_layout.hpp.
struct shrink_style {
  float weight{1.0F};
};

// A row or column that goes on in the next line when the children do not fit.
// `justify` and `align_items` of the node work in each line.
struct wrap_style {
  float line_gap{0.0F};
  alignment line_align{alignment::start};  // the lines in the cross space
};

// Columns and rows of a grid node (`ui.grid`). The children fill the cells
// row by row. The gap between columns is `gap` of the node.
struct grid_style {
  std::vector<sizing> columns{};
  std::vector<sizing> rows{};  // the rows after these are auto_row
  float row_gap{0.0F};
  sizing auto_row{fit()};
};

// A child of a grid: how many tracks it covers.
struct grid_cell {
  int column_span{1};
  int row_span{1};
};

// Lines break at spaces so that the text fits the width its node gets.
struct text_wrap_style {
  float max_width{0.0F};  // 0: the width of the node
};

// A line that is wider than its node ends with `mark` (three full stops when
// no font has it).
struct ellipsis_style {
  char32_t mark{U'\u2026'};
};

// Text drawn in a node. A leaf with text is as big as the text (a fit node),
// and the text is placed in the node by `align` (horizontally) and centered
// vertically. It is cut at the edge of the node. Without a font library
// (`context::set_fonts`) nothing is drawn.
//   wrap      the text wraps at the width the node gets, and the node is as
//             high as the lines (fit height). A fit width is the widest line
//             (limited by its max), a growing width has no minimum from the
//             text. A word wider than the node is broken between glyphs.
//   ellipsis  used when wrap is off.
// The layout of a node is kept between frames while the text, the size, the
// width and the font library stay the same.
struct text_style {
  std::string_view content{};
  float size{0.0F};                // 0: theme.font_size
  std::optional<color> tint{};     // no value: theme.text
  alignment align{alignment::center};
  std::optional<text_wrap_style> wrap{};
  std::optional<ellipsis_style> ellipsis{};
};

// The number on a slider (`slider_options::value_label`). It is drawn over the
// track, in the text colour, and in `theme.on_accent` where the fill is under
// it, so it can be read on both. The value is printed with `decimals` digits
// after the point (negative: the shortest text that is exact); a value that
// is not finite shows as "-". The text is cut with an ellipsis at the track.
struct value_label_style {
  int decimals{2};
  std::string_view prefix{};
  std::string_view suffix{};
  float size{0.0F};  // 0: theme.font_size
};

// The kind options of `slider` and `range_slider`.
struct slider_options {
  std::optional<value_label_style> value_label{};
};

// An image or icon on a node (`node_options::image`, needs `set_images`).
//   id     from image_atlas::add*. An unknown id draws nothing.
//   fit    stretch: fills the node; contain: whole image, aspect kept, inside
//          the node; cover: fills the node, aspect kept, the rest is cut;
//          none: its own size (pixels / scale), in the middle, cut by the node.
//   tint   multiplies the image (no value: white, the image as it is). An
//          icon (add_mask) is white: the tint is its colour.
//   slice  nine-slice, in image pixels from each edge. The corners keep their
//          size (pixels / scale), the edges and the middle stretch. Overrides fit.
//   scale  image pixels per logical unit (2: a 64 pixel image is 32 units).
// A node with an image and no size of its own is as big as the image.
enum class image_fit : std::uint8_t { stretch, contain, cover, none };
struct image_style {
  image_id id{no_image};
  image_fit fit{image_fit::contain};
  std::optional<color> tint{};
  edges slice{};
  float scale{1.0F};
};

// What a text field shows while it is empty.
struct placeholder_style {
  std::string_view content{};
  std::optional<color> tint{};  // no value: the text color, faded
};

// How a Tab key is handled by a text area.
enum class tab_mode : std::uint8_t {
  focus,   // Tab moves the focus (default)
  spaces   // Tab inserts spaces up to the next tab stop; Shift+Tab moves the focus
};

// Options of `text_area` (the look is the node_options).
struct text_area_options {
  bool wrap{true};              // soft wrap at the width of the area; off: scrolls sideways
  tab_mode tab{tab_mode::focus};
  int tab_width{4};             // columns (code points) of a tab stop, at least 1
  std::size_t max_length{0};    // most code points in the value (0: no limit)
  // Called for each code point that is typed or pasted (newline included).
  // False: the code point is dropped. Empty: all pass.
  std::function<bool(char32_t)> filter{};
};

// The keys that a focused node handles itself. The arrow keys that it does not
// handle move the focus to the nearest focusable node in that direction.
// `page` is Page Up and Page Down, `tab` is Tab without Shift (Shift+Tab still
// moves the focus). Home and End are always the node's.
enum class key_use : std::uint8_t {
  none = 0,
  left = 1,
  right = 2,
  up = 4,
  down = 8,
  page = 16,
  tab = 32,
  text = 64,  // the node edits text: it takes every key that has no Ctrl, Alt or Super (see `shortcut`)
  horizontal = left | right,
  vertical = up | down,
  arrows = horizontal | vertical
};
[[nodiscard]] constexpr key_use operator|(key_use a, key_use b) noexcept {
  return static_cast<key_use>(static_cast<std::uint8_t>(a) | static_cast<std::uint8_t>(b));
}
[[nodiscard]] constexpr bool has(key_use set, key_use bit) noexcept {
  return (static_cast<std::uint8_t>(set) & static_cast<std::uint8_t>(bit)) != 0U;
}

// A node with this makes its subtree a focus scope: Tab, Shift+Tab and the
// arrow keys move the focus only between the focusable nodes inside it (a
// modal pane). When several scopes are declared, the last one in declaration
// order is the active one. A click outside it does not take the focus.
struct focus_scope_style {
  // The focus moves into the scope when it appears (the first focusable node),
  // unless it is inside already.
  bool autofocus{true};
  // When the scope is not declared any more, the focus goes back to the node
  // that had it before the scope appeared (if that is still there and the
  // focus is not on something else).
  bool restore{true};
};

// Anchored floating: a floating node that attaches to a rectangle. The place
// is computed from the presented rectangle of the target and the size the node
// had in the last frame, so a node seen for the first time is hidden for one
// frame (it fades in at its place). The node has no spring of its own
// (motion::none): the target already animates, so the node follows it with no
// extra lag or overshoot (one frame behind), and it moves with its parent.
enum class anchor_side : std::uint8_t { top, bottom, left, right, over };

struct anchor_style {
  // A node by id (its presented rectangle of the last frame, window
  // coordinates). 0: none. A target that is not there (yet) falls back to
  // `area`; with no `area` the node is hidden.
  id_type target{0};
  // A rectangle given by the application, in window coordinates (a context
  // menu at the pointer: a rectangle of size zero).
  std::optional<rect> area{};
  anchor_side side{anchor_side::bottom};
  // Along the other axis: start, center or end of the target (space_between
  // is start). For `over` both axes use it.
  alignment align{alignment::start};
  float gap{0.0F};
  // The node leaves the window: it goes to the opposite side, and shifts to
  // stay inside along the other axis. On neither side it fits: it stays on the
  // side with more room and is clamped. Off: exactly as asked.
  bool flip{true};
};

// A tooltip on any node (`node_options::hover_text`): it shows when the
// pointer has been on the node for `delay` seconds (at once with
// `theme.motion_scale` 0). A press, a wheel turn, leaving the node, a node
// that is culled or not declared hide it. It never takes the pointer or the
// focus. One tooltip at a time.
struct hover_text_style {
  std::string_view text{};
  float delay{0.5F};
  anchor_side side{anchor_side::bottom};
  // The keyboard focus on the node shows it too (after the keyboard was used),
  // with the same delay.
  bool on_focus{false};
};

struct anchor_placement {
  vec2 position{};
  anchor_side side{anchor_side::bottom};  // the side after the flip
  // False when the node, as placed, is not inside the bounds. A window host
  // can then show it another way (an OS window: see TODO.md).
  bool fits{true};
  // False when the place that was asked for (on the side after the flip) is not
  // inside the bounds, so the node was moved or cut to fit. This is when a
  // popup becomes an OS window. With no flip it is the same as `fits`.
  bool exact{true};
};

// A popup that does not fit in its window can be an OS window (a popup
// surface with the window as its parent). The context asks the host through
// `os_popup_hook`, in the pass that declares the popup; the host draws `body`
// in the context of the popup window, now, and answers with the size of the
// content. No answer: the popup stays in the window.
class context;
struct theme;

struct os_popup_request {
  id_type id{0};
  vec2 size{};      // the size the content needs, logical units
  vec2 position{};  // top left corner of the popup in the window, logical units
  bool* open{nullptr};  // set to false by the popup window when it is dismissed
  bool tooltip{false};  // takes no input and no focus
  std::function<void(context&)> const* body{nullptr};
  theme const* style_theme{nullptr};  // the theme in force where it was declared (style overrides)
};

struct os_popup_result {
  vec2 size{};  // the content of the popup window now
  bool chain_closed{false};  // a menu item closed the whole chain of menus
};

using os_popup_hook = std::function<std::optional<os_popup_result>(os_popup_request const&)>;

namespace detail {

[[nodiscard]] MM_UI_INLINE float anchor_start(float t0, float t1, float size, alignment a) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE float anchor_start(float t0, float t1, float size, alignment a) noexcept {
  switch (a) {
    case alignment::center:
      return (t0 + t1 - size) * 0.5F;
    case alignment::end:
      return t1 - size;
    default:
      return t0;
  }
}
#endif

[[nodiscard]] MM_UI_INLINE bool inside(vec2 position, float w, float h, rect bounds) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE bool inside(vec2 position, float w, float h, rect bounds) noexcept {
  return position.x >= bounds.x && position.y >= bounds.y && position.x + w <= bounds.right() &&
         position.y + h <= bounds.bottom();
}
#endif

[[nodiscard]] MM_UI_INLINE float anchor_clamp(float p, float size, float b0, float b1) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE float anchor_clamp(float p, float size, float b0, float b1) noexcept {
  auto const hi = b1 - size;
  return hi < b0 ? b0 : std::clamp(p, b0, hi);
}
#endif

}  // namespace detail

// Pure placement. `target` and `bounds` in the same coordinates; the result is
// the top left corner of the node.
[[nodiscard]] MM_UI_INLINE anchor_placement place_anchored(rect target, vec2 size, rect bounds,
                                                     anchor_style const& style) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE anchor_placement place_anchored(
    rect target,
    vec2 size,
    rect bounds,
    anchor_style const& style) noexcept {
  auto const w = std::max(0.0F, size.x);
  auto const h = std::max(0.0F, size.y);
  auto const gap = style.gap;
  anchor_placement out;
  out.side = style.side;
  if (style.side == anchor_side::over) {
    out.position = {detail::anchor_start(target.x, target.right(), w, style.align),
                    detail::anchor_start(target.y, target.bottom(), h, style.align)};
    out.exact = detail::inside(out.position, w, h, bounds);
    if (style.flip) {
      out.position.x = detail::anchor_clamp(out.position.x, w, bounds.x, bounds.right());
      out.position.y = detail::anchor_clamp(out.position.y, h, bounds.y, bounds.bottom());
    }
  } else {
    auto const vertical = style.side == anchor_side::top || style.side == anchor_side::bottom;
    auto const t0 = vertical ? target.y : target.x;
    auto const t1 = vertical ? target.bottom() : target.right();
    auto const s = vertical ? h : w;
    auto const b0 = vertical ? bounds.y : bounds.x;
    auto const b1 = vertical ? bounds.bottom() : bounds.right();
    auto const want_before = style.side == anchor_side::top || style.side == anchor_side::left;
    auto const before = t0 - gap - s;
    auto const after = t1 + gap;
    auto const fits = [&](float p) { return p >= b0 && p + s <= b1; };
    auto use_before = want_before;
    if (style.flip && !fits(want_before ? before : after)) {
      if (fits(want_before ? after : before)) {
        use_before = !want_before;
      } else {
        auto const room_before = t0 - gap - b0;
        auto const room_after = b1 - (t1 + gap);
        if (want_before ? room_after > room_before : room_before > room_after) {
          use_before = !want_before;
        }
      }
    }
    auto main_pos = use_before ? before : after;
    auto cross_pos = vertical ? detail::anchor_start(target.x, target.right(), w, style.align)
                              : detail::anchor_start(target.y, target.bottom(), h, style.align);
    out.exact = detail::inside(vertical ? vec2{cross_pos, main_pos} : vec2{main_pos, cross_pos}, w, h, bounds);
    if (style.flip) {
      main_pos = detail::anchor_clamp(main_pos, s, b0, b1);
      cross_pos = vertical ? detail::anchor_clamp(cross_pos, w, bounds.x, bounds.right())
                           : detail::anchor_clamp(cross_pos, h, bounds.y, bounds.bottom());
    }
    out.position = vertical ? vec2{cross_pos, main_pos} : vec2{main_pos, cross_pos};
    out.side = vertical ? (use_before ? anchor_side::top : anchor_side::bottom)
                        : (use_before ? anchor_side::left : anchor_side::right);
  }
  out.fits = out.position.x >= bounds.x && out.position.y >= bounds.y &&
             out.position.x + w <= bounds.right() && out.position.y + h <= bounds.bottom();
  return out;
}
#endif

// Where the top left corner of a popup goes when it must be placed exactly as
// asked, with no flip and no clamp (the window system keeps the popup on the
// display). Pure.
[[nodiscard]] MM_UI_INLINE vec2 popup_corner(rect target, vec2 size, anchor_style style) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE vec2 popup_corner(rect target, vec2 size, anchor_style style) noexcept {
  style.flip = false;
  return place_anchored(target, size, {}, style).position;
}
#endif

// How the tabs and the dock look (`theme::dock`). A value that is not set
// follows the base theme (widget, accent, text, radii).
struct dock_theme {
  float tab_height{0.0F};  // 0: theme.control_height
  float tab_inset{6.0F};   // the tab is this much lower than its bar
  float tab_padding{10.0F};
  std::optional<float> tab_radius{};  // theme.radius
  std::optional<color> tab_fill{};    // an idle tab; clear
  std::optional<color> tab_hot{};     // hot or pressed; theme.widget
  std::optional<color> tab_text{};    // the chosen tab; theme.text
  float tab_text_dim{0.82F};          // the other tabs: this share of the alpha
  float close_size{16.0F};
  float close_radius{4.0F};
  float accent_line{2.0F};            // the line under the chosen tab
  std::optional<color> accent{};      // line, insertion marker, preview; theme.accent
  std::optional<color> group_fill{};  // theme.panel with panel_opacity
  std::optional<float> group_radius{};  // theme.panel_radius
  float preview_alpha{0.25F};
  float preview_border{2.0F};
  float preview_inset{3.0F};
  float marker_width{3.0F};           // the insertion marker of a tab drag
  float pull_out_distance{8.0F};      // a tab this far from its bar becomes a pane
  character preview_character{character::settle};  // the drop preview moves with this
  float maximize_size{12.0F};         // the maximize button
  float overflow_width{26.0F};        // the button that lists the tabs that do not fit
};

// Style overrides ---------------------------------------------------------------
//
// What a control reads from the theme can be set for one node, or for a block
// (`ui.style`). No value: the value of the parent, and at the top the value of
// `context::theme`. A value is used by the node and by everything declared
// inside it (controls, panels, popups, panes, the tips of its nodes), so a
// container with `.accent` colours all the controls in it. An explicit option
// of a control (`.fill`, `.radius`, ...) wins over any override. `theme` itself
// does not change: it is the default.
// Columns: option name, name in `theme`, type. Not here: `background` (the
// host clears the window), motion (`motion_scale`, `response`, `fade_first_frame`),
// `cull`, `key_acceleration`, `scroll_step`.
// One override: "no value" costs no flag and no heap. A number or a colour
// keeps a reserved NaN pattern (a NaN that a caller makes is a value); the
// big settings are shared and immutable (null: no value). So the whole set is
// small to zero and to copy, and `_has_style` is a few compares.
namespace detail {
inline constexpr std::uint32_t unset_bits = 0x7FC05E7DU;
[[nodiscard]] MM_UI_INLINE float unset_float() noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE float unset_float() noexcept { return std::bit_cast<float>(unset_bits); }
#endif
[[nodiscard]] MM_UI_INLINE bool is_unset(float v) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE bool is_unset(float v) noexcept { return std::bit_cast<std::uint32_t>(v) == unset_bits; }
#endif
}  // namespace detail

template <typename T>
class style_slot {
public:
  style_slot() noexcept = default;
  style_slot(std::nullopt_t) noexcept {}
  style_slot(T const& value) : _value{std::make_shared<T const>(value)} {}
  style_slot(std::optional<T> const& value) {
    if (value) {
      _value = std::make_shared<T const>(*value);
    }
  }
  [[nodiscard]] bool has_value() const noexcept { return _value != nullptr; }
  [[nodiscard]] explicit operator bool() const noexcept { return has_value(); }
  [[nodiscard]] T const& operator*() const noexcept { return *_value; }
  [[nodiscard]] T const* operator->() const noexcept { return _value.get(); }
  [[nodiscard]] T value_or(T const& other) const { return _value ? *_value : other; }
  void reset() noexcept { _value.reset(); }

private:
  std::shared_ptr<T const> _value;
};

template <>
class style_slot<float> {
public:
  constexpr style_slot() noexcept = default;
  constexpr style_slot(std::nullopt_t) noexcept {}
  constexpr style_slot(float value) noexcept : _value{value} {}
  [[nodiscard]] bool has_value() const noexcept { return !detail::is_unset(_value); }
  [[nodiscard]] explicit operator bool() const noexcept { return has_value(); }
  [[nodiscard]] float operator*() const noexcept { return _value; }
  [[nodiscard]] float value_or(float other) const noexcept { return has_value() ? _value : other; }
  void reset() noexcept { _value = detail::unset_float(); }

private:
  float _value{detail::unset_float()};
};

template <>
class style_slot<color> {
public:
  style_slot() noexcept = default;
  style_slot(std::nullopt_t) noexcept {}
  style_slot(color const& value) noexcept : _value{value} {}
  [[nodiscard]] bool has_value() const noexcept { return !detail::is_unset(_value.r); }
  [[nodiscard]] explicit operator bool() const noexcept { return has_value(); }
  [[nodiscard]] color const& operator*() const noexcept { return _value; }
  [[nodiscard]] color value_or(color const& other) const noexcept { return has_value() ? _value : other; }
  void reset() noexcept { _value.r = detail::unset_float(); }

private:
  color _value{detail::unset_float(), 0.0F, 0.0F, 1.0F};
};

#define MM_UI_STYLE_FIELDS(X)       \
  X(accent, accent, color)          \
  X(on_accent, on_accent, color)    \
  X(text_color, text, color)        \
  X(handle, handle, color)          \
  X(widget, widget, color)          \
  X(panel, panel, color)            \
  X(border_color, border, color)    \
  X(border_width, border_width, float)       \
  X(control_radius, radius, float)           \
  X(panel_radius, panel_radius, float)       \
  X(font_size, font_size, float)             \
  X(spacing, spacing, float)                 \
  X(panel_padding, padding, float)           \
  X(control_height, control_height, float)   \
  X(button_width, button_width, float)       \
  X(slider_width, slider_width, float)       \
  X(handle_width, handle_width, float)       \
  X(handle_peek, handle_peek, float)         \
  X(handle_thin, handle_thin, float)         \
  X(scrollbar_width, scrollbar_width, float) \
  X(disabled_alpha, disabled_alpha, float)   \
  X(panel_opacity, panel_opacity, float)     \
  X(panel_shadow, shadow, shadow_style)      \
  X(panel_blur, panel_blur, blur_style)      \
  X(dock, dock, dock_theme)

// The same list as a value, for `ui.style(overrides, body)` and the options of
// windows and popups.
struct style_overrides {
#define MM_UI_STYLE_MEMBER(name, field, type) style_slot<type> name{};
  MM_UI_STYLE_FIELDS(MM_UI_STYLE_MEMBER)
#undef MM_UI_STYLE_MEMBER
};

struct node_options {
  // Identity. Empty means "by position among the unnamed siblings". Two
  // siblings must not have the same name.
  std::string_view id{};
  sizing width{fit()};
  sizing height{fit()};
  edges padding{};
  float gap{0.0F};
  alignment justify{alignment::start};
  alignment align_items{alignment::start};
  // Layout features, off without a value. Floating nodes have no margin.
  std::optional<edges> margin{};
  std::optional<aspect_style> aspect{};
  std::optional<shrink_style> shrink{};
  std::optional<wrap_style> wrap{};
  std::optional<grid_style> grid{};   // use ui.grid
  std::optional<grid_cell> cell{};    // a child of a grid
  bool clip{false};
  vec2 content{};  // size of a leaf, without padding
  bool floating{false};
  vec2 offset{};  // floating only
  color fill{0.0F, 0.0F, 0.0F, 0.0F};
  std::optional<color> fill_hot{};     // interactive only
  std::optional<color> fill_active{};  // interactive only
  // A gradient instead of `fill` (the fill is not drawn). A hot or pressed
  // control moves its colours toward the text colour, as the fill does.
  std::optional<gradient_style> fill_gradient{};
  // Panels and controls get the border of the theme if they have none.
  std::optional<border_style> border{};
  float radius{0.0F};
  bool interactive{false};
  bool blocks_pointer{false};  // floating nodes always block
  bool visible{true};          // fades in and out
  motion layout_motion{motion::smooth};
  // How the node's own offset and size spring arrives. No value: the
  // theme's `response.layout_character` (settle). `lively` overshoots by about
  // 7 %: only for things where that is harmless. Nodes that should stay
  // together (neighbours) must use the same character.
  std::optional<character> layout_character{};
  // Floating only: the node counts as being within its parent. It moves back
  // inside, and shrinks if the parent is smaller than the node.
  bool keep_inside{true};
  // The window must be big enough to show this node (see window_limit). With
  // several such nodes the biggest need wins. The application reads
  // min_viewport_size() and gives it to the window (sdl_input::set_min_size
  // does it for SDL).
  std::optional<window_limit> limits_window{};
  // Floating nodes can cast a shadow, so they look like they float. Panes
  // have the shadow of the theme.
  std::optional<shadow_style> shadow{};
  // Backdrop blur: what is behind the node is blurred and shown under it (see
  // blur_style). Off without a value. A window with no blurred node pays
  // nothing for it. Panels and panes take `theme.panel_blur` if they have none.
  std::optional<blur_style> blur{};
  // The pointer sets a size with this node (a divider, a resize grip). While
  // it is held, nothing in the layout of its parent animates: the neighbors
  // stay on the node, with no delay.
  bool drives_layout{false};
  // The shape of the pointer over this node, and while it holds the pointer.
  cursor_shape cursor{cursor_shape::arrow};
  // Stacking of floating siblings: a higher z is drawn later and takes the
  // pointer first. The same z: in the order of declaration. Floating nodes
  // are always above the nodes in the flow of their parent.
  int z{0};
  // Pressing it (or anything in it) is a request to bring it to the front.
  // Panes have it: the context gives them a z that is higher than the others.
  bool raise_on_press{false};
  // The shape is drawn this much wider on the right, under what comes after
  // it (a slider fill goes to the middle of its handle). Layout, hit area and
  // children are not changed.
  float overhang{0.0F};
  // The keyboard can go here: Tab moves between focusable nodes in the order
  // they were declared, a click focuses, Enter and Space click it, the arrow
  // keys step it. The widgets are focusable.
  bool focusable{false};
  // Pressing it does not change the focus (the bar and the edges of a pane:
  // dragging a pane does not take the focus from what is inside it). Needs
  // `interactive`.
  bool keeps_focus{false};
  // Which keys of a focused node it handles itself (the others navigate).
  key_use uses_keys{key_use::none};
  // Off without a value. See focus_scope_style.
  std::optional<focus_scope_style> focus_scope{};
  // The wheel scrolls this node (set by scroll()).
  bool scrollable{false};
  // A row of a virtualised list (list()): the node and what it contains are
  // not removed when they scroll out, so they leave no ghost, and they do not
  // fade in when they scroll in (they do in the first frame of the list).
  bool virtual_item{false};
  std::optional<text_style> text{};
  std::optional<image_style> image{};
  // Text fields: shown while the value is empty. No value: nothing.
  std::optional<placeholder_style> placeholder{};
  // Floating only: the node does not take the pointer (floating nodes
  // block it otherwise), so what is under it gets the press.
  bool passes_pointer{false};
  // Off without a value. A floating node attached to a rectangle (see
  // anchor_style). It sets `floating`, `keep_inside = false` and
  // `layout_motion = motion::none`; `offset` is computed. Put it last so the
  // other fields keep their order.
  std::optional<anchor_style> anchor{};
  // Off without a value. See hover_text_style. Last, like `anchor`.
  std::optional<hover_text_style> hover_text{};
  // This node and everything inside it is off: no pointer, no focus, no keys,
  // no hover text, and it is drawn at `theme.disabled_alpha`. Last, like
  // `hover_text`. `ui.disabled(on, body)` does the same for what a body declares.
  bool disabled{false};
  // Style overrides (see MM_UI_STYLE_FIELDS), last so the other fields keep
  // their order. They cascade to what is declared inside the node.
#define MM_UI_STYLE_MEMBER(name, field, type) style_slot<type> name{};
  MM_UI_STYLE_FIELDS(MM_UI_STYLE_MEMBER)
#undef MM_UI_STYLE_MEMBER
};

// The rows of ui.list: all as high as `item_height`; `overscan` rows are
// declared beyond the view on each side.
struct list_style {
  float item_height{24.0F};
  std::size_t overscan{2};
  bool horizontal{false};    // rows wider than the region scroll sideways (needs `content_width`)
  float content_width{0.0F}; // the width of the rows (0: the width of the region)
};

// What ui.scroll does besides scrolling up and down. `horizontal`: content
// wider than the region scrolls sideways (wheel x, Shift + wheel, a bar at the
// bottom, Left and Right on a focused region). `content_width`: the width of
// the content (0: as wide as what is in it, measured in the last frame).
struct scroll_options {
  bool horizontal{false};
  float content_width{0.0F};
};

// Data views: options and results -----------------------------------------------

enum class drop_where : std::uint8_t { before, inside, after };

// ui.tree. `item_height` is the height of every row, `indent` the width that a
// level adds. `label` (optional) gives the text of a node for type-ahead (the
// first letter of a typed character).
struct tree_style {
  float item_height{24.0F};
  float indent{16.0F};
  std::size_t overscan{2};
  select_mode select{select_mode::single};
  bool drag{false};  // report drags of rows (see tree_result)
  std::function<std::string(std::uint64_t)> label{};
};

// What a row tells its body.
struct tree_row {
  std::size_t row{0};
  std::size_t depth{0};
  bool has_children{false};
  bool expanded{false};
  bool selected{false};
  bool cursor{false};  // the row of the keyboard cursor
};

struct tree_result {
  bool selection_changed{false};
  bool expansion_changed{false};
  std::uint64_t toggled{0};    // a node that the user expanded or collapsed in this frame
  std::uint64_t activated{0};  // double click or Enter on a node
  std::uint64_t context_key{0};  // right click on a node
  vec2 context_at{};
  // With `tree_style::drag`: a row dragged more than 4 units. `dragging` is its key
  // while the pointer is held, `drag_over` the row under the pointer and `drag_where`
  // the part of it (a quarter above, a quarter below, the middle). `dropped` is
  // true in the frame of the release (the keys then are the last ones).
  bool drag_started{false};
  bool dropped{false};
  std::uint64_t dragging{0};
  std::uint64_t drag_over{0};
  drop_where drag_where{drop_where::inside};
};

// ui.table. `row_height` is the height of every row.
struct table_style {
  float row_height{24.0F};
  float header_height{0.0F};  // 0: theme.control_height
  std::size_t overscan{2};
  select_mode select{select_mode::single};
};

struct table_result {
  bool selection_changed{false};
  bool sort_changed{false};     // `sort` was changed by a click on a header
  bool widths_changed{false};   // a column was resized
  std::uint64_t activated{0};   // row key: double click or Enter
  std::size_t activated_row{no_row};
  std::uint64_t context_key{0};  // right click on a row
  vec2 context_at{};
};

// Basic controls: options and results -------------------------------------------

// What a text field accepts. `filter` and `accept` work on one code point
// (`accept` is asked after `filter`); a typed code point that fails is
// ignored, and a paste loses the code points that fail. `max_length` counts
// code points of the whole value (0: no limit): typing and pasting stop when
// it is full (a paste is cut at a cluster); a value that the program sets
// longer is kept, and can only get shorter. `secret` shows `mask` for each
// cluster, and gives nothing to the clipboard (copy and cut do nothing, a
// word is the whole text). `clear_button` adds a small button at the right
// end that empties the field.
enum class text_filter : std::uint8_t {
  none,
  digits,        // 0-9
  hex,           // 0-9 a-f A-F
  alphanumeric,  // ASCII letters and digits
  number         // 0-9 + - . , e E (no order check: the program parses)
};

struct text_rules {
  std::size_t max_length{0};
  text_filter filter{text_filter::none};
  bool (*accept)(char32_t){nullptr};
  bool secret{false};
  char32_t mask{U'\u2022'};
  bool clear_button{false};
};

[[nodiscard]] constexpr bool text_accepts(text_rules const& rules, char32_t cp) noexcept {
  auto const digit = cp >= U'0' && cp <= U'9';
  auto const letter = (cp >= U'a' && cp <= U'z') || (cp >= U'A' && cp <= U'Z');
  auto ok = true;
  switch (rules.filter) {
    case text_filter::none:
      break;
    case text_filter::digits:
      ok = digit;
      break;
    case text_filter::hex:
      ok = digit || (cp >= U'a' && cp <= U'f') || (cp >= U'A' && cp <= U'F');
      break;
    case text_filter::alphanumeric:
      ok = digit || letter;
      break;
    case text_filter::number:
      ok = digit || cp == U'+' || cp == U'-' || cp == U'.' || cp == U',' || cp == U'e' || cp == U'E';
      break;
  }
  return ok && (rules.accept == nullptr || rules.accept(cp));
}

// The code points of `text` that the rules accept (bad UTF-8 is U+FFFD first).
[[nodiscard]] MM_UI_INLINE std::string text_filtered(text_rules const& rules, std::string_view text);
#ifdef MM_UI_BODIES
MM_UI_INLINE std::string text_filtered(text_rules const& rules, std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (std::size_t i = 0; i < text.size();) {
    auto const cp = utf8::decode(text, i);
    if (text_accepts(rules, cp)) {
      utf8::append(out, cp);
    }
  }
  return out;
}
#endif

[[nodiscard]] MM_UI_INLINE std::size_t text_code_points(std::string_view text) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE std::size_t text_code_points(std::string_view text) noexcept {
  auto count = std::size_t{0};
  for (std::size_t i = 0; i < text.size(); ++count) {
    (void)utf8::decode(text, i);
  }
  return count;
}
#endif

// The longest start of `text` (whole clusters) that fits in `room` code points.
[[nodiscard]] MM_UI_INLINE std::string_view text_limited(std::string_view text, std::size_t room) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE std::string_view text_limited(std::string_view text, std::size_t room) noexcept {
  auto end = std::size_t{0};
  auto used = std::size_t{0};
  while (end < text.size()) {
    auto const next = utf8::next_cluster(text, end);
    if (next <= end) {
      break;
    }
    auto const cluster = text_code_points(text.substr(end, next - end));
    if (used + cluster > room) {
      break;
    }
    used += cluster;
    end = next;
  }
  return text.substr(0, end);
}
#endif

// The numbers of number_input, drag_value and stepper. A bound that is NaN is
// no bound, infinity is the biggest number; `low` above `high` makes both the
// same as `low`. `step` that is
// not above 0 (or is NaN or infinite) is 1.
struct number_options {
  double low{-std::numeric_limits<double>::infinity()};
  double high{std::numeric_limits<double>::infinity()};
  double step{1.0};
  int decimals{-1};         // digits after the point (at most 12); -1: as short as it can be
  double drag_speed{0.0};   // drag_value: units per logical unit of drag; 0: from the range, else step / 4
};

// A progress bar that does not know the end: a piece that runs along it.
struct progress_style {
  float period{1.6F};   // seconds for one run (not above 0: the default)
  float length{0.35F};  // share of the bar (between 0.05 and 0.9)
};

struct chip_options {
  bool closable{false};  // a close button, and Backspace or Delete on the focused chip
  bool selected{false};  // drawn toward the accent
};

struct chip_result {
  bool clicked{false};
  bool closed{false};
  [[nodiscard]] explicit operator bool() const noexcept { return clicked; }
};

struct motion_response {
  float scroll{0.15F};
  float layout{0.25F};
  float hover{0.12F};
  float press{0.06F};
  float appear{0.20F};
  // The character of each role (all settle). Hover, press and appear have no
  // choice: their values are used as mix factors and alpha, which must stay in
  // 0..1. Layout stays settle unless a node asks (`node_options::layout_character`).
  character layout_character{character::settle};
  character scroll_character{character::settle};
};

// A held arrow key (the system repeats it) steps a slider or a splitter faster
// the longer it is held: once for the first `delay` seconds, then 2 times, and
// one more every `ramp` seconds, up to `max_factor`. Measured with the time
// stamps of the key events. A new press starts again.
struct key_acceleration_style {
  float delay{0.4F};
  float ramp{0.5F};
  int max_factor{8};
};

// Scroll inertia: a burst of wheel events (each less than `window` seconds
// after the one before) gives the region a speed, and after the burst the
// target runs on with that speed, which falls by e per `decay` seconds.
// A single notch has no inertia. `gain` scales the speed, `max_speed` limits it
// (units per second).
struct scroll_inertia_style {
  float window{0.12F};
  float decay{0.25F};
  float gain{1.0F};
  float max_speed{6000.0F};
};

// The Rose Pine palettes (rosepinetheme.org), dawn is the light one.
namespace rose_pine {

struct palette {
  color base, surface, overlay, muted, subtle, text, love, gold, rose, pine, foam, iris;
  color highlight_low, highlight_med, highlight_high;
};

inline constexpr palette dawn{rgb8(0xfaf4ed), rgb8(0xfffaf3), rgb8(0xf2e9e1), rgb8(0x9893a5), rgb8(0x797593),
                              rgb8(0x575279), rgb8(0xb4637a), rgb8(0xea9d34), rgb8(0xd7827e), rgb8(0x286983),
                              rgb8(0x56949f), rgb8(0x907aa9), rgb8(0xf4ede8), rgb8(0xdfdad9), rgb8(0xcecacd)};

inline constexpr palette main{rgb8(0x191724), rgb8(0x1f1d2e), rgb8(0x26233a), rgb8(0x6e6a86), rgb8(0x908caa),
                              rgb8(0xe0def4), rgb8(0xeb6f92), rgb8(0xf6c177), rgb8(0xebbcba), rgb8(0x31748f),
                              rgb8(0x9ccfd8), rgb8(0xc4a7e7), rgb8(0x21202e), rgb8(0x403d52), rgb8(0x524f67)};

}  // namespace rose_pine

struct theme {
  // Engine culling: a node whose shape, shadow and ring are outside the clip and
  // the window is not emitted (no shape, no hit, no snapshot), and a clipping
  // node that is outside takes its subtree with it. Off only to compare.
  bool cull{true};
  // Glass: how opaque panels and panes are. 1 is solid. Less lets what is
  // under them show through. Under a pane in a window that is the content of
  // the window itself: the window as a whole stays opaque. Controls stay
  // solid, so they can be read. (The window is only see-through where it is
  // a card: see window_options::transparent.)
  float panel_opacity{0.86F};
  float disabled_alpha{0.45F};  // what a disabled node shows of its colours
  // The default is Rose Pine Dawn. `theme::rose_pine()` is the dark one.
  color background{rose_pine::dawn.base};  // what the window is cleared to
  color panel{rose_pine::dawn.surface};
  color border{rose_pine::dawn.highlight_med};
  color widget{rose_pine::dawn.overlay};
  color accent{rose_pine::dawn.iris};
  color handle{rose_pine::dawn.base};  // slider handles: apart from panel, track and fill; a hot handle moves to the text colour
  color on_accent{rose_pine::dawn.surface};  // marks on the accent colour (badge text, toggle knob)
  color text{rose_pine::dawn.text};
  float font_size{14.0F};  // logical units (em)
  std::optional<shadow_style> shadow{
    shadow_style{.tint = {rose_pine::dawn.text.r, rose_pine::dawn.text.g, rose_pine::dawn.text.b, 0.22F},
                 .blur = 18.0F,
                 .offset = {0.0F, 6.0F}}};  // panes have it
  // Backdrop blur of panels and panes: a strong one, with the surface colour
  // laid over it. No value turns it off. It shows through `panel_opacity`.
  std::optional<blur_style> panel_blur{
    blur_style{.radius = 28.0F, .tint = {rose_pine::dawn.surface.r, rose_pine::dawn.surface.g, rose_pine::dawn.surface.b, 0.3F}}};
  float radius{6.0F};
  float panel_radius{10.0F};
  float border_width{1.0F};
  float spacing{8.0F};
  float padding{12.0F};
  float control_height{28.0F};
  float button_width{96.0F};
  float slider_width{180.0F};
  // A region (scroll, list, tree, table, text area, plot) has no content width
  // of its own, so a `grow` size with no minimum in a parent that fits its
  // content would be zero. It takes these as its minimum then. 0: no floor.
  float region_min_width{180.0F};
  float region_min_height{112.0F};
  float handle_width{12.0F};
  float handle_peek{6.0F};  // the same, while the pointer is over the control or it is held (grows by a spring)
  float handle_thin{2.0F};  // width of a handle at the end of its track (at most handle_width)
  float scroll_step{48.0F};       // units for one notch of the wheel
  std::optional<scroll_inertia_style> scroll_inertia{};  // no value: a region stops with the wheel
  std::optional<key_acceleration_style> key_acceleration{key_acceleration_style{}};
  float scrollbar_width{6.0F};
  motion_response response{};
  // 1 is normal. 0 turns all motion off (reduced motion).
  float motion_scale{1.0F};
  // The nodes of the first frame of a context fade in (the window opens
  // empty and the UI comes up). False: they are there at once. Nodes that
  // come later always fade in.
  bool fade_first_frame{true};
  // Tabs and dock spaces. No value: the same as `dock_theme{}`.
  std::optional<dock_theme> dock{dock_theme{}};

  // The dark palette, with the same blur and glass.
  [[nodiscard]] static theme rose_pine();
};

#ifdef MM_UI_BODIES
MM_UI_INLINE auto theme::rose_pine() -> theme {
  theme t;
  auto const& p = rose_pine::main;
  t.background = p.base;
  t.panel = p.surface;
  t.border = p.highlight_med;
  t.widget = p.overlay;
  t.accent = p.iris;
  t.handle = p.base;
  t.on_accent = p.text;
  t.text = p.text;
  t.shadow = shadow_style{};
  t.panel_blur = blur_style{.radius = 28.0F, .tint = {p.surface.r, p.surface.g, p.surface.b, 0.3F}};
  return t;
}
#endif

// Where a window lives. Declared at the top level of a frame, a window is its
// own OS window. Declared inside another window, it is a pane in the surface
// of that window. `native` makes a nested window an OS window of its own.
enum class placement : std::uint8_t { automatic, native, pane };

// A window that can be docked: declare it inside `ui.dock_space(...)` with
// `.dock = dock_style{}`. Docked, it is a tab (its body shows when it is the
// active tab of its group); not docked, it is a pane, and a pane whose bar is
// dropped on a dock space docks.
struct dock_style {
  std::string_view title{};  // the tab text; empty: window_options::title, then the id
  // A tab has a close button when this is set; closing sets it to false. A
  // panel whose flag is false counts as not declared (it leaves the tree).
  bool* open{nullptr};
  // On its first appearance the panel is docked (as a tab of the first group).
  bool start_docked{false};
};

// How a group is maximized: a double click on a tab, and/or a small button at
// the end of the tab bar. Again restores. Docking a panel on an edge restores.
struct maximize_options {
  bool double_click{true};
  bool button{false};
};

// The area that docked panels fill. Group backgrounds, tab bars, dividers and
// the drop preview are drawn by the space; the panels are declared in its body.
struct dock_options {
  sizing width{grow()};
  sizing height{grow()};
  float tab_height{0.0F};  // 0: theme.control_height
  float divider{6.0F};
  float min_size{64.0F};   // the smallest group (when the space allows it)
  color fill{0.0F, 0.0F, 0.0F, 0.0F};
  // Drop targets and their calm: thin edge strips, a dwell before anything
  // shows, hysteresis (see dock::drop_options). No value: the eager targets (a
  // quarter edge, no dwell, no hysteresis).
  std::optional<dock::drop_options> drop{dock::drop_options{}};
  // Targets on the outer edge of the space (off by default, see dock::outer_drop_options).
  std::optional<dock::outer_drop_options> outer{};
  // Maximize a group inside the space. No value: not possible.
  std::optional<maximize_options> maximize{maximize_options{}};
  // A group whose tabs do not fit in its bar shows the tabs that fit (the
  // active one always) and a button that opens a menu with all of them. False:
  // the bar clips the tabs.
  bool overflow_menu{true};
  // A tab dragged out of its bar with Shift held becomes a floating group (a
  // small window with its own tab bar, in the tree of the space) instead of a
  // pane. False: Shift does nothing.
  bool floating{true};
};

// A small grip in the bottom right corner of a native window: dragging it asks
// the host to resize the window (`window_size_request()`, or the window system itself, see `window_grip_rect()`), also for a window
// that opens at a fixed size (`fit` with `resizable`). The window is never
// smaller than its content (its minimum size).
struct grip_style {
  float size{14.0F};
  // False: nothing is drawn (a card has rounded transparent corners), but the
  // corner still resizes the window and shows the resize cursor.
  bool visible{true};
};

// ui.popup: a floating glass panel attached to a rectangle.
struct popup_options {
  anchor_style anchor{};
  // Set to false when the user clicks outside the popup or presses Escape.
  // False (or set by the application): the popup is not declared. Null: it
  // cannot be dismissed.
  bool* open{nullptr};
  sizing width{fit()};
  sizing height{fit()};
  edges padding{};  // zero: the theme
  float gap{0.0F};  // zero: the theme
  int z{1 << 19};
};

// ui.modal: a centred panel over a scrim that blocks the whole window.
struct modal_options {
  // Set to false when the modal closes itself (close button, Escape, a click
  // on the scrim). False: the modal is not declared (it fades out). Null: it
  // cannot be dismissed, and has no close button.
  bool* open{nullptr};
  std::string title{};  // written in the bar of the panel; empty: no bar unless `closable`
  bool closable{true};  // a close button in the bar (needs `open`)
  vec2 size{};          // zero: the size of the content. A set size scrolls the body.
  bool dismiss_on_scrim{true};  // a click on the scrim closes it (needs `open`)
  float scrim{0.35F};           // opacity of the scrim, in the text colour of the theme
};

enum class confirm_result { pending, ok, cancel };

struct window_options {
  std::string title{};  // OS title of a native window. Empty: the id.
  // Native: size of the OS window when it opens (zero: 900 x 650). Pane:
  // size of the pane (zero: the size of its content).
  vec2 size{};
  vec2 at{32.0F, 32.0F};  // pane: position when it first appears
  // Pane and docked panel: the body scrolls (wheel, bar) when it is bigger
  // than the size the pane was given or resized to, or than the dock group. A
  // pane with no set size is as big as its body and has nothing to scroll.
  bool scroll{true};
  ui::placement placement{ui::placement::automatic};
  // Native: set to false when the window is closed. A window with no `open`
  // ends the loop when it is closed (gui::frame() returns false).
  bool* open{nullptr};
  // Native: shown floating, not tiled. A tiling compositor decides, and a
  // client can only ask: `fit` (a fixed size) is the request that works on
  // Wayland. Where the platform has the hint (not Wayland) the window is also
  // kept on top.
  bool floating{false};
  // Native: the window is exactly as big as its content (the size of the
  // elements declared in it, with no space around them), follows it when it
  // changes, and cannot be resized. For a window that is one element. Its
  // background is transparent unless the body sets one.
  bool fit{false};
  // Native: the window is see-through (the desktop shows behind it) except
  // where something is drawn. For a window that is a card: a rounded element.
  // The compositor is asked to draw no border and no shadow around it, since
  // they would frame the empty corners. `fit` windows are cards.
  bool transparent{false};
  // Can the user resize it? Not set: a pane can (a grip in its corner sets
  // its size, instead of the size of its content), a `fit` window cannot (it
  // is exactly its content), any other window can. A `fit` window that is
  // resizable is never smaller than its content, and can be made bigger: give
  // its content `grow()` to fill it. A torn-off pane has the setting of the
  // pane.
  std::optional<bool> resizable{};
  // Native: draw a resize grip in the corner (a torn-off pane gets one).
  std::optional<grip_style> grip{};
  // Native, first appearance: where the window goes, in the logical
  // coordinates of the window it comes from. Used where the platform lets a
  // program place windows (not Wayland).
  vec2 from{};
  bool placed{false};
  // Inside a dock space: the window can be docked (see dock_style).
  std::optional<dock_style> dock{};
  // Pane: what the bar shows. A non-empty `title` is written in it; `closable`
  // adds a close button that sets `*open` to false (it needs `open`; a pane
  // whose `open` is false is not declared); `collapsible` adds a button that
  // folds the pane to its bar, and a double click on the bar does the same.
  // `collapsed` is the state at the first appearance. The state is kept by the
  // context (`pane_collapsed`, `set_pane_collapsed`). With none of them the
  // bar is the plain grip bar.
  bool closable{false};
  bool collapsible{false};
  bool collapsed{false};
};

struct interaction {
  bool hovered{false};
  bool held{false};
  bool pressed{false};   // went down in this frame
  bool released{false};  // went up in this frame
  bool clicked{false};   // released over the same widget it went down on
  int clicks{0};         // 1, 2, ... for repeated clicks
  vec2 drag{};           // pointer movement since the press, while held
  bool focused{false};   // the keyboard goes here
  int step{0};           // arrow keys on the focused widget: -1, +1 (5 with shift, more when held), summed
  int page{0};           // Page Up / Page Down on the focused widget: +1, -1, summed
  // The same arrow keys by direction on the screen: Right and Down are
  // positive (Left and Up negative), same factors as `step`; Home and End are
  // not in them. For a widget that must tell Up from Down in a row.
  int step_x{0};
  int step_y{0};
  bool changed{false};   // text_edit: the value changed in this frame
  bool submitted{false}; // text_edit: Enter was pressed in the field
  // Other buttons: pressed and released over the same node. Only the left
  // button holds, drags and sets `clicked`; these two are one-shot results.
  bool right_clicked{false};
  bool middle_clicked{false};
  vec2 at{};             // the pointer when the right or middle click was made
  modifiers mods{};      // held at the press or the click (set with `pressed` and `clicked`)
  // The wheel over this node in this frame (summed, in notches: y positive is up, x positive is right). Only an
  // interactive node gets it, the one on top at the pointer. Scroll regions and plots under it still scroll.
  vec2 scrolled{};

  // `if (ui.button("ok")) ...` is a click.
  [[nodiscard]] explicit operator bool() const noexcept { return clicked; }
};

class context;

// Menus --------------------------------------------------------------------------

// Is `p` inside the triangle a, b, c (edges included)? For a pointer that
// goes from a submenu item to its popup.
[[nodiscard]] MM_UI_INLINE bool in_triangle(vec2 p, vec2 a, vec2 b, vec2 c) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE bool in_triangle(vec2 p, vec2 a, vec2 b, vec2 c) noexcept {
  auto const side = [](vec2 u, vec2 v, vec2 w) { return (u.x - w.x) * (v.y - w.y) - (v.x - w.x) * (u.y - w.y); };
  auto const d1 = side(p, a, b);
  auto const d2 = side(p, b, c);
  auto const d3 = side(p, c, a);
  auto const negative = d1 < 0.0F || d2 < 0.0F || d3 < 0.0F;
  auto const positive = d1 > 0.0F || d2 > 0.0F || d3 > 0.0F;
  return !(negative && positive);
}
#endif

// The item after (delta +1) or before (delta -1) `index` among `count` items,
// around at the ends. `count` 0: 0.
[[nodiscard]] MM_UI_INLINE std::size_t menu_neighbor(std::size_t count, std::size_t index, int delta) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE std::size_t menu_neighbor(std::size_t count, std::size_t index, int delta) noexcept {
  if (count == 0U) {
    return 0U;
  }
  if (delta >= 0) {
    return (index + 1U) % count;
  }
  return (index + count - 1U) % count;
}
#endif

struct menu_options {
  anchor_style anchor{};
  // Like popup_options::open: a press outside or Escape sets it to false, and
  // activating an item closes the whole chain of menus the same way.
  bool* open{nullptr};
  float min_width{160.0F};
  // A submenu opens after the pointer has been on its item this long (at once
  // with `theme.motion_scale` 0), and closes this long after the pointer
  // went to another item of the menu (unless it goes toward the submenu).
  float submenu_delay{0.25F};
  float submenu_grace{0.3F};
};

// Where a shortcut works. `focus`: while the keyboard focus is on the node that
// is open at the call, or inside it. `window`: any time in this window.
// `global`: any window of the program (the host posts each key press to the
// shared state, see `context::post_global_key`; it is not an OS wide hot key).
enum class shortcut_scope : std::uint8_t { focus, window, global };

struct shortcut_options {
  shortcut_scope scope{shortcut_scope::window};
  bool enabled{true};  // false: it does not fire and does not take the key
  bool repeat{false};  // fire again for the repeats of a held key
};

struct menu_item_options {
  std::string_view label{};     // empty: the name
  std::string_view shortcut{};  // a hint, dim, at the right (wins over `accelerator` as text)
  // A chord that activates the item (the item returns true, as for a click)
  // while the menu is declared open, and that shows as the hint when
  // `shortcut` is empty (system modifier names). A menu that is closed does
  // not declare its items: declare `ui.shortcut` for the same chord too (no
  // duplicate report for a chord of an item and a `shortcut`).
  std::optional<chord> accelerator{};
  shortcut_scope accelerator_scope{shortcut_scope::window};
  std::string_view icon{};      // a glyph (text) in the left slot
  // A check mark in the left slot; it shows when the value is true. The
  // application owns the value: toggle it when the item is activated.
  std::optional<bool> checked{};
  bool enabled{true};
  // Activating it leaves the menu open.
  bool keep_open{false};
};

// A context menu: `open_from(interaction)` with the result of the area opens
// it at the pointer on a right click; give it to `ui.context_menu`.
struct context_menu_state {
  bool open{false};
  vec2 at{};
  void open_from(interaction const& result) noexcept;
  [[nodiscard]] anchor_style anchor() const noexcept;
};

#ifdef MM_UI_BODIES
MM_UI_INLINE void context_menu_state::open_from(interaction const& result) noexcept {
  if (result.right_clicked) {
    open = true;
    at = result.at;
  }
}

MM_UI_INLINE auto context_menu_state::anchor() const noexcept -> anchor_style {
  return {.area = rect{at.x, at.y, 0.0F, 0.0F}, .side = anchor_side::over};
}
#endif

// The debug overlay (`context::debug_overlay`). The colours are straight alpha.
struct debug_options {
  // The chord that shows and hides it (a window shortcut); no value: only
  // `set_debug_overlay` does.
  std::optional<chord> toggle{chord{key::f12, {}}};
  bool start_visible{false};  // the state at the first call
  bool outlines{true};        // the rectangle of every node, as presented
  bool hover{true};           // the node under the pointer: its outline and its details in the panel
  bool stats{true};           // the panel with the numbers
  color outline_color{0.35F, 0.35F, 0.40F, 0.45F};
  color hover_color{1.0F, 0.55F, 0.0F, 1.0F};
  color hot_color{0.1F, 0.75F, 0.25F, 1.0F};
  color active_color{0.9F, 0.15F, 0.15F, 1.0F};
  color focus_color{0.15F, 0.45F, 0.95F, 1.0F};
};

// What the overlay measured in the last frame it was shown (for tools and tests).
struct debug_stats {
  double cpu_ms{0.0};       // time in `context::frame` (declare, solve, animate, draw list)
  double interval_ms{0.0};  // time between this frame and the one before (at most 100)
  int passes{0};            // dry + live + settle
  bool dry{false};
  bool settled{false};
  std::size_t nodes{0};
  std::size_t ghosts{0};
  std::size_t states{0};
  std::size_t instances{0};  // of the scene, without the outlines
  std::size_t styles{0};
  std::size_t commands{0};
  std::size_t blurs{0};
  std::size_t text_caches{0};
  std::size_t glyphs{0};     // in the atlas of the fonts
  std::size_t outlined{0};   // nodes that got an outline
  id_type hot{0};
  id_type active{0};
  id_type focus{0};
  id_type hover{0};          // the last node under the pointer (the panel is skipped); 0: none
  rect hover_rect{};
  int hover_depth{0};
};

// What the windows of one program share (the host `gui` makes one and gives it
// to every context). A panel declared with `window(id, options, state, body)`
// in a dock space can be docked in a window other than the one that declared
// it: the registry keeps what it needs to declare it there (the body is a
// function without captures and a state that the registry owns, so it cannot
// outlive what it uses). A context without one has a private state, and then
// nothing is shared.
class shared_state {
public:
  shared_state() = default;
  shared_state(shared_state const&) = delete;
  shared_state& operator=(shared_state const&) = delete;

  // The window that has the panel now, or null: the window that declared it.
  [[nodiscard]] context const* host_of(id_type panel) const noexcept;
  [[nodiscard]] bool has(id_type panel) const noexcept { return _panels.contains(panel); }
  [[nodiscard]] std::size_t size() const noexcept { return _panels.size(); }
  // The host calls this at the start of each frame of its loop: the key
  // presses of the last frame are forgotten.
  void clear_keys() noexcept { _global_keys.clear(); }
  [[nodiscard]] std::size_t key_count() const noexcept { return _global_keys.size(); }

private:
  friend class context;
  struct global_key {
    chord what;
    bool repeat{false};
    bool claimed{false};   // the focused node of its window takes the key
    bool consumed{false};  // a shortcut has used it
    bool local_wins{false};  // a window or focus shortcut of its window has the chord
    context const* origin{nullptr};  // the window of the press (compared, never used)
  };
  std::vector<global_key> _global_keys;
  struct lent_panel {
    std::string name;   // the id as the program wrote it
    std::string title;  // what the tab shows
    window_options options;
    std::function<void(context&)> body;  // a copy of what the program passed
    void const* type{nullptr};           // the type of that body ...
    std::vector<unsigned char> bytes;    // ... and its bytes when it is trivially copyable (no new copy while they are equal)
    context* host{nullptr};       // the window whose dock space has it
    id_type space{0};             // and the space
    id_type local{0};             // the id of the panel in that space (differs from the key for a panel inside another panel)
    std::uint64_t hosted_frame{0};  // the frame of the host that declared it last
    id_type outer{0};               // the shared panel whose body declares this one (0: none)
    context* declarer{nullptr};     // the context that declared the body last (it holds the state of the panel)
    std::shared_ptr<void> carried;  // that state while no context holds it (the declarer was destroyed)
  };
  std::unordered_map<id_type, lent_panel> _panels;
};

#ifdef MM_UI_BODIES
MM_UI_INLINE auto shared_state::host_of(id_type panel) const noexcept -> context const* {
  auto const found = _panels.find(panel);
  return found == _panels.end() ? nullptr : found->second.host;
}
#endif

// Plots ------------------------------------------------------------------------
// `ui.plot("p", {opts}, [&](plot_frame& p) { p.line(xs, ys, {.label = "a"}); })`
// draws axes with ticks, a grid and series inside a node (default: as wide as
// its parent, 240 high). The spans must stay valid until `frame()` returns
// (no copy is made). Wheel: zoom about the pointer. Drag: pan. Double click:
// fit. Arrow keys on the focused plot pan. A series with NaN breaks its line.
// The view moves to its target by the layout spring (the owner animates it,
// the labels and the drawing use the shown view). `fit` (default) follows the
// data until the user moves the view; a fixed `view` never follows.
enum class plot_kind : std::uint8_t { line, step, area, scatter, bars, candles, heatmap };
struct plot_series_style {
  std::optional<color> tint{};  // no value: the next colour of the palette (candles: the colour of a rise)
  float thickness{1.5F};        // line and step, units
  float size{4.0F};             // scatter: the diameter
  float width{0.8F};            // bars and candles: share of the distance between them
  std::string_view label{};     // the legend
  std::optional<color> down{};  // candles: the colour of a fall (no value: from the theme)
  std::span<color const> ramp{};  // heatmap: the colour scale, low to high (empty: from the theme)
  std::optional<double> low{};    // heatmap: the value of the first colour (no value: the lowest value)
  std::optional<double> high{};   // and of the last one
  bool colour_bar{true};          // heatmap: the scale with its numbers at the right edge
  bool log_scale{false};          // heatmap: the colour follows log10 of the value
};
struct plot_series {
  plot_kind kind{plot_kind::line};
  std::span<double const> xs;
  std::span<double const> ys;  // candles: the close
  plot_series_style style{};
  std::span<double const> open{};  // candles
  std::span<double const> high{};
  std::span<double const> low{};
  std::span<double const> cells{};  // heatmap: rows x cols, row major, row 0 at y0
  std::size_t cols{0};
  std::size_t rows{0};
  double x0{0.0};  // heatmap: the area of the grid in data units
  double x1{1.0};
  double y0{0.0};
  double y1{1.0};
  plot_ring const* ring{nullptr};  // a ring series: xs and ys come from it when the frame is painted
};
// What the probe of a plot found (`context::plot_probe_of`).
struct plot_probe {
  bool found{false};
  vec2 at{};              // node coordinates
  double x{0.0};          // data coordinates (not log10)
  double y{0.0};
  std::size_t series{0};  // the series number; marked points: series.size() + index
  bool marked{false};
};


// A point that the program puts on a plot at data coordinates (`plot_frame::point`).
struct plot_point_style {
  std::optional<color> tint{};  // no value: the accent colour
  float size{9.0F};             // the diameter, units
  std::string_view label{};     // text next to the point (empty: none); valid until frame() returns
  bool ring{true};              // a hollow ring (false: a filled dot)
};
struct plot_marker {
  double x{0.0};
  double y{0.0};
  plot_point_style style{};
};
class plot_frame {
public:
  void line(std::span<double const> xs, std::span<double const> ys, plot_series_style style = {});
  void step(std::span<double const> xs, std::span<double const> ys, plot_series_style style = {});
  void area(std::span<double const> xs, std::span<double const> ys, plot_series_style style = {});
  void scatter(std::span<double const> xs, std::span<double const> ys, plot_series_style style = {});
  void bars(std::span<double const> xs, std::span<double const> ys, plot_series_style style = {});
  // Candles at `xs`: `close` is the series value. A rise (close >= open) has the colour of `style.tint`, a fall `style.down`.
  void candles(std::span<double const> xs, std::span<double const> open, std::span<double const> high, std::span<double const> low,
               std::span<double const> close, plot_series_style style = {});
  // A grid of `cols` x `rows` values (row major, row 0 at the bottom) over [x0, x1] x [y0, y1], coloured by the scale.
  void heatmap(std::span<double const> cells, std::size_t cols, std::size_t rows, double x0, double x1, double y0, double y1,
               plot_series_style style = {});
  // A series of the newest `capacity` samples that the plot keeps: the program pushes samples to the
  // returned ring (any time, no allocation per frame, no span to keep valid). Call it every frame with the
  // same order and capacity; the ring is the same object each time. A new capacity drops the samples.
  // A ring that a frame does not ask for is dropped.
  plot_ring& ring(std::string_view label, std::size_t capacity, plot_series_style style = {}, plot_kind kind = plot_kind::line);
  // Counts of `values` in `bins` equal bins of [low, high] (no value: the extremes), drawn as bars.
  // A marked point at data coordinates, drawn above the series. The point is
  // part of the probe: the pointer snaps to it like to a sample.
  void point(double x, double y, plot_point_style style = {});
  void histogram(std::span<double const> values, int bins, plot_series_style style = {}, std::optional<double> low = {},
                 std::optional<double> high = {});

private:
  friend class context;
  void _add(plot_kind kind, std::span<double const> xs, std::span<double const> ys, plot_series_style const& style);
  std::vector<plot_series>* _out{nullptr};
  std::deque<std::vector<double>>* _store{nullptr};  // data made by the frame itself (histograms)
  std::deque<plot_ring>* _rings{nullptr};
  std::vector<plot_marker>* _marks{nullptr};
  std::size_t _ring_next{0};
};

#ifdef MM_UI_BODIES
MM_UI_INLINE void plot_frame::line(
    std::span<double const> xs,
    std::span<double const> ys,
    plot_series_style style) {
  _add(plot_kind::line, xs, ys, style);
}

MM_UI_INLINE void plot_frame::step(
    std::span<double const> xs,
    std::span<double const> ys,
    plot_series_style style) {
  _add(plot_kind::step, xs, ys, style);
}

MM_UI_INLINE void plot_frame::area(
    std::span<double const> xs,
    std::span<double const> ys,
    plot_series_style style) {
  _add(plot_kind::area, xs, ys, style);
}

MM_UI_INLINE void plot_frame::scatter(
    std::span<double const> xs,
    std::span<double const> ys,
    plot_series_style style) {
  _add(plot_kind::scatter, xs, ys, style);
}

MM_UI_INLINE void plot_frame::bars(
    std::span<double const> xs,
    std::span<double const> ys,
    plot_series_style style) {
  _add(plot_kind::bars, xs, ys, style);
}

MM_UI_INLINE void plot_frame::candles(
    std::span<double const> xs,
    std::span<double const> open,
    std::span<double const> high,
    std::span<double const> low,
    std::span<double const> close,
    plot_series_style style) {
  plot_series se{plot_kind::candles, xs, close, style};
  se.open = open;
  se.high = high;
  se.low = low;
  _out->push_back(se);
}

MM_UI_INLINE void plot_frame::heatmap(
    std::span<double const> cells,
    std::size_t cols,
    std::size_t rows,
    double x0,
    double x1,
    double y0,
    double y1,
    plot_series_style style) {
  plot_series se{plot_kind::heatmap, {}, {}, style};
  se.cells = cells;
  se.cols = cols;
  se.rows = rows;
  se.x0 = x0;
  se.x1 = x1;
  se.y0 = y0;
  se.y1 = y1;
  _out->push_back(se);
}

MM_UI_INLINE auto plot_frame::ring(
    std::string_view label,
    std::size_t capacity,
    plot_series_style style,
    plot_kind kind) -> plot_ring& {
  if (_ring_next == _rings->size()) {
    _rings->emplace_back(capacity);
  }
  auto& r = (*_rings)[_ring_next++];
  r.set_capacity(capacity);
  style.label = label;
  plot_series se{kind, {}, {}, style};
  se.ring = &r;
  _out->push_back(se);
  return r;
}

MM_UI_INLINE void plot_frame::point(double x, double y, plot_point_style style) { _marks->push_back({x, y, style}); }

MM_UI_INLINE void plot_frame::histogram(
    std::span<double const> values,
    int bins,
    plot_series_style style,
    std::optional<double> low,
    std::optional<double> high) {
  auto lo = std::numeric_limits<double>::infinity();
  auto hi = -std::numeric_limits<double>::infinity();
  for (auto const v : values) {
    if (std::isfinite(v)) {
      lo = std::min(lo, v);
      hi = std::max(hi, v);
    }
  }
  lo = low.value_or(lo);
  hi = high.value_or(hi);
  bins = std::clamp(bins, 1, 10000);
  auto& xs = _store->emplace_back();
  auto& ys = _store->emplace_back();
  if (!(lo < hi)) {
    return;
  }
  auto const width = (hi - lo) / static_cast<double>(bins);
  xs.resize(static_cast<std::size_t>(bins));
  ys.assign(static_cast<std::size_t>(bins), 0.0);
  for (auto b = 0; b < bins; ++b) {
    xs[static_cast<std::size_t>(b)] = lo + (static_cast<double>(b) + 0.5) * width;
  }
  for (auto const v : values) {
    if (std::isfinite(v) && v >= lo && v <= hi) {
      auto const b = std::min(static_cast<std::size_t>((v - lo) / width), static_cast<std::size_t>(bins - 1));
      ys[b] += 1.0;
    }
  }
  style.width = style.width;
  _add(plot_kind::bars, xs, ys, style);
}

MM_UI_INLINE void plot_frame::_add(
    plot_kind kind,
    std::span<double const> xs,
    std::span<double const> ys,
    plot_series_style const& style) {
  _out->push_back({kind, xs, ys, style});
}
#endif

enum class plot_link : std::uint8_t { x, y, both };
enum class plot_place : std::uint8_t { automatic, top_right, top_left, bottom_right, bottom_left, pointer, off };

struct plot_options {
  std::optional<plot_view> view{};  // fixed view: the data is not followed
  bool fit{true};
  bool grid{true};
  bool log_x{false};
  bool log_y{false};
  bool zoom{true};
  bool legend{true};
  int ticks{6};  // about this many per axis
  std::string_view title{};
  bool time_x{false};  // x is seconds since 1970 UTC: calendar ticks and labels (ignores log_x)
  std::string_view link{};  // plots of one window with the same name share a view (see link_axes)
  plot_link link_axes{plot_link::x};
  std::optional<double> window{};  // fit: the x range is this wide and ends at the newest x (a realtime plot)
  plot_place legend_at{plot_place::automatic};  // a corner, or the one with the least data under it
  plot_place readout_at{plot_place::pointer};  // at the pointer, in a corner, or off
  // The probe: the pointer snaps to the nearest sample or marked point within `probe_radius` units; a ring shows it
  // and the readout names its series and values.
  bool probe{true};
  float probe_radius{28.0F};
};


// A small line of values without axes (`ui.sparkline`) and a dial for one value (`ui.gauge`).
struct sparkline_options {
  std::optional<color> tint{};  // no value: the accent colour
  bool fill{true};              // a faint area under the line
  bool last_dot{true};          // a dot on the newest value
  float thickness{1.5F};
  std::optional<double> low{};   // the value at the bottom (no value: the lowest)
  std::optional<double> high{};  // and at the top
};
struct gauge_options {
  float size{72.0F};       // the node is a square of this size
  float thickness{8.0F};   // of the arc
  std::optional<color> tint{};  // of the value arc (no value: the accent colour)
  std::string_view label{};     // small text under the number
  bool show_value{true};        // the number in the middle
  int segments{48};             // of the whole arc
  double start_degrees{135.0};  // where the arc starts, clockwise from the right (135: bottom left)
  double sweep_degrees{270.0};  // and how far it goes
};

class context {
public:
  context();
  context(context const&) = delete;
  context& operator=(context const&) = delete;
  context(context&&) = delete;
  context& operator=(context&&) = delete;
  ~context();


public:
  ui::theme theme;

  class scope {
  public:
    scope(scope const&) = delete;
    scope& operator=(scope const&) = delete;
    scope& operator=(scope&&) = delete;
    scope(scope&& other) noexcept;
    ~scope();

  private:
    friend class context;
    explicit scope(context& owner) noexcept : _owner{&owner} {}
    context* _owner;
  };

  // Input -----------------------------------------------------------------

  // Events are handled in order at the start of the next frame.
  void push(event const& value, double time);

  // Frame ------------------------------------------------------------------

  // `time` is in seconds and must not go back. `size` is the window size in
  // logical units. `scale` is physical pixels per logical unit.
  template <typename callable>
  void frame(double time, vec2 size, float scale, callable&& declare) {
    frame(time, size, scale_from_float(scale), std::forward<callable>(declare));
  }

  // `scale` is exact. Give the compositor's scale here, not a ratio of window
  // sizes (see scale_factor).
  template <typename callable>
  void frame(double time, vec2 size, scale_factor scale, callable&& declare) {
    auto const timed = _debug.visible;
    auto const started = timed ? _debug_now() : 0.0;
    _begin(time, size, scale);
    _window_request.reset();
    _grip_declared = false;
    _drag_declared = false;
    auto const dry = _dry_next;
    if (dry) {
      _run(false, declare);
    }
    _dry_ran = dry;
    _delivered = false;
    _run(true, declare);
    auto settled = false;
    if (_delivered) {
      _results.clear();
      _edit_events.clear();
      _delivered = false;
      settled = true;
      _run(true, declare);
    }
    _passes = {dry, settled};
    _finish();
    if (timed) {
      _debug.stats.cpu_ms = (_debug_now() - started) * 1000.0;
    }
  }

  [[nodiscard]] draw_list const& draw_data() const noexcept { return _draw; }
  // True while an animation runs. The application must draw the next frame
  // at once. When false, it may wait for input.
  // A caret that blinks counts: only while a text field has the focus.
  [[nodiscard]] bool wants_redraw() const noexcept { return _moving || _text_retry || _anchor_retry; }
  // Seconds, from the time of the last frame, until the window must draw
  // again although nothing moves (the caret of a focused field toggles), or a
  // negative value when it can sleep until an event comes.
  [[nodiscard]] double redraw_after() const noexcept;
  // Asks for a frame `seconds` after this one although nothing moves (a plot that shows live samples).
  void redraw_in(double seconds) noexcept;
  // Where text fields copy to and paste from (Ctrl+C, Ctrl+X, Ctrl+V). Without
  // hooks the context keeps its own text, which only its fields share. A
  // hook that is empty (null) is skipped.
  void set_clipboard(std::function<std::string()> get, std::function<void(std::string_view)> set);
  // The fonts that text nodes use. Not owned; the library must outlive the
  // context, and is shared by the windows of a program (one atlas).
  void set_fonts(font_library* fonts) noexcept { _fonts = fonts; }
  [[nodiscard]] font_library* fonts() const noexcept { return _fonts; }
  // The images that image nodes use. Not owned; shared by the windows of a program.
  void set_images(image_atlas* images) noexcept { _images = images; }
  [[nodiscard]] image_atlas* images() const noexcept { return _images; }
  // True if the pointer is over UI or a widget holds it.
  [[nodiscard]] bool wants_pointer() const noexcept {
    return _over_ui || _active != 0U;
  }
  // True while the pointer is inside the window (any place of it, also over
  // no node); false after the pointer left and before it first moved.
  [[nodiscard]] bool pointer_inside() const noexcept { return _pointer_valid; }
  [[nodiscard]] bool had_misuse() const noexcept { return _misuse; }
  // Two nodes with the same id in the last frame: siblings with the same name
  // share their state (hover, animation, scroll offset). Checked in builds
  // without NDEBUG, or with MM_UI_CHECK_IDS defined; always false otherwise.
  [[nodiscard]] bool had_duplicate_ids() const noexcept { return _duplicate_ids; }
  // The id of the node that is on top at a point of the window (an
  // interactive node, or a floating one that blocks the pointer), or 0. In the
  // stacking of the last frame.
  [[nodiscard]] id_type hit_test_at(vec2 point) const noexcept { return _hit_test(point).id; }


  // The node the keyboard goes to (0: none), and what was typed in the frame,
  // in order, as text.
  [[nodiscard]] id_type focused_id() const noexcept { return _focus; }
  // False while the window does not have the keyboard focus of the system
  // (window_focus_changed). A context starts focused.
  [[nodiscard]] bool window_focused() const noexcept { return _window_focused; }
  // Whether the ring around the focused node is shown now.
  [[nodiscard]] bool focus_ring_visible() const noexcept { return _focus_visible && _window_focused; }
  // The focus scope that is active (see focus_scope_style): its node id, or 0.
  [[nodiscard]] id_type active_focus_scope() const noexcept { return _scope_active; }
  [[nodiscard]] std::u32string_view typed() const noexcept { return _typed; }

  // The shape of the pointer for the frame: the node that holds the pointer,
  // else the node under it, else an arrow.
  [[nodiscard]] cursor_shape cursor() const noexcept { return _cursor; }

  // The time of the frame, in seconds, as given to frame().
  [[nodiscard]] double time() const noexcept { return _time; }
  [[nodiscard]] vec2 viewport_size() const noexcept { return _size; }
  // The smallest window, in logical units, that shows every node with
  // `limits_window`. Zero if there is none.
  [[nodiscard]] vec2 min_viewport_size() const noexcept { return _min_viewport; }
  // The size of everything declared in the window, with no space around it
  // (the elements of the window that are not floating). A window that is one
  // element has this size.
  [[nodiscard]] vec2 content_size() const noexcept;
  [[nodiscard]] float viewport_scale() const noexcept { return _scale; }
  [[nodiscard]] scale_factor viewport_scale_exact() const noexcept { return _scale_q; }
  [[nodiscard]] vec2 pointer() const noexcept { return _pointer; }
  [[nodiscard]] vec2 wheel() const noexcept { return _wheel; }
  // False in a dry run. Do not change application state then.
  [[nodiscard]] bool live() const noexcept { return _live; }

  // Declaration -------------------------------------------------------------

  [[nodiscard]] scope row(node_options const& options);
  [[nodiscard]] scope column(node_options const& options);
  [[nodiscard]] scope stack(node_options const& options);
  // A node with columns and rows: give it `.grid = grid_style{...}`.
  [[nodiscard]] scope grid(node_options const& options);
  template <typename body>
  void grid(node_options const& options, body&& declare) {
    auto const inner = _scope(options, axis::stack);
    declare();
  }
  // The same with a body: no guard variable is needed.
  //   ui.column({.gap = 8}, [&] { ui.button("a"); ui.button("b"); });
  template <typename body>
  void row(node_options const& options, body&& declare) {
    auto const inner = _scope(options, axis::row);
    declare();
  }
  template <typename body>
  void column(node_options const& options, body&& declare) {
    auto const inner = _scope(options, axis::column);
    declare();
  }
  template <typename body>
  void stack(node_options const& options, body&& declare) {
    auto const inner = _scope(options, axis::stack);
    declare();
  }

  // A column with the look of a panel: theme fill, border and radius. Zero
  // padding and gap mean the theme values. The width and everything else are
  // the options.
  [[nodiscard]] scope panel(node_options options);
  template <typename body>
  void panel(node_options options, body&& declare) {
    auto const _style = _own_style(options);
    _panel_defaults(options);
    auto const inner = _scope(options, axis::column);
    declare();
  }

  // A popup: a floating glass panel (menu, dropdown, tooltip, context menu)
  // attached to a rectangle. It blocks the pointer and is a focus scope
  // (autofocus, restore), so Tab and the arrows stay inside. A press outside
  // it, or Escape (the innermost popup only), sets `open` to false. The press
  // is not taken away: it goes on to what is under it, and it also closes the
  // popup when it is on the anchor, so a button that toggles the popup must
  // not open it again in the same frame.
  // A popup that does not fit in the window becomes an OS window when the
  // host allows it (`set_popup_hook`) and `declare` takes `context&`: it then
  // runs in the context of that window. A body that does not take the context
  // stays in the window.
  template <typename body>
  void popup(std::string_view id, popup_options const& options, body&& declare) {
    _popup(id, options, declare, std::is_invocable_v<body&, context&>);
  }

  // A modal window in the window: a centred glass panel over a scrim that
  // blocks the pointer of the whole window. It is a focus scope (autofocus,
  // restore), so Tab and the arrows stay inside, and Escape closes the
  // innermost modal or popup. Its z is above panes and the popups of the page and below
  // tooltips; a popup or menu that the body opens is declared inside it, so it is above it. The last modal declared is
  // the active one. `declare` may take `context&` or nothing.
  template <typename body>
  void modal(std::string_view id, modal_options const& options, body&& declare) {
    _modal(id, options, declare);
  }

  // A small question: a modal with a message and two buttons. It returns `ok`
  // or `cancel` once, in the frame of the answer (Escape, the close button and
  // the scrim are `cancel`), and `pending` otherwise. The application sets
  // `*open` to true to ask the question.
  confirm_result confirm(std::string_view id, bool* open, std::string_view title, std::string_view message,
                         std::string_view ok_label = "OK", std::string_view cancel_label = "Cancel");

  // A region that shows part of its content and scrolls it up and down: the
  // wheel over it, or the bar at its right edge (it shows when the content is
  // bigger). Give it a size (`.height = px(...)` or grow()). The content is a
  // column that has the width of the region and the height of what is in it.
  // The offset is the data of the region (it is remembered by id): the wheel
  // moves it with a spring, and dragging the bar sets it at once.
  template <typename body>
  void scroll(std::string_view name, node_options options, body&& declare) {
    scroll(name, scroll_options{}, std::move(options), std::forward<body>(declare));
  }

  // The same with `scroll_options`: content wider than the region scrolls
  // sideways too (both ways at once is fine). A focusable region takes the
  // arrow keys (a step each, Shift: five), Home and End (Shift: sideways),
  // Page Up and Page Down (Shift: sideways). Nested regions hand the wheel to
  // the parent for each axis on its own; Shift + wheel moves sideways where a
  // region can, else up and down. A focused node inside is scrolled into view
  // on both axes.
  template <typename body>
  void scroll(std::string_view name, scroll_options scrolling, node_options options, body&& declare) {
    auto const extra = _scroll_extra{.content_width = _clean_width(scrolling.content_width),
                                     .owned = false,
                                     .measure_width = scrolling.horizontal};
    _scroll_region(name, std::move(options), nullptr, &extra,
                   [&](std::size_t, std::size_t) { declare(); }, [](float) {});
  }

  // A scroll region over `count` rows of the same height, written once for
  // every list: only the rows that show (plus `overscan` rows each side) are
  // declared, and the rest of the height is known, so the bar, the clamping
  // and the offset are exact for a million rows. It behaves like scroll()
  // (wheel with a spring, bar, page keys, scroll into view of a declared row).
  //   ui.list("items", {.height = px(300)}, items.size(), {.item_height = 28},
  //           [&](std::size_t i) { ui.label(items[i].name); });
  // `row(i)` runs in ui.push_id(i): ids and state follow the item, not the
  // place. A row is `item_height` high and as wide as the region. The rows to
  // declare come from the shown offset and the target of the last frame, so a
  // fast scroll shows no gap. Rows scrolling out leave no ghost and rows
  // scrolling in do not fade in. A row that is not declared cannot have the
  // focus (it is dropped when the row leaves).
  template <typename row_body>
  void list(std::string_view name, node_options options, std::size_t count, list_style style, row_body&& row) {
    auto const rows = _list_rows{count, std::max(1.0F, style.item_height), style.overscan};
    auto const extra = _scroll_extra{.content_width = style.horizontal ? _clean_width(style.content_width) : 0.0F,
                                     .owned = false,
                                     .measure_width = style.horizontal};
    _scroll_region(
      name, std::move(options), &rows, &extra,
      [&](std::size_t first, std::size_t last) {
        for (auto index = first; index < last; ++index) {
          auto const key = scoped_id(index);
          auto const frame = _scope({.width = grow(),
                                     .height = px(rows.height),
                                     .layout_motion = motion::none,
                                     .virtual_item = true},
                                    axis::column);
          row(index);
        }
      },
      [](float) {});
  }
  template <typename row_body>
  void list(std::string_view name, node_options options, std::size_t count, float item_height, row_body&& row) {
    list(name, std::move(options), count, list_style{.item_height = item_height}, std::forward<row_body>(row));
  }

  // A tree view over a tree that the application owns, virtualised: only the
  // rows in view are declared, so a million nodes cost what is expanded and
  // what shows. A node is a non-zero 64-bit key that the application chooses
  // and keeps stable (0 is the invisible root).
  //   count(parent_key) -> number of children       child(parent_key, index) -> key
  //   row(key, tree_row const&)   declares the content of a row (after the
  //                               indent and the +/- mark; the row is `item_height` high)
  // `selected` is the set of selected keys (the application owns it; it
  // is changed by clicks and keys). Expansion is kept here by key.
  // Keys: Up and Down, Page Up and Down, Home and End move the cursor (it
  // selects; Ctrl moves it alone; Shift extends a range with `select_mode::multi`);
  // Right expands or goes to the first child, Left collapses or goes to the
  // parent, Enter reports the node as activated, Space toggles it in the
  // selection, Ctrl+A selects all (multi), a letter goes to the next node
  // whose `label` starts with it. A click selects (Ctrl toggles, Shift extends);
  // a double click activates and expands. The row ids follow the key, so
  // state in a row stays with its node when the data changes. The cost of a frame
  // is the number of expanded nodes plus the rows in view.
  template <typename count_body, typename child_body, typename row_body>
  tree_result tree(std::string_view name, node_options options, tree_style const& style,
                   std::unordered_set<std::uint64_t>& selected, count_body&& count, child_body&& child,
                   row_body&& row) {
    auto const model = tree_model{count, child};
    auto const body = fn_ref<void(std::uint64_t, tree_row const&)>{row};
    return _tree(name, std::move(options), style, selected, model, body);
  }

  // Expands the nodes on the way of `path` (child indices from the top), at the
  // next frame of the tree `name`.
  void tree_expand(std::string_view name, std::vector<std::size_t> path);
  void tree_collapse_all(std::string_view name);
  [[nodiscard]] std::size_t tree_expanded_count(std::string_view name);
  // The rows that show in the tree `name` (as of the last frame).
  [[nodiscard]] std::size_t tree_rows(std::string_view name);
  // The key of the row with the keyboard cursor (0: none).
  [[nodiscard]] std::uint64_t tree_cursor(id_type id);
  [[nodiscard]] std::uint64_t tree_cursor(std::string_view name) { return tree_cursor(id_of(name)); }

  // A table over `row_count` rows of one height, virtualised like list(): a
  // header that stays at the top, columns that the user resizes (drag the
  // divider at the right end of a header; double click fits the widest content
  // that shows), a click on a header that cycles the sort, and a sideways scroll
  // when the columns are wider than the table (the wheel sideways, the bar at
  // the bottom, Left and Right on the focused table).
  //   columns       what the table has (keys are stable; the width the user chose
  //                 is kept by the key, inside min_width and max_width)
  //   sort          the sort state; a click on a sortable header sets it (asc,
  //                 desc, none) and `sort_changed` is true. The table does not sort:
  //                 the application orders its rows by it
  //   selected      the keys of the selected rows (`row_key(row)`)
  //   row_key(row)  a non-zero key that stays with the data when the rows are
  //                 sorted (row ids and state follow it)
  //   cell(row, column)  declares the content of a cell (a clipped box
  //                 `width` wide); `column` is the position in `columns`
  // Keys on the focused table are as for the tree (without Left and Right).
  template <typename key_body, typename cell_body>
  table_result table(std::string_view name, node_options options, std::span<table_column const> columns,
                     std::size_t row_count, table_style const& style, table_sort& sort,
                     std::unordered_set<std::uint64_t>& selected, key_body&& row_key, cell_body&& cell) {
    auto const keys = fn_ref<std::uint64_t(std::size_t)>{row_key};
    auto const body = fn_ref<void(std::size_t, std::size_t)>{cell};
    return _table(name, std::move(options), columns, row_count, style, sort, selected, keys, body);
  }
  // The same, the key of a row is its position plus one.
  template <typename cell_body>
  table_result table(std::string_view name, node_options options, std::span<table_column const> columns,
                     std::size_t row_count, table_style const& style, table_sort& sort,
                     std::unordered_set<std::uint64_t>& selected, cell_body&& cell) {
    auto const by_position = [](std::size_t row) { return static_cast<std::uint64_t>(row) + 1U; };
    return table(name, std::move(options), columns, row_count, style, sort, selected, by_position, cell);
  }
  // The width that the user gave a column of the table `name`, or 0.
  [[nodiscard]] float table_width(std::string_view name, std::uint64_t column);
  void table_set_width(std::string_view name, std::uint64_t column, float width);
  [[nodiscard]] std::uint64_t table_cursor(id_type id);
  [[nodiscard]] std::uint64_t table_cursor(std::string_view name) { return table_cursor(id_of(name)); }

  // A node without children.
  void box(node_options const& options);

  // A window, declared like a widget. It exists as long as it is declared.
  //   ui.window("tools", {.at = {320, 24}}, [&] { ui.slider(...); });
  // Inside a window this is a pane: a panel with a bar to drag it, kept inside
  // the surface, its position remembered. With `placement::native` it is an
  // OS window of its own and the body gets that window's context.
  //
  // A dock panel whose body takes the context can be docked in another window
  // of the program (see `shared_state`). The program passes a body that works
  // in any window: the registry keeps a copy of it, so what the body refers to
  // (captured by reference) must live as long as the windows that may show the
  // panel. A body that does not take the context stays in its window.
  template <typename body>
  void window(std::string_view id, window_options const& options, body&& declare) {
    using stored = std::decay_t<body>;
    if constexpr (std::is_invocable_v<stored&, context&> && std::is_copy_constructible_v<stored>) {
      if (_shared != nullptr && options.dock && _dock_current != nullptr && options.placement != ui::placement::native) {
        auto& entry = _lend(id, options, declare);
        if (entry.host != nullptr && entry.host != this) {
          if (entry.host->_frame <= entry.hosted_frame + 1U) {
            return;  // lent: another window has it (the null element of the owner)
          }
          entry.host = nullptr;  // that window stopped declaring it: back here
        }
        auto const panel = id_of(id);
        auto hooked = [&declare, panel](context& target) {
          auto const panel_scope = target._enter_panel(panel);
          _call(declare, target);
        };
        _window(id, options, hooked);
        return;
      }
    }
    _window(id, options, declare);
  }

  template <typename body>
  void _window(std::string_view id, window_options const& options, body&& declare) {
    if (options.placement == ui::placement::native && _native_window) {
      _native_window(id, options, [&declare](context& other) { _call(declare, other); });
      return;
    }
    // A pane whose body takes the context can be dragged out of the window:
    // then it is a window of its own. A body that does not take it uses the
    // context it captured, so it cannot move to another window.
    constexpr auto tearable = std::is_invocable_v<body&, context&>;
    auto& pane = _panes[id_of(id)];
    if (options.dock && _dock_current != nullptr && !pane.torn) {
      _dock_panel(id, options, declare, tearable);
      return;
    }
    if (pane.torn) {
      if (tearable && _native_window) {
        window_options torn = options;
        torn.placement = ui::placement::native;
        torn.fit = true;
        torn.floating = true;
        // The card opens as big as the pane was, and keeps what the user
        // sets, so the pane has that size when it is docked again. The
        // window is never smaller than its content (its minimum size).
        torn.size = _pane_size(pane, options, id_of(id));
        torn.resizable = options.resizable.value_or(true);
        if (torn.resizable.value()) {
          torn.grip = grip_style{};
        }
        torn.open = &pane.torn;  // closing the window docks the pane again
        if (options.dock && _dock_current != nullptr) {
          pane.home = _dock_current->id;
        }
        torn.from = pane.position;
        torn.placed = true;
        auto const pane_id = id_of(id);
        if (!pane.was_torn) {
          // The first frame as a window: the focus inside the pane goes with it.
          pane.was_torn = true;
          pane.returned = 0;
          pane.carry = _focus_in(pane_id) ? _focus : 0U;
          pane.carry_ring = _focus_visible;
          pane.carry_pending = pane.carry != 0U;
        }
        _native_window(id, torn, [this, &declare, &pane, pane_id, card_resizable = torn.resizable.value()](context& other) {
          if (pane.carry_pending) {
            // The ids inside the card are the ids of the pane (see below), so
            // the focus, and the caret of a text field, can be handed over.
            pane.carry_pending = false;
            other._focus = pane.carry;
            other._focus_visible = pane.carry_ring;
            if (auto const found = _texts.find(pane.carry); found != _texts.end()) {
              other._texts[pane.carry] = found->second;
            }
          }
          pane.returned = other._window_focused && other._focus != 0U ? other._focus : 0U;
          pane.returned_ring = other._focus_visible;
          other.theme = _t();
          other.theme.background.a = 0.0F;
          if (card_resizable && other._size.x > 0.0F && other._size.y > 0.0F) {
            pane.size = other._size;
          }
          other.panel({.width = grow(), .height = grow()}, [&] {
            // The same bar as in the pane. Double-click docks the pane again
            // (the window cannot be dragged back: a program cannot move its
            // windows everywhere, and it does not see the pointer outside).
            auto const bar = other.button("bar", {.width = grow(), .height = px(14.0F),
                                                  .fill = other.theme.border, .radius = 5.0F,
                                                  .keeps_focus = true});
            other._host_window_drag("bar");
            if (bar.clicked && bar.clicks >= 2) {
              pane.torn = false;
            }
            // A card cannot move itself, so a drag of its bar becomes a drag
            // of the window system (the host starts it, see `take_card_drag`):
            // the windows under the pointer then see where the card goes.
            if (bar.pressed) {
              pane.dnd_sent = false;
            }
            constexpr auto start_distance = 6.0F;
            if (bar.held && !pane.dnd_sent && pane.home != 0U &&
                bar.drag.x * bar.drag.x + bar.drag.y * bar.drag.y > start_distance * start_distance) {
              pane.dnd_sent = true;
              other._card_drag = pane_id;
            }
            // The nodes of the body get the ids they have in the pane.
            other._push_key(pane_id);
            _call(declare, other);
            other.pop_id();
            if (pane.returned != 0U) {
              if (auto const found = other._texts.find(pane.returned); found != other._texts.end()) {
                _text_return = {pane.returned, found->second};
              }
            }
          });
        });
        return;
      }
      pane.torn = false;
    }
    if (pane.was_torn) {
      // Docked again: the focus of the window comes back with the pane.
      pane.was_torn = false;
      pane.carry_pending = false;
      if (pane.returned != 0U) {
        _focus = pane.returned;
        _focus_visible = pane.returned_ring;
        if (_text_return && _text_return->first == pane.returned) {
          _texts[pane.returned] = _text_return->second;
        }
        pane.returned = 0;
      }
      _text_return.reset();
    }
    _pane(id, options, [&] { _call(declare, *this); }, tearable, nullptr);
  }

  // A body that works on a state that the program shares: `body(context&, state&)`.
  // The state is kept with the body, so it lives as long as the panel is shown
  // anywhere. Same as a body that captures the `shared_ptr`.
  //   ui.window("tools", {.dock = dock_style{.title = "Tools"}}, tools_state,
  //             [](context& ui, tools& state) { ui.slider("size", state.size); });
  template <typename state_type, typename function>
  void window(std::string_view id, window_options const& options, std::shared_ptr<state_type> data, function body) {
    window(id, options, [data = std::move(data), body = std::move(body)](context& target) mutable {
      if (data) {
        body(target, *data);
      }
    });
  }

  // The registry entry of a panel declared here, with a fresh copy of the body.
  template <typename body>
  shared_state::lent_panel& _lend(std::string_view id, window_options const& options, body& declare) {
    using stored = std::decay_t<body>;
    static constexpr char tag = 0;
    auto& entry = _shared->_panels[id_of(id)];
    entry.outer = _panel_now;
    auto refresh = true;
    if constexpr (std::is_trivially_copyable_v<stored>) {
      // A body that only refers to things (captures by reference) is the same bytes each frame.
      auto const* const raw = reinterpret_cast<unsigned char const*>(std::addressof(declare));
      if (entry.type == &tag && entry.bytes.size() == sizeof(stored) && std::equal(entry.bytes.begin(), entry.bytes.end(), raw)) {
        refresh = false;
      } else {
        entry.bytes.assign(raw, raw + sizeof(stored));
      }
    } else {
      entry.bytes.clear();
    }
    if (refresh || entry.type != &tag) {
      entry.type = &tag;
      entry.body = [copy = stored(declare)](context& target) mutable { copy(target); };
    }
    if (entry.name != id) {
      entry.name = std::string{id};
      entry.options = options;
      entry.options.dock->start_docked = false;
      auto const& style = *options.dock;
      entry.title = !style.title.empty() ? std::string{style.title}
                    : !options.title.empty() ? options.title : std::string{id};
    }
    return entry;
  }

  // Docking -------------------------------------------------------------------

  // An area for docked panels. Declare the panels in the body:
  //   ui.dock_space("main", {}, [&] {
  //     ui.window("tools", {.dock = dock_style{.title = "Tools", .start_docked = true}}, [&] { ... });
  //   });
  // A panel is docked by dropping its pane bar on the space (the middle of a
  // group makes a tab, an edge splits it; a preview moves to the target with a
  // spring), and undocked by dragging its tab out. Dividers resize, a tab with
  // `dock_style::open` has a close button. A panel in the tree that is not
  // declared in a frame is dropped from it. The tree is the data of the space:
  // `save_dock` and `load_dock` keep it between runs, `dock_tree` gives it.
  template <typename body>
  void dock_space(std::string_view name, dock_options const& options, body&& declare) {
    auto const id = id_of(name);
    auto& space = _docks[id];
    space.id = id;
    if (_panel_now != 0U) {
      space.owner_panel = _panel_now;
    }
    auto const* known = _target_rect(id);
    space.ready = known != nullptr;
    space.area = space.ready ? *known : rect{0.0F, 0.0F, _size.x, _size.y};
    auto const& look = _dock_look();
    space.tab_height = options.tab_height > 0.0F ? options.tab_height
                       : look.tab_height > 0.0F   ? look.tab_height
                                                  : _t().control_height;
    space.declared.clear();
    space.drop = {};
    space.drop_set = options.drop;
    space.outer_set = options.outer;
    space.maximize_set = options.maximize;
    space.overflow_menu_set = options.overflow_menu;
    space.floating_set = options.floating;
    space.overflowing.clear();
    space.hidden.clear();
    space.hovering = false;
    if (!options.maximize) {
      space.maximized = 0U;
    }
    if (space.ready) {
      space.tree.layout(space.area, {options.divider, options.min_size}, space.layout);
      _dock_maximize(space);
    } else {
      space.layout.clear();
    }
    auto const outer = _scope({.id = name, .width = options.width, .height = options.height, .fill = options.fill},
                              axis::stack);
    auto* const previous = std::exchange(_dock_current, &space);
    if (space.ready) {
      _dock_groups(space);
    }
    declare();
    _host_lent(space);
    if (_live && _foreign.pane != 0U && space.ready && _foreign_accepts(space)) {
      _dock_hover(space);
    }
    if (space.ready) {
      _dock_tabs(space);
      _dock_dividers(space);
      _dock_preview(space);
    }
    _dock_current = previous;
    if (_live) {
      if (!space.hovering) {
        space.pending = {};
        space.armed = {};
      }
      space.seen_live = true;
      space.tree.retain([&space](dock::panel_id panel) { return space.has(panel); });
    }
  }

  // The tree of a space as text (see ui_dock.hpp), and back. `load_dock`
  // returns false, and changes nothing, for text that cannot be used. Panels
  // that the space did not declare in its last frame are left out (before the
  // first frame every panel is kept, and the first frame drops the missing ones).
  [[nodiscard]] std::string save_dock(std::string_view space) const;
  bool load_dock(std::string_view space, std::string_view text);
  // The positions, sizes and stacking of the panes as text (`mm-panes 1`, see
  // layout_save.hpp), and back. A pane that is docked, or never placed, is not
  // in it; the torn flag is not saved (a card is a window of the session).
  // `load_panes` returns false, and changes nothing, for text that cannot be
  // used. A pane that the program declares later takes its loaded place.
  [[nodiscard]] std::string save_panes() const;
  bool load_panes(std::string_view text);
  // Every dock tree and the panes in one text (`mm-layout 1`).
  [[nodiscard]] std::string save_layout() const;
  bool load_layout(std::string_view text);
  // The tree of a space (null: no such space yet), for tools and tests. A
  // panel is the id of its window: `id_of("tools")`.
  [[nodiscard]] dock::tree* dock_tree(std::string_view space);
  // The tabs that the bars of a space do not show in the last frame (they are
  // in the overflow menu; only panels that are in the tree), and whether that menu is open. For tools and tests.
  [[nodiscard]] std::vector<dock::panel_id> dock_hidden_tabs(std::string_view space) const;
  [[nodiscard]] bool dock_overflow_open(std::string_view space) const;
  // Where the last frame put the groups of a space, and what the drag shows.
  [[nodiscard]] dock::layout_result const* dock_layout(std::string_view space) const;

  // The fold of a pane with `window_options::collapsible`. A pane that is not
  // collapsible is never collapsed (the next frame puts it right).
  [[nodiscard]] bool pane_collapsed(std::string_view pane) const;
  void set_pane_collapsed(std::string_view pane, bool collapsed);

  // Set by the host: opens, or draws, a native window of this id.
  using native_window_hook = std::function<void(
    std::string_view, window_options const&, std::function<void(context&)>)>;



  // A dark layer over the whole window, above everything, that takes no pointer
  // (the host declares it after the body: a card whose picture is being dragged).
  // The corners follow the radius of the panel.
  void dim_overlay(float strength);

  // The view that a plot shows now (axis units: log10 on a log axis), for tools and tests.
  [[nodiscard]] std::optional<plot_view> plot_view_of(id_type id) const;
  [[nodiscard]] std::optional<plot_view> plot_view_of(std::string_view name) const { return plot_view_of(id_of(name)); }

  // What the probe of a plot holds now: the snapped point in data units and its series number
  // (the marked points come after the series), for tools and tests.
  [[nodiscard]] std::optional<plot_probe> plot_probe_of(id_type id) const;
  [[nodiscard]] std::optional<plot_probe> plot_probe_of(std::string_view name) const { return plot_probe_of(id_of(name)); }

  // Returns true while the pointer is over the plot and it is not disabled.
  template <typename body>
  bool plot(std::string_view name, plot_options const& options, body&& declare) {
    return plot(name, options, node_options{}, std::forward<body>(declare));
  }
  template <typename body>
  bool plot(std::string_view name, plot_options const& options, node_options box_options, body&& declare) {
    auto const id = id_of(name);
    auto& state = _plots[id];
    state.used = _frame;
    state.series.clear();
    state.store.clear();
    state.marks.clear();
    plot_frame frame;
    frame._marks = &state.marks;
    frame._out = &state.series;
    frame._store = &state.store;
    frame._rings = &state.rings;
    declare(frame);
    while (state.rings.size() > frame._ring_next) {
      state.rings.pop_back();
    }
    for (auto& se : state.series) {
      if (se.ring != nullptr) {
        se.xs = se.ring->xs();
        se.ys = se.ring->ys();
      }
    }
    return _plot_node(name, id, state, options, std::move(box_options));
  }

  // A line of `values` (evenly spaced) in a small node, 96 x 24 unless given a size. The span must stay valid until `frame()` returns.
  void sparkline(std::span<double const> values, sparkline_options const& options = {}, node_options box_options = {});

  // A dial: an arc that shows where `value` lies between `low` and `high`, the number in the middle.
  void gauge(double value, double low, double high, gauge_options const& options = {}, node_options box_options = {});

  // Everything declared in the body is disabled while `off` is true: not
  // interactive, not focusable, drawn dimmed (theme.disabled_alpha). A value
  // that the body shows is not changed by the user then. Nests.
  template <typename body>
  void disabled(bool off, body&& declare) {
    _disabled_depth += off ? 1U : 0U;
    declare();
    _disabled_depth -= off ? 1U : 0U;
  }

  // Everything declared in the body reads `overrides` instead of the theme
  // (see MM_UI_STYLE_FIELDS). Nests; an inner value wins. The same as setting
  // the fields on a container, but with no node.
  //   ui.style({.accent = red}, [&] { ui.slider("r", r, 0, 1); });
  template <typename body>
  void style(style_overrides const& overrides, body&& declare) {
    if (!_has_style(overrides)) {
      declare();
      return;
    }
    _push_style(overrides);
    auto const guard = _style_guard{this};
    declare();
  }

  // Asks the application to close the window of this context.
  void close_window() noexcept { _close_requested = true; }
  [[nodiscard]] bool close_requested() const noexcept { return _close_requested; }
  void clear_close_request() noexcept { _close_requested = false; }

  [[nodiscard]] id_type id_of(std::string_view name) const noexcept;

  // Ids for loops. Between push_id and pop_id, names and positions are
  // relative to the key, so the nodes of an item keep their id (and their
  // animation) when the items move, and two items never collide:
  //   for (auto& item : items) { auto id = ui.scoped_id(item.key); ui.button("x"); }
  // An integer key allocates nothing. Keys are mixed into the id of the
  // current parent, in an order that matters. Keep the calls balanced
  // inside one node.
  template <std::integral key_type>
  void push_id(key_type key) {
    _push_key(_mix(_seed(), static_cast<std::uint64_t>(key)));
  }
  void push_id(std::string_view key);
  void pop_id();

  class id_guard {
  public:
    id_guard(id_guard const&) = delete;
    id_guard& operator=(id_guard const&) = delete;
    id_guard& operator=(id_guard&&) = delete;
    id_guard(id_guard&& other) noexcept;
    ~id_guard();

  private:
    friend class context;
    explicit id_guard(context& owner) noexcept : _owner{&owner} {}
    context* _owner;
  };

  template <typename key_type>
  [[nodiscard]] id_guard scoped_id(key_type key) {
    push_id(key);
    return id_guard{*this};
  }

  // The id the next node without a name gets (for presented_of and tests).
  [[nodiscard]] id_type next_id() const noexcept;

  // The solved rectangle (layout target, not the animated one) of a node.
  // Using it makes the context run a dry pass in the next frames.
  [[nodiscard]] rect rect_of(id_type id);
  [[nodiscard]] rect rect_of(std::string_view name) { return rect_of(id_of(name)); }

  // The animated rectangle of a node, as drawn in the last frame.
  [[nodiscard]] rect presented_of(std::string_view name) const {
    return _presented(id_of(name));
  }
  // The same by id. Ids of nested nodes: hash_id(name, id of the parent).
  [[nodiscard]] rect presented_of(id_type id) const { return _presented(id); }

  // Widgets -------------------------------------------------------------------




  // A line (or lines) of text.
  void label(std::string_view content, node_options options = {});

  // What the node `name` got in this frame (call it before the node is
  // declared, like the widgets do): a right click on an area, for example.
  [[nodiscard]] interaction interaction_of(std::string_view name) { return _interaction(id_of(name)); }
  [[nodiscard]] interaction interaction_of(id_type id) { return _interaction(id); }

  interaction button(std::string_view name, node_options options = {});

  // Returns true in the frame where the value changes.
  bool checkbox(std::string_view name, bool& value, node_options options = {});

  // A divider that changes a size by dragging: between two things in a row
  // (`axis::row`: a bar, `size` is the width of the one on the left) or in a
  // column (`axis::column`: a bar, `size` is the height of the one above).
  // The size is yours: give it to the first thing, and the rest follows.
  // Returns true in the frame where the size changes.
  bool splitter(std::string_view name, float& size, axis direction, float low, float high,
                node_options options = {});

  // `pill`: the divider is an invisible strip (the whole length takes the pointer) with a
  // small pill in the middle that fades in while the pointer is on the strip or holds it.
  bool _splitter(std::string_view name, float& size, axis direction, float low, float high,
                 node_options options, bool pill);

  // Handle and fill of a slider track (a stack). The handle centre runs over
  // the whole track, from 0 to W. Its width is
  // clamp(2 * min(c, W - c), thin, handle_width), and it is moved to stay
  // inside [0, W]: at an end it is a line of `thin` flush with the end. All of
  // it is made from percent sizes with a floor (min) and a cap (max) and
  // from grow, so the pinned solver gets it exactly in the animated width of
  // the track. t is the share (0..1); a handle with t <= 0.5 hangs on the
  // left end, one with t > 0.5 on the right end.
  // The width of a handle at the end of the track: theme.handle_thin, and
  // theme.handle_peek (by a spring) while the pointer is on the control.
  [[nodiscard]] float _thin_now(id_type id, bool active);

  // A box of the track layers: `main` along the track, the rest of the cross
  // axis (all pinned).
  [[nodiscard]] static node_options _bar(bool vertical, std::string_view name, sizing main);

  template <typename body>
  void _line(bool vertical, node_options const& options, body&& declare) {
    if (vertical) {
      column(options, std::forward<body>(declare));
    } else {
      row(options, std::forward<body>(declare));
    }
  }

  // `t` is the share from the start of the main axis (for a vertical track:
  // from the top).
  void _handle_layer(std::string_view row_name, std::string_view box_name, std::string_view part_name,
                     float t, float radius, node_options part_options, float thin_now, bool vertical = false);

  // The fill from the centre of the handle at t_low to the centre of the
  // handle at t_high (t_low <= t_high), under the handles. The centre of a
  // handle at the start end is max(c, thin / 2) from it, at the far end
  // max(W - c, thin / 2). `from_start` begins the fill at the start end,
  // `to_end` runs it to the far end (a vertical slider fills from the bottom).
  void _handle_fill_layer(float t_low, float t_high, bool from_start, float radius, float thin_now,
                          bool vertical = false, bool to_end = false);

  // Returns true in the frame where the value changes. A vertical slider
  // (`axis::column`) has `low` at the bottom: Up raises the value,
  // the track is as high as the width of a horizontal one is wide.
  bool slider(std::string_view name, float& value, float low, float high, node_options options = {});
  bool slider(std::string_view name, float& value, float low, float high, axis direction,
              node_options options = {});
  // `kind.value_label` prints the value over the track (see `value_label_style`).
  bool slider(std::string_view name, float& value, float low, float high, slider_options const& kind,
              node_options options = {});
  bool slider(std::string_view name, float& value, float low, float high, axis direction,
              slider_options const& kind, node_options options = {});

  // The number on a slider: a layer over the handle, drawn in two colours
  // (the range [lo, hi] of the track is under the fill, `lo_open` and
  // `hi_open` mean the fill reaches the end of the track).
  void _value_label(value_label_style const& style, std::initializer_list<float> values, float lo, float hi, bool lo_open,
                    bool hi_open, float thin, bool vertical);

  // A line of editable text. Returns true in the frame where the value
  // changes. Typing, Backspace and Delete (by code point, also by word with
  // Ctrl), the arrows, Home and End (Shift selects, Ctrl moves by word),
  // Ctrl+A, Ctrl+C/X/V (see set_clipboard), Ctrl+Z and Ctrl+Y or
  // Ctrl+Shift+Z, the pointer (a click places the caret, a drag and a double
  // click select) and Enter. Offsets are bytes of the UTF-8 value; the value
  // may hold bad UTF-8 and is never split inside a valid sequence. The text
  // is cut at the field and scrolls to keep the caret in view. Set
  // `options.placeholder` for the text of an empty field. IME preedit is not
  // supported.
  bool text_field(std::string_view name, std::string& value, text_rules const& rules, node_options options = {});
  bool text_field(std::string_view name, std::string& value, node_options options = {});

  // A text field with a clear button (shown while there is text) and the
  // placeholder "Search" unless you set one.
  interaction search_field(std::string_view name, std::string& value, text_rules rules, node_options options = {});
  interaction search_field(std::string_view name, std::string& value, node_options options = {});

  // A text field that shows `rules.mask` for each cluster and never gives
  // its text to the clipboard.
  interaction password_field(std::string_view name, std::string& value, text_rules rules, node_options options = {});
  interaction password_field(std::string_view name, std::string& value, node_options options = {});

  // The selection of a text field, in bytes of its value: `caret` is where
  // typing goes, `anchor` the other end (the same: nothing is selected). Read
  // it after the field was declared; `select_text` sets it (clamped to the
  // value at the next frame).
  struct text_selection {
    std::size_t anchor{0};
    std::size_t caret{0};
  };
  [[nodiscard]] text_selection text_selection_of(id_type id) const;
  [[nodiscard]] text_selection text_selection_of(std::string_view name) const { return text_selection_of(id_of(name)); }
  void select_text(std::string_view name, std::size_t anchor, std::size_t caret);
  void select_text(id_type id, std::size_t anchor, std::size_t caret);

  // The same with the whole result: `changed`, `submitted` (Enter), `focused`.
  interaction text_edit(std::string_view name, std::string& value, node_options options = {});
  interaction text_edit(std::string_view name, std::string& value, text_rules const& rules,
                        node_options options);

  // Several lines of editable text, with the same editing as `text_field`
  // (the same code: cluster movement, words, undo, clipboard, mouse) and:
  // Enter inserts a line break (Ctrl+Enter is `submitted`), Up and Down move
  // by visual line and keep the column, Home and End go to the start and end
  // of the visual line (Ctrl: of the text), Page Up and Page Down move by a
  // view, a pointer press and drag select across lines, a double click
  // selects a word and a triple click a line. The area scrolls up and down
  // (wheel and bar of a scroll region) and keeps the caret in view. With
  // `wrap` (default) lines break at the width of the area; without it the
  // text scrolls sideways. Copy keeps the line breaks; paste turns CR LF and
  // CR into one line break and drops other control characters. A text input
  // method shows its composition at the caret (underlined) and gets the
  // caret rectangle through `text_input_area()`. Only the lines that show are
  // declared, so a long text costs the layout of the text and the lines in
  // view. Returns true in the frame where the value changes.
  bool text_area(std::string_view name, std::string& value, text_area_options const& area = {},
                 node_options options = {});

  // The same with the whole result: `changed`, `submitted` (Ctrl+Enter),
  // `focused`.
  interaction text_area_edit(std::string_view name, std::string& value, text_area_options const& area = {},
                             node_options options = {});


  // Basic controls ---------------------------------------------------------------
  //
  // All of them follow the rules of the widgets above: a result in the frame of
  // the cause (a settle pass shows it), focusable nodes with the keys they use,
  // parts that are `pinned`, and values that move are springs that the widget
  // owns (`theme.motion_scale = 0` snaps them). A value that is not valid (NaN,
  // out of range) is put right in the frame it is seen.

  // One radio button: `selected` becomes `index` on a click, Enter or Space.
  // Each one is a tab stop. For a set of them use radio_group. Returns true in
  // the frame where the value changes.
  bool radio(std::string_view name, int& selected, int index, std::string_view label,
             node_options options = {});

  // A set of radio buttons, one for each label, in a column or a row. It is
  // one tab stop: the selected button (the first, when none is selected). The
  // four arrow keys (Right and Down: next, Left and Up: previous, in a column
  // and in a row) select the previous or next one and move the focus to it, around at
  // the ends; Home and End select the first and the last. `selected` outside
  // the range means none. Returns true in the frame where it changes.
  bool radio_group(std::string_view name, int& selected, std::span<std::string_view const> labels,
                   node_options options = {});
  bool radio_group(std::string_view name, int& selected, std::span<std::string_view const> labels, axis direction,
                   node_options options = {});
  bool radio_group(std::string_view name, int& selected, std::initializer_list<std::string_view> labels,
                   node_options options = {});
  bool radio_group(std::string_view name, int& selected, std::initializer_list<std::string_view> labels,
                   axis direction, node_options options = {});

  // An on-off switch. The knob moves with a spring (owned by the switch; the
  // parts are pinned to it). Returns true in the frame where the value changes.
  bool toggle(std::string_view name, bool& value, node_options options = {});

  // A bar that shows a share, `value` from 0 to 1 (NaN is 0). The fill follows
  // changes of the value with a spring.
  void progress(std::string_view name, float value, node_options options = {});

  // A bar for work of unknown length: a piece runs along it, by the time of
  // the frame. The context asks for a frame every 1/60 s (`redraw_after`)
  // while it is declared; with `theme.motion_scale = 0` the piece stays in the
  // middle and nothing asks for frames.
  void progress_busy(std::string_view name, progress_style style = {}, node_options options = {});

  // A thin line: a rule across a column (horizontal) or between the items of
  // a row (vertical).
  void separator(axis direction = axis::row, node_options options = {});

  // A small label on a pill (a count, a state). `options.fill` is the colour
  // (the accent without one); `options.text` replaces the text style.
  void badge(std::string_view content, node_options options = {});

  // A pill with a label that can be clicked, and, with `closable`, closed (the
  // close button, or Backspace or Delete while it is focused). `closed` is a
  // request: the application stops declaring the chip.
  chip_result chip(std::string_view name, std::string_view label, chip_options style = {},
                   node_options options = {});

  // A number in a text field. Typing changes the value while the text is a
  // number (it is cut to the range at once; the text is written again when
  // the field loses the focus or Enter is pressed). Up and Down (and the wheel
  // over the focused field) step by `step` (Shift 5 times), Page Up and Page
  // Down by 10 steps. The result is that of text_edit, with `changed` true in
  // the frame where the value changes.
  interaction number_input(std::string_view name, double& value, number_options const& numbers = {},
                           node_options options = {});

  // A number that is changed by dragging it sideways (a click or Enter makes
  // it a text field for typing; Enter or losing the focus makes it a number
  // again). Left and Right step it, Page Up and Page Down 10 steps. `changed`
  // of the result is true in the frame where the value changes.
  interaction drag_value(std::string_view name, double& value, number_options const& numbers = {},
                         node_options options = {});

  // A value with a button on each side: `-` and `+` change it by `step` (and
  // again and again while a button is held, after 0.4 s), within the range.
  // Returns true in the frame where the value changes.
  bool stepper(std::string_view name, double& value, number_options const& numbers = {}, node_options options = {});

  // A slider with two handles. The handles do not cross (the low one stays at
  // or below the high one). Each handle is a tab stop with the keys of a
  // slider; a press on the track moves the nearer handle. Returns true in
  // the frame where a value changes. A bound that is not finite is taken as
  // 0 (`low`) and `low` (`high`); `high` below `low` is `low`.
  bool range_slider(std::string_view name, float& low_value, float& high_value, float low, float high,
                    node_options options = {});
  bool range_slider(std::string_view name, float& low_value, float& high_value, float low, float high,
                    axis direction, node_options options = {});
  bool range_slider(std::string_view name, float& low_value, float& high_value, float low, float high,
                    slider_options const& kind, node_options options = {});
  bool range_slider(std::string_view name, float& low_value, float& high_value, float low, float high,
                    axis direction, slider_options const& kind, node_options options = {});

  // A section with a header that opens and closes (a click, Enter or Space;
  // Right opens and Left closes while the header is focused). The body is
  // declared while it is open and while it moves; its height follows a spring
  // and it is clipped. Returns true in the frame where `open` changes.
  template <typename body>
  bool accordion(std::string_view name, bool& open, std::string_view title, node_options options, body&& declare) {
    auto const _style = _own_style(options);
    options.id = name;
    if (options.width.kind == size_kind::fit && !(options.content.x > 0.0F)) {
      options.width = grow();
    }
    auto const id = id_of(name);
    auto const result = _interaction(hash_id("header", id), _off(options));
    auto changed = false;
    if (_live) {
      auto next = open;
      if (result.clicked) {
        next = !open;
      } else if (result.step > 0) {
        next = true;
      } else if (result.step < 0) {
        next = false;
      }
      if (next != open) {
        open = next;
        changed = true;
      }
    }
    auto const t = std::clamp(_control_spring(id, open ? 1.0F : 0.0F), 0.0F, 1.0F);
    auto& state = _control_of(id);
    auto const outer = _scope(options, axis::column);
    {
      node_options h;
      h.id = "header";
      h.width = grow();
      h.height = px(_t().control_height);
      h.padding = edges{_t().spacing, 0.0F};
      h.gap = _t().spacing;
      h.align_items = alignment::center;
      h.fill = with_alpha_scaled(_t().widget, 0.0F);
      h.fill_hot = with_alpha_scaled(_t().widget, 0.6F);
      h.fill_active = with_alpha_scaled(_t().widget, 0.9F);
      h.radius = _t().radius;
      h.interactive = true;
      h.focusable = true;
      h.uses_keys = key_use::horizontal;
      h.cursor = cursor_shape::hand;
      auto const header = _scope(h, axis::row);
      {
        auto const icon = _scope({.id = "icon",
                                  .width = px(12.0F),
                                  .height = px(12.0F),
                                  .justify = alignment::center,
                                  .align_items = alignment::center,
                                  .layout_motion = motion::pinned},
                                 axis::stack);
        box({.id = "bar", .width = px(10.0F), .height = px(2.0F), .fill = _t().text, .layout_motion = motion::pinned});
        box({.id = "post",
             .width = px(2.0F),
             .height = px(10.0F * (1.0F - t)),
             .fill = _t().text,
             .layout_motion = motion::pinned});
      }
      if (!title.empty()) {
        box({.id = "title",
             .layout_motion = motion::pinned,
             .text = text_style{.content = title, .align = alignment::start}});
      }
    }
    if (open || t > 0.0F) {
      auto const frame_id = hash_id("frame", id);
      if (auto const* known = _target_rect(hash_id("content", frame_id))) {
        state.measured = known->h;
      }
      auto const resting = t >= 1.0F;
      auto const frame = _scope({.id = "frame",
                                 .width = grow(),
                                 .height = resting ? fit() : px(state.measured * t),
                                 .clip = true,
                                 .layout_motion = motion::none},
                                axis::column);
      auto const content = _scope({.id = "content",
                                   .width = grow(),
                                   .height = fit(),
                                   .padding = _t().spacing,
                                   .gap = _t().spacing * 0.5F},
                                  axis::column);
      declare();
    }
    return changed;
  }

  // A bar of tabs. One tab is active (`active`, a position in `labels`); the
  // bar is one tab stop, the active tab. The four arrows (Right and Down: next,
  // Left and Up: previous; Home, End) change the active tab and move the focus, around at the ends. What the active
  // tab shows is up to the application. Returns true in the frame where
  // `active` changes.
  bool tabs(std::string_view name, int& active, std::span<std::string_view const> labels,
            node_options options = {});
  bool tabs(std::string_view name, int& active, std::initializer_list<std::string_view> labels,
            node_options options = {});

  // Menus and hover text ---------------------------------------------------------

  // A menu: a popup with items. Declare `menu_item`, `submenu` and
  // `menu_separator` in the body. The first item has the focus when it opens;
  // Up and Down move (around at the ends, disabled items are skipped), Home
  // and End, a letter jumps to the next item that starts with it, Enter, Space
  // or a click activates, Right opens a submenu, Left closes it, Escape
  // closes the innermost menu.
  template <typename body>
  void menu(std::string_view id, menu_options const& options, body&& declare) {
    _menu_popup(id, options, options.anchor, options.open, false, nullptr, declare, std::is_invocable_v<body&, context&>);
  }

  // A menu at the pointer: see context_menu_state.
  template <typename body>
  void context_menu(std::string_view id, context_menu_state& state, body&& declare) {
    menu(id, menu_options{.anchor = state.anchor(), .open = &state.open}, std::forward<body>(declare));
  }

  // Shortcuts --------------------------------------------------------------
  // True in the frame where the chord is pressed (once for each press; a held
  // key repeats only with `repeat`). Not true in the dry pass. Rules:
  // - A focused node takes its own keys first (a text field: every key without
  //   Ctrl, Alt or Super; a button: Enter and Space; a slider: its arrows). A
  //   chord with Ctrl, Alt or Super always goes to the shortcut.
  // - A shortcut that fires takes the key: the focus, the arrows and Tab do not
  //   see it. This works from the frame after the first declaration.
  // - A disabled node (`ui.disabled`) or `enabled = false`: no fire, no key taken.
  // - The same chord twice in one scope (for `focus`: on one node) is misuse:
  //   the first wins, the second returns false.
  // - A chord that is not valid (`key::unknown`, or text that does not parse)
  //   is misuse.
  // A fired shortcut makes the settle pass run, like a widget result.
  bool shortcut(chord const& what, shortcut_options const& options = {});
  // The chord as text ("Ctrl+Shift+S", see `parse_chord`).
  bool shortcut(std::string_view what, shortcut_options const& options = {});
  bool shortcut(chord const& what, shortcut_scope where);
  bool shortcut(std::string_view what, shortcut_scope where);
  // The callable runs once when it fires (before the settle pass). `where` is
  // a `shortcut_scope` or `shortcut_options`.
  template <typename chord_or_text, typename where, typename callable>
    requires std::invocable<callable&>
  bool shortcut(chord_or_text const& what, where const& options, callable&& action) {
    if (!shortcut(what, options)) {
      return false;
    }
    action();
    return true;
  }

  // Debug overlay ----------------------------------------------------------
  // Call it every frame, at the end of the body. Hidden it costs one shortcut
  // check and a branch: no nodes, no draw data, no clock. Shown (F12 by
  // default) it outlines every node, marks the hot, active, focused and
  // hovered node, and shows a panel with the frame time, the passes, the
  // counts of nodes, draw instances, styles and text caches, and the id and
  // rectangle of the hovered node. The numbers are those of the frame before.
  // The panel does not take the pointer. Returns true while it is shown.
  bool debug_overlay(debug_options const& options = {});
  void set_debug_overlay(bool visible) noexcept;
  // The clock for the frame time, in seconds (tests: a fake one). Null: the steady clock.
  void set_debug_clock(std::function<double()> now);
  [[nodiscard]] bool debug_overlay_visible() const noexcept { return _debug.visible; }
  [[nodiscard]] debug_stats const& debug_info() const noexcept { return _debug.stats; }

  // A host calls this for each key press of the window that has the keyboard
  // focus, in addition to `push`, so that a `global` shortcut declared in any
  // window of the program sees it in the same frame. Without a shared state
  // (`set_shared`) a `global` shortcut works like a `window` one.
  void post_global_key(key_changed const& pressed);

  // True in the frame where the item is activated (and, unless `keep_open`,
  // the menus close).
  bool menu_item(std::string_view name, menu_item_options const& item = {});

  // An item that opens another menu to its side (on hover after a short
  // delay, a click, Enter or Right).
  template <typename body>
  void submenu(std::string_view name, menu_item_options const& item, body&& declare) {
    if (_menu_stack.empty()) {
      _misuse = true;
      return;
    }
    auto const id = id_of(name);
    auto const result = _menu_row(name, item, true);
    if (!item.enabled) {
      return;
    }
    auto& level = *_menu_stack.back().level;
    auto const options = _menu_stack.back().options;
    if (_live && result.clicked) {
      level.open_sub = id;
      level.sub_flag = true;
    }
    if (level.open_sub != id) {
      return;
    }
    auto const key = scoped_id(id);
    auto const sub_id = _peek_id(node_options{.id = "sub"});
    level.sub_popup = sub_id;
    if (_live && result.pressed) {
      _keep_popup(sub_id);
    }
    _menu_popup("sub", options, {.target = id, .side = anchor_side::right, .gap = 2.0F}, &level.sub_flag, true,
                nullptr, declare, std::is_invocable_v<body&, context&>);
    if (!level.sub_flag && level.open_sub == id) {
      level.open_sub = 0;
    }
  }

  void menu_separator();

  // A row of menu headers. Once one menu is open, the pointer on another
  // header opens that one, and Left and Right in an open menu go to the next
  // one. Down on a focused header opens it.
  template <typename body>
  void menu_bar(std::string_view id, body&& declare) {
    node_options o{.id = id,
                   .height = px(_t().control_height),
                   .padding = edges{_t().spacing * 0.5F, 0.0F},
                   .gap = 2.0F,
                   .align_items = alignment::center};
    auto const inner = _scope(o, axis::row);
    auto const bar_id = _info[_open.back()].id;
    auto& bar = _menu_bars[bar_id];
    if (bar.seen + 1U < _frame) {
      bar = _menu_bar_state{};
    }
    bar.seen = _frame;
    bar.headers.clear();
    auto* const saved = _bar_now;
    _bar_now = &bar;
    declare();
    _bar_now = saved;
    if (!_live) {
      return;
    }
    auto hot_header = false;
    for (auto const header : bar.headers) {
      hot_header = hot_header || header == _hot;
    }
    if (!hot_header) {
      bar.last_hot = 0;
    }
    if (bar.move != 0 && bar.open != 0U && !bar.headers.empty()) {
      auto at = std::size_t{0};
      for (std::size_t i = 0; i < bar.headers.size(); ++i) {
        if (bar.headers[i] == bar.open) {
          at = i;
        }
      }
      bar.open = bar.headers[menu_neighbor(bar.headers.size(), at, bar.move)];
      bar.flag = true;
      _delivered = true;
    }
    bar.move = 0;
  }

  // A header of a menu bar and its menu.
  template <typename body>
  void menu_header(std::string_view name, body&& declare) {
    menu_header(name, menu_options{}, std::forward<body>(declare));
  }
  template <typename body>
  void menu_header(std::string_view name, menu_options options, body&& declare) {
    if (_bar_now == nullptr) {
      _misuse = true;
      return;
    }
    auto& bar = *_bar_now;
    auto const id = id_of(name);
    bar.headers.push_back(id);
    auto const result = _interaction(id);
    auto const open = bar.open == id;
    id_type popup_id{0};
    {
      auto const key = scoped_id(id);
      popup_id = _peek_id(node_options{.id = "menu"});
    }
    if (_live) {
      if (result.pressed && open) {
        _keep_popup(popup_id);
      }
      if (result.clicked) {
        bar.open = open ? 0U : id;
        bar.flag = true;
      } else if (result.step < 0 && !open) {  // Down
        bar.open = id;
        bar.flag = true;
      } else if (_hot == id && bar.last_hot != id) {
        bar.last_hot = id;
        if (bar.open != 0U && !open) {
          bar.open = id;
          bar.flag = true;
          _delivered = true;
        }
      }
    }
    node_options o;
    o.id = name;
    o.padding = edges{_t().spacing, 0.0F};
    o.height = px(_t().control_height);
    o.align_items = alignment::center;
    o.fill = with_alpha_scaled(_t().widget, bar.open == id ? 0.9F : 0.0F);
    o.fill_hot = with_alpha_scaled(_t().widget, 0.7F);
    o.fill_active = with_alpha_scaled(_t().widget, 0.9F);
    o.radius = _t().radius;
    o.interactive = true;
    o.layout_motion = motion::none;
    o.focusable = true;
    o.uses_keys = key_use::down;
    o.text = text_style{.content = name, .align = alignment::center};
    box(o);
    if (bar.open == id) {
      auto const key = scoped_id(id);
      bar.flag = true;
      _menu_popup("menu", options, {.target = id, .side = anchor_side::bottom, .gap = 2.0F}, &bar.flag, false, &bar,
                  declare);
      if (!bar.flag) {
        bar.open = 0;
        if (_live && std::find(_popup_escaped.begin(), _popup_escaped.end(), popup_id) != _popup_escaped.end()) {
          _focus = id;
          _focus_visible = true;
        }
      }
    }
  }

  // What the tooltip shows is `node_options::hover_text`; see tooltip_node().

  // Plumbing for the window host (gui, sdl, layer, dnd). An application does not
  // call these: the host wires the context to the window system, to the other
  // windows of the program and to the popups that are windows of their own.
  // Reached through `context::host()`.
  class host_access {
  public:
    // The registry that panels share between windows. Set it before the first frame.
    void set_shared(shared_state* state) noexcept { _c._host_set_shared(state); }
    [[nodiscard]] shared_state* shared() const noexcept { return _c._host_shared(); }
    // Opens, or draws, a native window of the given id (a nested window with
    // `placement::native`, or a card).
    void set_native_window_hook(native_window_hook hook);
    // A popup that does not fit can be an OS window.
    void set_popup_hook(os_popup_hook hook);
    // True once after a menu item closed the whole chain of menus.
    [[nodiscard]] bool take_chain_closed() noexcept { return _c._host_take_chain_closed(); }
    // Cards: the pane whose bar was dragged in the last frame (once), whether
    // this context has a pane, and the drag that comes from the window
    // system while a card is over this window.
    [[nodiscard]] id_type take_card_drag() noexcept { return _c._host_take_card_drag(); }
    [[nodiscard]] bool owns_pane(id_type pane) const { return _c._host_owns_pane(pane); }
    void foreign_drag(id_type pane, vec2 point) noexcept { _c._host_foreign_drag(pane, point); }
    void foreign_drag_end() noexcept { _c._host_foreign_drag_end(); }
    void release_card(id_type pane) { _c._host_release_card(pane); }
    [[nodiscard]] bool foreign_drop() { return _c._host_foreign_drop(); }
    // The resize grip and the move region of a native window.
    void window_grip(grip_style const& style = {}) { _c._host_window_grip(style); }
    [[nodiscard]] std::optional<vec2> window_size_request() const noexcept { return _c._host_window_size_request(); }
    [[nodiscard]] std::optional<rect> window_grip_rect() const { return _c._host_window_grip_rect(); }
    void window_drag(std::string_view name) { _c._host_window_drag(name); }
    [[nodiscard]] std::optional<rect> window_drag_rect() const { return _c._host_window_drag_rect(); }
    // The rectangles that take or block the pointer (the input region of a
    // layer surface), and the caret rectangle for the input method.
    void pointer_regions(std::vector<rect>& out) const { _c._host_pointer_regions(out); }
    [[nodiscard]] std::optional<rect> text_input_area() const noexcept { return _c._host_text_input_area(); }

  private:
    friend class context;
    explicit host_access(context& c) noexcept : _c(c) {}
    context& _c;
  };
  [[nodiscard]] host_access host() noexcept { return host_access{*this}; }

  // Counters and state for tools and tests. Not part of the application surface.
  // Reached through `context::debug()`.
  class debug_access {
  public:
    // The nodes the last frame declared.
    [[nodiscard]] std::size_t node_count() const noexcept { return _c._debug_node_count(); }
    // How many text fields, scroll regions and dock spaces of the shared panel this context keeps.
    [[nodiscard]] std::size_t panel_state_count(id_type panel) const { return _c._debug_panel_state_count(panel); }
    // Nodes that were removed and are still fading out.
    [[nodiscard]] std::size_t ghost_count() const noexcept { return _c._debug_ghost_count(); }
    // The tooltip: the candidate node (0: none), whether it is shown, its text.
    [[nodiscard]] id_type tooltip_node() const noexcept { return _c._debug_tooltip_node(); }
    [[nodiscard]] bool tooltip_visible() const noexcept { return _c._debug_tooltip_visible(); }
    [[nodiscard]] std::string_view tooltip_text() const noexcept { return _c._debug_tooltip_text(); }

  private:
    friend class context;
    explicit debug_access(context const& c) noexcept : _c(c) {}
    context const& _c;
  };
  [[nodiscard]] debug_access debug() const noexcept { return debug_access{*this}; }

private:
  // Host and debug plumbing: reached through host() and debug().
  // The state shared with other windows. Set it before the first frame.
  void _host_set_shared(shared_state* state) noexcept { _shared = state; }
  [[nodiscard]] shared_state* _host_shared() const noexcept { return _shared; }
  // The tooltip: the node whose `hover_text` is the candidate now (0: none),
  // and whether it is shown (the delay has passed).
  [[nodiscard]] id_type _debug_tooltip_node() const noexcept { return _tip.node; }
  [[nodiscard]] bool _debug_tooltip_visible() const noexcept { return _tip.shown; }
  [[nodiscard]] std::string_view _debug_tooltip_text() const noexcept { return _tip.text; }
  // Nodes that were removed and are still fading out (for tools and tests).
  [[nodiscard]] std::size_t _debug_ghost_count() const noexcept { return _ghosts.size(); }
  // The nodes the last frame declared (for tools and tests).
  [[nodiscard]] std::size_t _debug_node_count() const noexcept { return _nodes.size(); }
  // The rectangles where a node takes or blocks the pointer (as of the last
  // frame, cut to their clip). A layer surface sets its input region to them.
  void _host_pointer_regions(std::vector<rect>& out) const;
  void _host_set_native_window_hook(native_window_hook hook) { _native_window = std::move(hook); }
  // Set by the host: a popup that does not fit can be an OS window.
  void _host_set_popup_hook(os_popup_hook hook) { _popup_hook = std::move(hook); }
  // True once after a menu item closed the whole chain of menus in this context.
  [[nodiscard]] bool _host_take_chain_closed() noexcept;
  // Cards. A card (a torn-off pane that is a window of its own) cannot see the
  // pointer over the window it came from, so the host tells that window.
  // `take_card_drag()` (on the context of the card): the pane whose bar was
  // dragged in the last frame, once; the host starts a drag of the window
  // system for it. On the context of the window the card came from, the host
  // calls `foreign_drag(pane, point)` for each move of that drag (`point` in
  // logical window coordinates; the dock space shows its drop target, with the
  // dwell), `foreign_drop()` on release (docks the pane at the target, true when
  // it did, and then the card is gone) and `foreign_drag_end()` when the drag
  // leaves the window or is cancelled.
  [[nodiscard]] id_type _host_take_card_drag() noexcept;
  [[nodiscard]] bool _host_owns_pane(id_type pane) const { return _panes.contains(pane); }
  // How many text fields and scroll regions of the shared panel this context keeps (tools and tests).
  [[nodiscard]] std::size_t _debug_panel_state_count(id_type panel) const;
  void _host_foreign_drag(id_type pane, vec2 point) noexcept {
    _foreign = {pane, point};
  }
  void _host_foreign_drag_end() noexcept;
  // The card of `pane` was docked in another window: it is not declared here any more.
  void _host_release_card(id_type pane);
  [[nodiscard]] bool _host_foreign_drop();
  // The resize grip of a native window (the host declares it when the window
  // has `grip`). A host with compositor driven resize (ui_sdl.hpp) hands the
  // rectangle window_grip_rect() to the window system, which then resizes the
  // window when it is pressed. Otherwise, while it is held,
  // window_size_request() is the size the window should have, and the host
  // gives it to the window system.
  void _host_window_grip(grip_style const& style = {});
  [[nodiscard]] std::optional<vec2> _host_window_size_request() const noexcept { return _window_request; }
  // The grip as drawn, in logical window coordinates, or nothing when the
  // frame did not declare it.
  [[nodiscard]] std::optional<rect> _host_window_grip_rect() const;
  // Marks the node `name` (declared before this call, in the same scope) as
  // the place where the window system moves the window: a host with
  // compositor driven move gives window_drag_rect() to it, and a press
  // there never arrives as an event.
  void _host_window_drag(std::string_view name);
  [[nodiscard]] std::optional<rect> _host_window_drag_rect() const;
  // Where an input method should put its candidate window: the caret of the
  // focused text area, in window units, from the last live pass (no value: no
  // text area has the focus). The host gives it to the system
  // (`SDL_SetTextInputArea`).
  [[nodiscard]] std::optional<rect> _host_text_input_area() const noexcept { return _text_input_area_last; }

  // Basic controls: private parts ---------------------------------------------------

  // What a basic control remembers between frames, by id. An entry that was not
  // used for 256 frames is dropped (a spring then starts again from its target).
  struct _control_state {
    spring value;            // toggle, progress, accordion: the shown share
    spring before;           // `value` before this frame's step (a settle pass steps again)
    std::uint64_t stepped{~std::uint64_t{0}};
    std::uint64_t used{0};
    std::uint64_t wheel_stamp{~std::uint64_t{0}};  // number fields: the frame that declared it
    bool known{false};
    bool editing{false};     // drag_value: shown as a text field
    bool select_all{false};
    bool dragged{false};
    bool repeated{false};    // stepper: a held button has repeated
    int which{0};            // range_slider: the handle that the pointer holds
    float measured{0.0F};    // accordion: height of the content
    double grab_value{0.0};
    double repeat_at{0.0};
    double last{0.0};        // number_input: the value after the last live pass
    std::string text;        // number_input: the text while it is edited
  };

  [[nodiscard]] _control_state& _control_of(id_type id);

  // The spring of a control: stepped once in a frame, and again from the old
  // state when a later pass of the frame has a new target (a click), so the
  // motion starts in the frame of the cause.
  [[nodiscard]] float _control_spring(id_type id, float target);

  // A radio button: a dot with a mark, and a label; the whole row is the target.
  interaction _choice_item(std::string_view name, std::string_view label, bool on, bool tab_stop, key_use keys,
                           node_options options);

  // A `grow` size with no minimum gets the theme floor, so a region in a parent that fits its content is not zero.
  void _region_floor(node_options& options) const;
  void _bar_defaults(node_options& options, std::string_view name) const;

  [[nodiscard]] static int _group_count(std::size_t size) noexcept;

  // The item that the keys reach in a group of `count` (one tab stop). All
  // four arrows move: Right and Down to the next one, Left and Up to the
  // previous one (`step_x` + `step_y`, around at the ends); Home and End are
  // `step` -1000 and +1000.
  [[nodiscard]] static int _roving_index(interaction const& result, int current, int count) noexcept;

  struct _number_range {
    double low{0.0};
    double high{0.0};
    double step{1.0};
  };

  [[nodiscard]] static _number_range _number_range_of(number_options const& numbers) noexcept;

  [[nodiscard]] static bool _number_differs(double a, double b) noexcept;

  // Into the range, and finite (NaN is 0, infinity the biggest number).
  [[nodiscard]] static double _number_fix(double v, _number_range const& range) noexcept;

  [[nodiscard]] static double _number_round(double v, int decimals, _number_range const& range) noexcept;

  [[nodiscard]] static std::string _number_text(double v, int decimals);

  // The whole text is one finite number (spaces around it and a leading plus
  // are allowed); nothing else is a number.
  [[nodiscard]] static std::optional<double> _number_parse(std::string_view text) noexcept;

  // What a tree or a table remembers between frames, by id.
  struct _data_state {
    std::uint64_t used{0};
    data_cursor cursor;
    // tree
    tree_index index;
    std::vector<std::vector<std::size_t>> pending;  // paths to expand at the next frame
    bool collapse_all{false};
    std::uint64_t drag_key{0};
    id_type drag_node{0};
    std::uint64_t drag_over{0};
    drop_where drag_where{drop_where::inside};
    std::uint64_t defer_key{0};  // a press on a selected row, decided at the release
    // table
    std::unordered_map<std::uint64_t, float> widths;  // set by the user, by column key
    std::vector<float> natural;       // the widest content of each column in the last frame
    std::vector<float> natural_next;
    std::uint64_t natural_frame{~std::uint64_t{0}};
    std::uint64_t grab_column{0};
    float grab_width{0.0F};
  };

  std::unordered_map<id_type, _control_state> _controls;
  std::unordered_map<id_type, _data_state> _data;
  std::uint64_t _data_pruned{0};
  std::uint64_t _controls_pruned{0};
  bool _control_moving{false};

  // A text drawn in `inside` where it is over [lo, hi] of the main axis of its
  // node (shares of the extent, the end of a handle is held `floor` from the
  // end), and in `tint` elsewhere. `lo_open` starts the range at the start
  // end, `hi_open` ends it at the far end.
  struct _text_split {
    bool vertical{false};
    bool lo_open{false};
    bool hi_open{false};
    float lo{0.0F};
    float hi{0.0F};
    float floor{0.0F};
    color inside;
  };
  struct _text_draw {
    std::shared_ptr<text_layout const> layout;
    float size{0.0F};
    color tint;
    alignment align{alignment::center};
    std::optional<_text_split> split;
  };

  // The layouts of a text node, kept by id between passes and frames. The
  // text is a copy: the caller's string does not live until the solve.
  struct _text_cache {
    std::string content;
    float size{0.0F};
    std::uint64_t version{0};  // of the font library
    std::shared_ptr<text_layout const> plain;
    float wrap_width{0.0F};
    std::shared_ptr<text_layout const> wrapped;
    float trim_width{0.0F};
    char32_t trim_mark{0};
    std::shared_ptr<text_layout const> trimmed;
    std::uint64_t seen{0};
  };

  // What the solve needs to finish the text of a node: its width is known
  // only then.
  struct _text_fit {
    _text_cache* cache{nullptr};
    std::shared_ptr<text_layout const> plain;
    std::optional<text_wrap_style> wrap;
    std::optional<ellipsis_style> ellipsis;
    bool sizes_node{false};  // the node takes its content from the text
  };

  // What the end of the frame needs from node_options.
  struct _node_style {
    color fill;
    color fill_hot;     // resolved, interactive nodes only
    color fill_active;  // resolved, interactive nodes only
    color border_color;
    float border{0.0F};
    float radius{0.0F};
    bool interactive{false};
    bool blocker{false};
    bool visible{true};
    bool clip{false};
    motion layout_motion{motion::smooth};
    character layout_character{character::settle};
    bool drives_layout{false};
    cursor_shape cursor{cursor_shape::arrow};
    int z{0};
    float overhang{0.0F};
    bool raisable{false};
    bool focusable{false};
    bool scrollable{false};
    bool virtual_item{false};
    key_use uses_keys{key_use::none};
    bool keeps_focus{false};
    std::optional<focus_scope_style> focus_scope{};
    std::optional<shadow_style> shadow{};
    std::optional<blur_style> blur{};
    std::optional<_text_draw> text;
    std::optional<_text_fit> text_fit;
    std::optional<image_style> image;
    std::uint32_t paint{0};  // 1 + index into _paints (plots): runs when the node is emitted
    std::uint32_t gradient{0};  // 1 + index into _gradients of the frame
  };

  // push_id keys: the seed of the ids declared in the open node is the id of
  // the node, or the last key it holds. `unnamed` counts the nodes without a
  // name from that seed. (Without keys the node's own counter is used.)
  struct _key_level {
    id_type seed{0};
    std::uint32_t unnamed{0};
    std::size_t owner{0};  // the node that was open when the key was pushed
  };

  struct _node_info {
    id_type id{0};
    std::int32_t subtree_end{0};
    std::uint32_t unnamed{0};
    bool owns_disabled{false};  // the node has `disabled` set: what it holds is disabled too
    bool owns_style{false};     // the node has style overrides: they end with it
    std::uint32_t style_ref{0}; // the style in force when it was declared (0: `theme`)
    _node_style style;
  };

  struct _node_state {
    id_type id{0};
    spring x, y, w, h;
    spring hover, press, appear;
    rect target;     // from the layout, in the window
    rect presented;  // as drawn, in the window
    bool has_target{false};
    bool initialized{false};
    std::uint64_t seen{0};
  };

  // Open addressing hash table from id to a dense pool of states.
  class _state_table {
  public:
    [[nodiscard]] std::size_t size() const noexcept { return _states.size(); }
    [[nodiscard]] _node_state* find(id_type id) noexcept;
    [[nodiscard]] _node_state const* find(id_type id) const noexcept;

    // Same, with the pool index this node had in the last frame. The ids of a
    // list of nodes hash to places far apart, but the states of the same nodes
    // lie in one run: a hint that still names this id costs no hash probe.
    // A wrong hint (the list changed, collect() moved the states) is replaced.
    _node_state& obtain(id_type id, std::uint32_t& hint);

    // The reference is valid until the next obtain() or collect().
    _node_state& obtain(id_type id);

    // Drops the states that were last used before frame `oldest`.
    void collect(std::uint64_t oldest);

  private:
    struct slot {
      id_type id{0};
      std::uint32_t index{0};
    };
    [[nodiscard]] std::size_t _mask() const noexcept { return _slots.size() - 1U; }
    [[nodiscard]] std::size_t _slot_of(id_type id) const noexcept;
    [[nodiscard]] std::size_t _free_slot(id_type id) const noexcept;
    // `capacity` is a power of two.
    void _rebuild(std::size_t capacity);

    std::vector<slot> _slots = std::vector<slot>(64U);
    std::vector<_node_state> _states;
  };

  struct _limiter {
    std::int32_t node{0};
    float padding{0.0F};
  };

  struct _hit_entry {
    id_type id{0};
    rect area;
    rect clip;
    bool interactive{false};
    bool raisable{false};
    bool focusable{false};
    bool scrollable{false};
    bool keeps_focus{false};
  };

  struct _list_rows {
    std::size_t count{0};
    float height{1.0F};
    std::size_t overscan{2};
  };

  // The one scroll region. With `rows` the content is the declared window of
  // a list: a column placed where its first row is, so the numbers stay small
  // (a million rows of 48 units are far beyond what a float can place).
  // A region that scrolls sideways too (a table): the content is `content_width`
  // wide, and `inset` of the top is for what the region keeps in place (a
  // header): the rows scroll under it. A region that is a widget (the text
  // area) sets `total` (not less than 0): the content is exactly that high
  // (not the size of the last frame), the pointer goes through the content, and
  // the owner moves the view to what it wants to show itself.
  // `owned` false: an ordinary region (ui.scroll, ui.list), not a widget:
  // the pointer does not go through the content and scroll into view works.
  // `measure_width`: the content is as wide as what is in it.
  struct _scroll_extra {
    float inset{0.0F};
    float content_width{0.0F};
    float total{-1.0F};
    bool owned{true};
    bool measure_width{false};
  };

  // A width that a caller gives: finite, not negative, at most 1e7 (0: none).
  [[nodiscard]] static float _clean_width(float width) noexcept;

  template <typename declare_body>
  void _scroll_region(std::string_view name, node_options options, _list_rows const* rows, declare_body&& declare,
                      _scroll_extra const* extra = nullptr) {
    _scroll_region(name, std::move(options), rows, extra, declare, [](float) {});
  }

  // `sticky(x)` declares what stays at the top (x: the sideways offset shown).
  template <typename declare_body, typename sticky_body>
  void _scroll_region(std::string_view name, node_options options, _list_rows const* rows,
                      _scroll_extra const* extra, declare_body&& declare, sticky_body&& sticky) {
    auto const _style = _own_style(options);
    _region_floor(options);
    auto const id = id_of(name);
    auto& state = _scrolls[id];
    _tag_panel(state);
    auto const* region = _target_rect(id);
    auto const* content = _target_rect(hash_id("content", id));
    // A region this context has not laid out yet (it came from another window
    // with its state) keeps the numbers it had, so the offset is not clamped to 0.
    auto const known = region != nullptr && (rows != nullptr || content != nullptr);
    auto const inset = extra != nullptr ? std::max(0.0F, extra->inset) : 0.0F;
    auto const wide = extra != nullptr && (extra->content_width > 0.0F || extra->measure_width);
    auto const widget = extra != nullptr && extra->owned;
    // A region with a set width knows it now; another one has the width of the last frame.
    auto const across = options.width.kind == size_kind::px && std::isfinite(options.width.value)
                          ? std::max(0.0F, options.width.value)
                          : (region != nullptr ? region->w : state.x_view);
    auto const content_w = !wide ? 0.0F
                           : extra->content_width > 0.0F ? extra->content_width
                           : (known && content != nullptr) ? std::max(content->w, across)
                                                           : state.x_max + across;
    auto const view = known || state.view <= 0.0F
                        ? (region != nullptr ? std::max(0.0F, region->h - inset) : 0.0F)
                        : state.view;
    auto const total = extra != nullptr && extra->total >= 0.0F ? extra->total
                       : known ? (rows != nullptr ? static_cast<float>(static_cast<double>(rows->count) * static_cast<double>(rows->height))
                                                : content->h)
                             : state.max + view;
    state.max = std::max(0.0F, total - view);
    state.view = view;
    if (_live && _focus != state.seen_focus) {
      // The focus moved: if it is on something in this region, scroll just
      // as far as needed to show it.
      state.seen_focus = _focus;
      auto const* node = _focus != 0U && !widget ? _target_rect(_focus) : nullptr;
      if (node != nullptr && region != nullptr && content != nullptr) {
        auto const& n = *node;
        auto const& c = *content;
        auto const& r = *region;
        auto const inside = n.x >= c.x - 1.0F && n.right() <= c.right() + 1.0F && n.y >= c.y - 1.0F &&
                            n.bottom() <= c.bottom() + 1.0F;
        if (inside && std::isfinite(n.x) && std::isfinite(n.y) && std::isfinite(n.w) && std::isfinite(n.h)) {
          auto const top = n.y - c.y + state.origin;
          auto const bottom = top + n.h;
          if (top < state.target) {
            state.target = top;
          } else if (bottom > state.target + view) {
            state.target = bottom - view;
          }
          if (wide) {
            auto const left = n.x - c.x;
            auto const right = left + n.w;
            if (left < state.x_target) {
              state.x_target = left;
            } else if (right > state.x_target + r.w) {
              state.x_target = right - r.w;
            }
          }
        }
      }
    }
    state.target = std::clamp(state.target, 0.0F, state.max);
    state.x_view = across;
    state.x_max = wide ? std::max(0.0F, content_w - across) : 0.0F;
    state.x_target = std::clamp(state.x_target, 0.0F, state.x_max);
    if (!wide) {
      state.x_value.snap(0.0F);
      state.x_fling = 0.0F;
    }
    state.keyed = options.focusable && extra != nullptr && !extra->owned && !(options.disabled || _disabled_depth > 0U);
    if (state.keyed) {
      options.uses_keys = options.uses_keys | key_use::arrows;
    }
    auto const x_handle = state.x_max > 0.0F
                            ? std::clamp(across * across / std::max(content_w, 1.0F),
                                         std::min(24.0F, std::max(across, 0.0F)), std::max(across, 0.0F))
                            : 0.0F;
    if (_live && wide) {
      auto const x_bar = _interaction(hash_id("xbar", id));
      if (x_bar.pressed) {
        state.x_grab = state.x_target;
        state.x_fling = 0.0F;
      }
      if (x_bar.held && state.x_max > 0.0F) {
        state.x_target = std::clamp(state.x_grab + x_bar.drag.x * state.x_max / std::max(1.0F, across - x_handle),
                                    0.0F, state.x_max);
        state.x_value.snap(state.x_target);
      }
    }
    // The handle of the bar: as high as the share of the content that shows.
    auto const handle = state.max > 0.0F ? std::clamp(view * view / std::max(total, 1.0F), std::min(24.0F, std::max(view, 0.0F)), std::max(view, 0.0F)) : 0.0F;
    auto const bar = _interaction(hash_id("bar", id));
    if (_live) {
      if (bar.pressed) {
        state.grab = state.target;
        state.fling = 0.0F;
      }
      if (bar.held && state.max > 0.0F) {
        // Dragging the handle by its own length moves the content by its own.
        state.target = std::clamp(state.grab + bar.drag.y * state.max / std::max(1.0F, view - handle), 0.0F, state.max);
        state.value.snap(state.target);
      }
    }
    if (state.stepped != _frame) {
      state.stepped = _frame;  // the passes of one frame step the spring once
      if (auto const& inertia = _t().scroll_inertia; inertia && _t().motion_scale > 0.0F) {
        if (_fling_step(state.target, state.max, state.fling, _time - state.wheel_time, _dt, *inertia)) {
          _scroll_moving = true;
        }
        if (_fling_step(state.x_target, state.x_max, state.x_fling, _time - state.x_wheel_time, _dt, *inertia)) {
          _scroll_moving = true;
        }
      } else {
        state.fling = 0.0F;
        state.x_fling = 0.0F;
      }
      state.value.target = state.target;
      auto const channel = _make_channel(_t().response.scroll, _t().response.scroll_character);
      if (_step(state.value, channel, 0.05F / _scale, _snap)) {
        _scroll_moving = true;
      }
      state.x_value.target = state.x_target;
      if (_step(state.x_value, channel, 0.05F / _scale, _snap)) {
        _scroll_moving = true;
      }
    }
    // The rows to declare: everything between the shown offset and the target
    // (the spring is on its way), a view further, and the overscan.
    std::size_t first = 0;
    std::size_t last = 0;
    auto origin = 0.0;
    if (rows != nullptr) {
      auto const h = static_cast<double>(rows->height);
      auto low = static_cast<double>(std::min(state.value.value, state.target));
      auto high = static_cast<double>(std::max(state.value.value, state.target));
      auto const reach = 2.0 * static_cast<double>(view);
      if (high - low > reach) {
        // Far away (a jump): the rows around the shown offset are enough.
        if (state.target > state.value.value) {
          high = low + reach;
        } else {
          low = high - reach;
        }
      }
      auto const margin = static_cast<double>(rows->overscan);
      auto const f = std::floor(low / h) - margin;
      auto const l = std::ceil((high + static_cast<double>(view)) / h) + margin;
      first = f > 0.0 ? static_cast<std::size_t>(f) : 0U;
      last = l > static_cast<double>(rows->count) ? rows->count
                                                  : (l > 0.0 ? static_cast<std::size_t>(l) : 0U);
      first = std::min(first, last);
      origin = static_cast<double>(first) * h;
    }
    state.origin = static_cast<float>(origin);
    options.id = name;
    options.clip = true;
    options.blocks_pointer = true;
    options.scrollable = true;
    options.padding = 0.0F;
    auto const frame = _scope(options, axis::stack);
    {
      auto const column = _scope({.id = "content",
                                  .width = wide && extra->content_width > 0.0F ? px(content_w) : grow(),
                                  .height = fit(),
                                  .floating = true,
                                  .offset = {-state.x_value.value,
                                             inset + static_cast<float>(origin - static_cast<double>(state.value.value))},
                                  .layout_motion = motion::none,
                                  .keep_inside = false,
                                  .passes_pointer = widget},
                                 axis::column);
      declare(first, last);
    }
    if (inset > 0.0F || wide) {
      sticky(state.x_value.value);
    }
    if (wide && state.x_max > 0.0F && across > 0.0F) {
      auto const along = std::clamp(state.x_value.value / state.x_max, 0.0F, 1.0F);
      box({.id = "xbar",
           .width = px(x_handle),
           .height = px(_t().scrollbar_width),
           .floating = true,
           .offset = {(across - x_handle) * along, 1.0e6F},
           .fill = _t().border,
           .radius = _t().scrollbar_width * 0.5F,
           .interactive = true,
           .layout_motion = motion::none});
    }
    if (state.max > 0.0F && view > 0.0F) {
      auto const along = state.max > 0.0F ? std::clamp(state.value.value / state.max, 0.0F, 1.0F) : 0.0F;
      // The offset in x is more than there is: the node is kept inside, at the right edge.
      box({.id = "bar",
           .width = px(_t().scrollbar_width),
           .height = px(handle),
           .floating = true,
           .offset = {1.0e6F, inset + (view - handle) * along},
           .fill = _t().border,
           .radius = _t().scrollbar_width * 0.5F,
           .interactive = true,
           .layout_motion = motion::none});
    }
  }

  // The layout rectangle of the last frame (null: the node has none yet).
  [[nodiscard]] rect const* _target_rect(id_type id) const;

  struct _scroll_state {
    id_type panel{0};    // the shared panel whose body declared the region (moves with it)
    float target{0.0F};  // where the content should be: the value
    float max{0.0F};     // the most it can be: content - view, from the last frame
    float grab{0.0F};    // the target when the bar was pressed
    float view{0.0F};    // the height that shows, from the last frame
    float origin{0.0F};  // list: the offset of the first declared row in the content
    id_type seen_focus{0};  // the focus that was last scrolled into view
    spring value;        // where it is shown
    std::uint64_t stepped{~std::uint64_t{0}};
    // Sideways (only a region with a content width): the same for x.
    float x_target{0.0F};
    float x_max{0.0F};
    float x_grab{0.0F};
    float x_view{0.0F};
    spring x_value;
    bool keyed{false};   // focusable region: the arrow keys scroll it
    // Inertia: speed of the last wheel burst (units per second) and the time of the last wheel event, per axis.
    float fling{0.0F};
    float x_fling{0.0F};
    double wheel_time{-1.0e30};
    double x_wheel_time{-1.0e30};
  };

  // The speed of a wheel burst on one axis. An event less than `window` after
  // the one before gives a speed (smoothed with the old one); a longer gap,
  // or time that goes back, ends it.
  static void _fling_note(float& fling, double& last, double time, float amount,
                          scroll_inertia_style const& style) noexcept;

  // One frame of inertia: after the burst the target runs on with the speed,
  // which decays. True while it still moves.
  [[nodiscard]] static bool _fling_step(float& target, float max, float& fling, double since, float dt,
                                        scroll_inertia_style const& style) noexcept;

  // Moves the target of a region by `amount`. False: it cannot move that way.
  [[nodiscard]] static bool _scroll_by(_scroll_state& state, float amount) noexcept;

  // The same sideways. False: it cannot move that way (or the region has no width).
  [[nodiscard]] static bool _scroll_by_x(_scroll_state& state, float amount) noexcept;

  // Data views: private parts ----------------------------------------------------

  struct _nav_result {
    bool selection_changed{false};
    bool moved{false};
    std::uint64_t activated{0};
    std::size_t activated_row{no_row};
  };

  struct _row_input {
    bool selection_changed{false};
    bool activated{false};   // double click
    bool right_clicked{false};
    vec2 at{};
  };

  [[nodiscard]] _data_state& _data_of(id_type id);

  // Puts the row at the cursor into view.
  static void _show_row(_scroll_state& scroll, std::size_t row, float row_height) noexcept;

  // The keys that the tree and the table share, for the live pass. `extra(entry,
  // move)` sees each key event first and returns true when it took it; `move(row,
  // mods)` moves the cursor (and selects, unless Ctrl).
  template <typename extra_body>
  _nav_result _data_keys(id_type id, _data_state& st, select_mode mode, std::unordered_set<std::uint64_t>& selected,
                         std::size_t total, float row_height, _scroll_state& scroll,
                         fn_ref<std::uint64_t(std::size_t)> key_at, extra_body&& extra) {
    auto out = _nav_result{};
    if (!_live || total == 0U) {
      return out;
    }
    auto const visible = static_cast<std::size_t>(std::max(0.0F, scroll.view / row_height));
    auto const page = std::max<std::size_t>(1U, visible > 1U ? visible - 1U : 1U);
    auto const move = [&](std::size_t row, modifiers mods) {
      row = std::min(row, total - 1U);
      auto const key = key_at(row);
      if (key == 0U) {
        return;
      }
      if (mods.control) {
        st.cursor.valid = true;
        st.cursor.key = key;
        st.cursor.row = row;
      } else {
        auto const plain = modifiers{mods.shift, false, false, false};
        out.selection_changed = select_row(mode, selected, st.cursor, row, key, plain, key_at) || out.selection_changed;
      }
      out.moved = true;
      _show_row(scroll, row, row_height);
    };
    for (auto const& entry : _edit_events) {
      if (entry.target != id || extra(entry, move) || entry.is_text) {
        continue;
      }
      auto const from = st.cursor.valid ? st.cursor.row : no_row;
      switch (entry.code) {
        case key::down:
          move(from == no_row ? 0U : from + 1U, entry.mods);
          break;
        case key::up:
          move(from == no_row ? total - 1U : (from == 0U ? 0U : from - 1U), entry.mods);
          break;
        case key::page_down:
          move(from == no_row ? 0U : from + page, entry.mods);
          break;
        case key::page_up:
          move(from == no_row || from < page ? 0U : from - page, entry.mods);
          break;
        case key::home:
          move(0U, entry.mods);
          break;
        case key::end:
          move(total - 1U, entry.mods);
          break;
        case key::enter:
          if (st.cursor.valid && !entry.repeat) {
            out.activated = st.cursor.key;
            out.activated_row = st.cursor.row;
          }
          break;
        case key::space:
          if (st.cursor.valid && !entry.repeat) {
            auto const mods = modifiers{false, mode == select_mode::multi, false, false};
            out.selection_changed =
              select_row(mode, selected, st.cursor, st.cursor.row, st.cursor.key, mods, key_at) || out.selection_changed;
          }
          break;
        case key::a:
          if (entry.mods.control && mode == select_mode::multi && total <= (std::size_t{1} << 22U)) {
            auto const before = selected.size();
            for (std::size_t r = 0; r < total; ++r) {
              selected.insert(key_at(r));
            }
            out.selection_changed = out.selection_changed || selected.size() != before;
          }
          break;
        default:
          break;
      }
    }
    return out;
  }

  // The pointer on a row: selection, the cursor, the focus, a double click.
  [[nodiscard]] _row_input _data_row(interaction const& pointer, id_type view, _data_state& st, select_mode mode,
                                     std::unordered_set<std::uint64_t>& selected, std::size_t row, std::uint64_t key,
                                     fn_ref<std::uint64_t(std::size_t)> key_at);

  [[nodiscard]] color _selected_fill(bool on, float strength = 0.28F) const noexcept;

  // The rows moved: `removed` rows after `row` are gone (a collapse), or
  // `added` rows came after it (an expand). The cursor and the anchor follow.
  static void _fix_after_toggle(_data_state& st, std::size_t row, std::size_t removed, std::size_t added) noexcept;

  tree_result _tree(std::string_view name, node_options options, tree_style const& style,
                    std::unordered_set<std::uint64_t>& selected, tree_model const& model,
                    fn_ref<void(std::uint64_t, tree_row const&)> body);

  table_result _table(std::string_view name, node_options options, std::span<table_column const> columns,
                      std::size_t row_count, table_style const& style, table_sort& sort,
                      std::unordered_set<std::uint64_t>& selected, fn_ref<std::uint64_t(std::size_t)> row_key,
                      fn_ref<void(std::size_t, std::size_t)> cell);

  // What a node drew, kept for one frame: if the node is gone in the next
  // frame, a ghost of it fades out.
  struct _snapshot_item {
    id_type id{0};
    id_type parent{0};
    vec2 parent_origin;  // where the parent was when this was drawn
    rect area;
    rect clip;
    color fill;
    color border;
    float border_width{0.0F};
    float radius{0.0F};
    std::optional<shadow_style> shadow{};
    std::optional<_text_draw> text;
    bool virtual_item{false};  // inside a list row: scrolling out is not a removal
  };

  struct _ghost {
    _snapshot_item item;
    vec2 offset;         // from the presented rectangle of the parent
    bool follows{false}; // the parent is still there: the ghost goes with it
    spring fade;         // 1 to 0
  };

  // What the end of the frame draws for a node.
  struct _emit_item {
    rect area;
    color fill;
    color border;
    float visibility{0.0F};
    float lift{0.0F};  // hot and pressed share of a gradient fill (toward the text colour)
  };

  struct _emit_step {
    std::int32_t index{0};
    bool post{false};  // the node is done: leave its clip
    bool blur{false};  // with post: close the blur scope of the node, no clip
  };

  struct _hit {
    id_type id{0};
    bool interactive{false};
    bool focusable{false};
    bool keeps_focus{false};
    bool found{false};
  };

  // A focusable node of the last frame, by its place in the node array.
  struct _focus_entry {
    id_type id{0};
    std::size_t index{0};
  };

  struct _scope_entry {
    id_type id{0};
    id_type restore_to{0};  // the focus before the scope appeared
    bool restore{false};
  };

  // `clicks` of a step is the step: minus or plus, 5 times it with shift.
  enum class _result_kind : std::uint8_t {
    pressed, released, clicked, step, page, right_clicked, middle_clicked, step_x, step_y, scrolled
  };

  struct _result {
    id_type id{0};
    _result_kind kind{_result_kind::pressed};
    int clicks{0};
    vec2 at{};
    modifiers mods{};
  };

  template <typename body>
  static void _call(body& declare, context& target) {
    if constexpr (std::is_invocable_v<body&, context&>) {
      declare(target);
    } else {
      declare();
    }
  }

  struct _dock_panel_info {
    dock::panel_id panel{0};
    std::string title;
    bool* open{nullptr};
  };

  struct _dock_space {
    id_type id{0};
    id_type owner_panel{0};      // the shared panel whose body declared the space (its tree moves with it)
    dock::tree tree;
    dock::layout_result layout;  // of this pass: the tree in `area`
    rect area;                   // the space as the last frame placed it
    float tab_height{28.0F};
    bool ready{false};           // the area is known (not the first frame)
    bool seen_live{false};       // a frame has declared panels in it
    std::vector<_dock_panel_info> declared;
    dock::drop_target drop;      // what the dragged pane is over, this pass, after the dwell
    rect preview;                // where the preview is (kept while it is hidden)
    bool preview_set{false};
    std::optional<dock::drop_options> drop_set;
    std::optional<dock::outer_drop_options> outer_set;
    std::optional<maximize_options> maximize_set;
    dock::drop_target pending;   // under the pointer, held by the hysteresis
    dock::drop_target armed;     // `drop` of the last pass of a held pane: what a release takes
    double pending_since{0.0};
    bool hovering{false};        // a pane bar is held over the space in this pass
    bool cancelled{false};       // Escape in this drag: no preview, no drop
    std::uint32_t maximized{0};  // the node of the maximized group
    std::size_t group_count{0};  // groups of the tree, also while one is maximized
    dock::panel_id reorder_panel{0};  // the tab that is held
    bool reorder_on{false};           // and dragged along the bar
    std::size_t reorder_slot{0};      // before this tab of the group (count: at the end)
    bool overflow_menu_set{true};
    bool overflow_open{false};        // the menu of the tabs that do not fit
    std::uint32_t overflow_group{0};  // ... of this group (its node)
    bool overflow_pressed{false};     // its button went down while it was open: the press is not "outside"
    std::vector<std::uint32_t> overflowing;  // the groups whose bar has the button, in this pass
    std::vector<dock::panel_id> hidden;      // the tabs that the bars do not show, in this pass
    std::unordered_map<dock::panel_id, float> tab_widths;  // the width of a tab when it was last declared
    bool floating_set{true};
    std::unordered_map<std::uint32_t, int> float_z;  // stacking of the floating groups (by node), among the panes
    std::uint32_t float_handoff{0};  // a floating group made by a Shift drag: its bar takes the held press
    std::uint32_t float_moving{0};   // the floating group whose bar is held
    std::uint32_t float_sizing{0};   // the floating group whose grip is held
    rect float_grab{};               // its rectangle (in the space) when the press began
    bool reorder_shift{false};       // Shift was held when the tab was pressed

    void end_reorder() noexcept {
      reorder_panel = 0U;
      reorder_on = false;
    }
    [[nodiscard]] bool has(dock::panel_id panel) const noexcept;
  };

  struct _pane_state {
    vec2 position{};
    vec2 grab{};
    vec2 size{};       // set by resizing; zero: the size of the options or content
    vec2 grab_size{};
    int z{0};          // stacking among the floating nodes of the parent
    bool placed{false};
    bool collapsed{false};      // folded to its bar (`window_options::collapsible`)
    bool collapse_set{false};   // `collapsed` has a value
    bool torn{false};  // dragged out of the window: it is a window of its own
    id_type home{0};   // the dock space it was declared in (while it is a card)
    bool dnd_sent{false};  // the card asked for a drag in this press
    // The focus follows the pane between windows. `carry` goes to the new
    // window when the pane is torn off; `returned` comes back when it is
    // docked again. Zero: the focus was elsewhere.
    bool was_torn{false};
    bool carry_pending{false};
    id_type carry{0};
    bool carry_ring{false};
    id_type returned{0};
    bool returned_ring{false};
  };

  [[nodiscard]] std::vector<saved::pane_record> _pane_records() const;
  void _apply_panes(std::vector<saved::pane_record> const& records);

  // The size now: the set size, else the size of the options, else the size
  // of the last frame.
  [[nodiscard]] vec2 _pane_size(_pane_state const& pane, window_options const& options, id_type id) const;

  // A floating panel with a grip bar. Dragging the bar moves it at once.
  template <typename body>
  void _pane(std::string_view id, window_options const& options, body&& declare,
             bool tearable, _dock_space* dock) {
    if (options.open != nullptr && !*options.open) {
      return;
    }
    auto const pane_id = id_of(id);
    auto& pane = _panes[pane_id];
    if (!pane.placed) {
      pane.position = options.at;
      pane.placed = true;
      pane.z = ++_z_counter;  // each pane has its own z: a tie falls back to the order of declaration
    }
    auto const collapsible = options.collapsible;
    auto const closable = options.closable && options.open != nullptr;
    auto const chrome = !options.title.empty() || closable || collapsible;
    auto const bar_height = chrome ? std::max(14.0F, std::round(_t().control_height * 0.75F)) : 14.0F;
    if (!pane.collapse_set) {
      pane.collapse_set = true;
      pane.collapsed = options.collapsed;
    }
    if (!collapsible) {
      pane.collapsed = false;
    }
    if (_live && _raise_request == pane_id) {
      pane.z = ++_z_counter;  // the pane that was pressed goes to the front
      _raise_request = 0;
    }
    auto const bar = _interaction(hash_id("bar", pane_id));
    auto const resizable = options.resizable.value_or(true);
    auto const grip = resizable ? _interaction(hash_id("grip", pane_id)) : interaction{};
    auto const edge = [&](char const* name) {
      return resizable ? _interaction(hash_id(name, pane_id)) : interaction{};
    };
    auto const edge_right = edge("edge_r");
    auto const edge_bottom = edge("edge_b");
    auto const edge_left = edge("edge_l");
    auto const edge_top = edge("edge_t");
    auto const current = _pane_size(pane, options, pane_id);
    auto const bar_id = hash_id("bar", pane_id);
    auto const off = _disabled_depth > 0U;
    auto const collapse_button = collapsible ? _interaction(hash_id("collapse", bar_id), off) : interaction{};
    auto const close_button = closable ? _interaction(hash_id("close", bar_id), off) : interaction{};
    if (_live && !off) {
      if (collapsible && (collapse_button.clicked || (bar.clicked && bar.clicks >= 2))) {
        pane.collapsed = !pane.collapsed;
        _delivered = true;
      }
      if (closable && close_button.clicked) {
        *options.open = false;
        _delivered = true;
      }
    }
    auto const fold = collapsible ? std::clamp(_control_spring(hash_id("fold", pane_id), pane.collapsed ? 0.0F : 1.0F), 0.0F, 1.0F)
                                  : 1.0F;
    auto const folding = fold < 1.0F;
    if (_live) {
      if (bar.pressed) {
        pane.grab = pane.position;
      }
      if (bar.held) {
        pane.position = pane.grab + bar.drag;
        // Dragged past the edge of the window: it leaves the window.
        constexpr auto margin = 12.0F;
        if (tearable && (_pointer.x < -margin || _pointer.y < -margin ||
                         _pointer.x > _size.x + margin || _pointer.y > _size.y + margin)) {
          pane.torn = true;
        }
      }
      if (dock != nullptr && dock->ready) {
        // A pane over a dock space shows where it would go. Released there, it docks.
        if (bar.pressed) {
          dock->cancelled = false;
        }
        if (bar.held) {
          if (_escape_seen) {
            dock->cancelled = true;
          }
          _dock_hover(*dock);
        }
        if (bar.released) {
          if (!pane.torn && !dock->cancelled && dock->armed.where != dock::zone::none &&
              dock::same_target(_dock_find(*dock, dock->armed), dock->armed) && dock->tree.dock(pane_id, dock->armed)) {
            if (dock->armed.where != dock::zone::center) {
              dock->maximized = 0U;
            }
            dock->drop = {};
            _delivered = true;
          }
          dock->armed = {};
          dock->pending = {};
          dock->cancelled = false;
        }
      }
      // Resizing: the corner grip. The size starts from what the pane is now.
      constexpr auto smallest = vec2{80.0F, 48.0F};
      auto const biggest = vec2{std::max(smallest.x, _size.x), std::max(smallest.y, _size.y)};
      for (auto const* handle : {&grip, &edge_right, &edge_bottom, &edge_left, &edge_top}) {
        if (handle->pressed) {
          pane.grab_size = current;
          pane.grab = pane.position;
        }
      }
      if (grip.held) {
        pane.size = {std::clamp(pane.grab_size.x + grip.drag.x, smallest.x, biggest.x),
                     std::clamp(pane.grab_size.y + grip.drag.y, smallest.y, biggest.y)};
      }
      // An edge sets one size. The left and top edges move the pane too, so
      // that the opposite edge stays where it is.
      if (edge_right.held) {
        pane.size.x = std::clamp(pane.grab_size.x + edge_right.drag.x, smallest.x, biggest.x);
      }
      if (edge_bottom.held) {
        pane.size.y = std::clamp(pane.grab_size.y + edge_bottom.drag.y, smallest.y, biggest.y);
      }
      if (edge_left.held) {
        pane.size.x = std::clamp(pane.grab_size.x - edge_left.drag.x, smallest.x, biggest.x);
        pane.position.x = pane.grab.x + (pane.grab_size.x - pane.size.x);
      }
      if (edge_top.held) {
        pane.size.y = std::clamp(pane.grab_size.y - edge_top.drag.y, smallest.y, biggest.y);
        pane.position.y = pane.grab.y + (pane.grab_size.y - pane.size.y);
      }
      // Stay inside the surface. The size of the last frame is the best
      // estimate of the size now.
      auto const w = pane.size.x > 0.0F ? pane.size.x : current.x;
      auto const h = pane.size.y > 0.0F && !folding ? pane.size.y : current.y;
      if (_size.x > 0.0F && _size.y > 0.0F) {
        pane.position.x = std::clamp(pane.position.x, 0.0F, std::max(0.0F, _size.x - w));
        pane.position.y = std::clamp(pane.position.y, 0.0F, std::max(0.0F, _size.y - h));
      }
    }
    // The size the user set, else the size of the options, else the content.
    auto const wanted = vec2{pane.size.x > 0.0F ? pane.size.x : options.size.x,
                             pane.size.y > 0.0F ? pane.size.y : options.size.y};
    node_options outer{.id = id,
                       .width = wanted.x > 0.0F ? px(wanted.x) : (folding && current.x > 0.0F ? px(current.x) : fit()),
                       .height = wanted.y > 0.0F && !folding ? px(wanted.y) : fit(),
                       .clip = wanted.x > 0.0F || wanted.y > 0.0F,  // content does not leave a set size
                       .floating = true,
                       .offset = pane.position,
                       .layout_motion = motion::none,
                       .shadow = _t().shadow,
                       .z = pane.z,
                       .raise_on_press = true};
    _panel_defaults(outer);
    auto const frame = _scope(outer, axis::column);
    _pane_nodes.push_back({pane_id, static_cast<std::int32_t>(_open.back())});
    if (!chrome) {
      box({.id = "bar",
           .width = grow(),
           .height = px(14.0F),
           .fill = _t().border,
           .radius = 5.0F,
           .interactive = true,
           .layout_motion = motion::none,
           .cursor = cursor_shape::move,
           .keeps_focus = true});
    } else {
      node_options bar_options;
      bar_options.id = "bar";
      bar_options.width = grow();
      bar_options.height = px(bar_height);
      bar_options.padding = edges{_t().spacing * 0.75F, 0.0F};
      bar_options.gap = _t().spacing * 0.5F;
      bar_options.align_items = alignment::center;
      bar_options.fill = _t().border;
      bar_options.radius = 5.0F;
      bar_options.interactive = true;
      bar_options.layout_motion = motion::none;
      bar_options.cursor = cursor_shape::move;
      bar_options.keeps_focus = true;
      auto const bar_scope = _scope(bar_options, axis::row);
      if (!options.title.empty()) {
        box({.id = "title",
             .layout_motion = motion::none,
             .text = text_style{.content = options.title, .tint = with_alpha_scaled(_t().text, 0.85F)}});
      }
      box({.id = "spacer", .width = grow(), .layout_motion = motion::none});
      auto const side = std::max(0.0F, bar_height - 6.0F);
      auto const hot = _t().widget;
      auto const button = [&](char const* name, bool on, char const* glyph) {
        if (!on) {
          return;
        }
        node_options b;
        b.id = name;
        b.width = px(side);
        b.height = px(side);
        b.fill_hot = hot;
        b.fill_active = hot;
        b.radius = 4.0F;
        b.interactive = true;
        b.layout_motion = motion::none;
        b.cursor = cursor_shape::hand;
        b.focusable = true;
        b.text = text_style{.content = glyph, .tint = _t().text};
        box(b);
      };
      button("collapse", collapsible, pane.collapsed ? "+" : "-");
      button("close", closable, "x");
    }
    auto const room = vec2{std::max(1.0F, wanted.x - outer.padding.left - outer.padding.right),
                           std::max(1.0F, wanted.y - outer.padding.top - outer.padding.bottom - bar_height - outer.gap)};
    auto const fixed_body = options.scroll && wanted.x > 0.0F && wanted.y > 0.0F;
    auto const declare_body = [&] {
      if (fixed_body) {
        auto const seed = _seed();  // the body keeps its ids: the region is not a level of the ids
        scroll("pane scroll", scroll_options{.horizontal = true}, {.width = px(room.x), .height = px(room.y)}, [&] {
          _push_key(seed);
          declare();
          pop_id();
        });
      } else {
        declare();
      }
    };
    if (!collapsible) {
      declare_body();
    } else if (fold > 0.0F || !pane.collapsed) {
      // The body is in a frame that is as high as `fold` of its height while it
      // moves; it keeps its ids. Not declared when the pane is folded.
      auto const seed = _seed();
      auto const frame_id = hash_id("fold frame", pane_id);
      auto const* known = _target_rect(hash_id("fold content", frame_id));
      auto const full = fixed_body ? room.y : (known != nullptr ? known->h : 0.0F);
      node_options folder;
      folder.id = "fold frame";
      folder.width = wanted.x > 0.0F ? grow() : fit();
      folder.height = folding ? px(full * fold) : fit();
      folder.clip = folding;
      folder.layout_motion = motion::none;
      auto const folder_scope = _scope(folder, axis::column);
      auto const content_scope = _scope({.id = "fold content", .width = wanted.x > 0.0F ? grow() : fit(), .height = fit()},
                                        axis::column);
      _push_key(seed);
      declare_body();
      pop_id();
    }
    if (resizable && !folding && !pane.collapsed && current.x > 0.0F && current.y > 0.0F) {
      // The edges are thin strips along the sides of the pane, in its padding
      // (an invisible node that takes the pointer). The grip sits in the
      // bottom right corner. A floating node is placed from the inner corner
      // of its parent.
      auto const pad = outer.padding;
      auto const handle = [&](char const* name, vec2 offset, vec2 size, cursor_shape shape) {
        return node_options{.id = name,
                            .width = px(std::max(0.0F, size.x)),
                            .height = px(std::max(0.0F, size.y)),
                            .floating = true,
                            .offset = offset,
                            .interactive = true,
                            .layout_motion = motion::none,
                            .keep_inside = false,
                            .drives_layout = true,
                            .cursor = shape,
                            .keeps_focus = true};
      };
      constexpr auto thickness = 6.0F;
      box(handle("edge_r", {current.x - thickness - pad.left, thickness - pad.top},
            {thickness, current.y - thickness - 17.0F}, cursor_shape::resize_h));
      box(handle("edge_b", {thickness - pad.left, current.y - thickness - pad.top},
            {current.x - thickness - 17.0F, thickness}, cursor_shape::resize_v));
      box(handle("edge_l", {-pad.left, thickness - pad.top}, {thickness, current.y - 2.0F * thickness},
            cursor_shape::resize_h));
      box(handle("edge_t", {thickness - pad.left, -pad.top}, {current.x - 2.0F * thickness, thickness},
            cursor_shape::resize_v));
      auto grip_node = handle("grip", {current.x - 17.0F - pad.left, current.y - 17.0F - pad.top}, {14.0F, 14.0F},
                              cursor_shape::resize_diagonal);
      grip_node.fill = _t().border;
      grip_node.radius = 4.0F;
      box(grip_node);
    }
  }

  // Where the floating children of the open node start (its inner corner), as
  // the last frame placed it.
  [[nodiscard]] vec2 _dock_origin(_dock_space const& space) const;

  // A window with `.dock`: a tab body when it is in the tree, a pane (that
  // docks when dropped on the space) when it is not.
  template <typename body>
  void _dock_panel(std::string_view id, window_options const& options, body&& declare, bool tearable) {
    auto& space = *_dock_current;
    auto const& style = *options.dock;
    if (style.open != nullptr && !*style.open) {
      return;
    }
    auto const panel = id_of(id);
    auto const title = !style.title.empty() ? style.title : (!options.title.empty() ? std::string_view{options.title} : id);
    space.declared.push_back({panel, std::string{title}, style.open});
    if (style.start_docked && !space.tree.contains(panel)) {
      auto& pane = _panes[panel];
      if (!pane.placed) {
        pane.placed = true;
        pane.position = options.at;
        space.tree.dock(panel, 0U, dock::zone::center);
      }
    }
    if (!space.tree.contains(panel)) {
      _pane(id, options, [&] { _call(declare, *this); }, tearable, &space);
      return;
    }
    if (!space.ready) {
      return;
    }
    // Only the body of the active tab is declared. The others fade out as
    // ghosts, and come back when their tab is chosen.
    for (auto const& group : space.layout.groups) {
      if (std::find(group.panels.begin(), group.panels.end(), panel) == group.panels.end()) {
        continue;
      }
      if (group.panels[std::min(group.active, group.panels.size() - 1U)] != panel) {
        return;
      }
      auto const body_area = rect{group.area.x, group.area.y + space.tab_height, group.area.w,
                                  std::max(0.0F, group.area.h - space.tab_height)};
      auto const origin = _dock_origin(space);
      auto const inner = _scope({.id = id,
                                 .width = px(body_area.w),
                                 .height = px(body_area.h),
                                 .padding = _t().padding,
                                 .gap = _t().spacing,
                                 .clip = true,
                                 .floating = true,
                                 .offset = {body_area.x - origin.x, body_area.y - origin.y},
                                 .layout_motion = group.floating ? motion::none : motion::smooth,
                                 .keep_inside = false,
                                 .z = _dock_z(space, group)},
                                axis::column);
      if (options.scroll) {
        auto const seed = _seed();
        scroll("pane scroll", scroll_options{.horizontal = true},
               {.width = px(std::max(1.0F, body_area.w - 2.0F * _t().padding)),
                .height = px(std::max(1.0F, body_area.h - 2.0F * _t().padding))},
               [&] {
                 _push_key(seed);
                 _call(declare, *this);
                 pop_id();
               });
      } else {
        _call(declare, *this);
      }
      return;
    }
  }

  // What a shared panel keeps in a window, by node id: the text fields, the
  // scroll regions and the focus. It goes with the panel to the next window.
  // A shared panel that was docked here is this window's now.
  void _lend_to_here(id_type panel, _dock_space const& space, id_type local);

  // The panels of other windows that this space has (or has as panes).
  void _host_lent(_dock_space& space);

  // A card dropped on this window where nothing docks comes back as a pane at
  // the pointer (its bar under it), in the space it came from, or in the first
  // space of this window for a panel of another window. The card is gone then.
  [[nodiscard]] bool _foreign_inside_window() const noexcept;

  [[nodiscard]] bool _foreign_as_pane();

  // May the card that is dragged over this window dock in `space`?
  [[nodiscard]] bool _foreign_accepts(_dock_space const& space) const;

  // Is `panel` the same as `ancestor`, or declared in the body of it (at any depth)?
  [[nodiscard]] bool _inside_panel(id_type panel, id_type ancestor) const;

  [[nodiscard]] dock_theme const& _dock_look() const;

  // The pointer for the drop targets: the pointer of the window, or where a
  // card of another window is (`foreign_drag`).
  [[nodiscard]] vec2 _dock_point() const noexcept;

  // The target at the pointer. `held` gives the hysteresis.
  [[nodiscard]] dock::drop_target _dock_find(_dock_space const& space, dock::drop_target const& held) const;

  // A held pane is over the space: the target under it, and what has been
  // there for the dwell is `drop` (the preview, and what a release takes).
  void _dock_hover(_dock_space& space);

  // One group fills the space while it is maximized (the others fade out as
  // ghosts); the mark is dropped when its group is gone.
  void _dock_maximize(_dock_space& space);

  void _dock_toggle_maximize(_dock_space& space, std::uint32_t node);

  // The backgrounds of the groups, under the panels.
  // The stacking of a floating group: a number from the counter that the panes
  // use, so a pane can be over it and it can be over a pane. A group that has
  // none yet gets one in the order of the tree.
  [[nodiscard]] int _dock_z(_dock_space const& space, dock::group_box const& group) const;

  void _dock_float_z(_dock_space& space);

  void _dock_groups(_dock_space& space);

  // Distance from a point to a rectangle (zero inside).
  [[nodiscard]] static float _distance_to(rect r, vec2 p) noexcept;

  // The tab bars. A tab selects on press. Dragged along its bar it moves in
  // the tab order (a marker shows the slot, the tabs shift with their springs;
  // released, it stays there); dragged away from the bar, the panel becomes a
  // pane that the pointer keeps holding. The line under the active tab moves
  // to the tab that is chosen, with a spring. A double click maximizes.
  void _dock_tabs(_dock_space& space);

  // The menu of the tabs of one group that do not fit its bar: every tab, the
  // active one marked. A choice makes the tab the active one.
  void _dock_overflow_menu(_dock_space& space);

  [[nodiscard]] static _dock_panel_info const* _dock_info(_dock_space const& space, dock::panel_id panel) noexcept;

  // The panel of a tab that is dragged out becomes a pane under the pointer,
  // and the pane bar takes over the press that the tab holds.
  void _dock_pull_out(_dock_space& space, dock::panel_id panel);

  // The grips of the floating groups (bottom right corner): they set the size.
  void _dock_float_grips(_dock_space& space);

  [[nodiscard]] static vec2 _dock_float_least() noexcept { return dock::layout_options{}.float_min; }

  // A tab dragged out with Shift becomes a floating group under the pointer
  // (its bar under it). The bar of the group takes over the press in the next
  // pass (the group is not in the layout yet).
  void _dock_pull_out_float(_dock_space& space, dock::panel_id panel, rect from);

  // The dividers between the groups. They are splitters on the ratio.
  void _dock_dividers(_dock_space& space);

  // Where a pane would dock. It is always declared; it is shown while a pane
  // has stayed over a target for the dwell, and moves from target to target
  // with the springs of the layout. While it waits it is already where the
  // target is (hidden), so it fades in place instead of sliding in.
  void _dock_preview(_dock_space& space);

  void _panel_defaults(node_options& o) const;

  void _control_defaults(node_options& o, float width, float height) const;

  // Frame steps -----------------------------------------------------------------

  void _begin(double time, vec2 size, scale_factor scale);

  template <typename callable>
  void _run(bool live, callable& declare) {
    _live = live;
    if (live) {
      _shortcut_regs.clear();
      _debug.active = false;
      _debug.panel_first = _debug.panel_last = 0;
    }
    _popup_ids.clear();
    _modal_count = 0U;
    _hover_count = 0;
    _paints.clear();
    _gradients.clear();
    _nodes.clear();
    _info.clear();
    _cur = 0;
    _styles_used = 0;
    _panel_ranges.clear();
    _virtual_nodes = 0;
    _open.clear();
    _keys.clear();
    _aux.clear();
    _limiters.clear();
    _pane_nodes.clear();
    _fitted.clear();
#if !defined(NDEBUG) || defined(MM_UI_CHECK_IDS)
    _seen_ids.clear();
    if (live) {
      _duplicate_ids = false;
    }
#endif
    layout_node root;
    root.spec.direction = axis::stack;
    root.spec.width = px(_size.x);
    root.spec.height = px(_size.y);
    _nodes.push_back(root);
    _info.emplace_back().id = root_id;
    _open.push_back(0);
    if (live) {
      _layout_read = false;
    }
    declare();
    if (_open.size() == 1U) {
      _declare_tip();
    }
    while (_open.size() > 1U) {
      _misuse = true;
      _close();
    }
    if (!_keys.empty()) {
      _misuse = true;
      _keys.clear();
    }
    _info[0].subtree_end = static_cast<std::int32_t>(_nodes.size());
    _solver.solve(_nodes, {0.0F, 0.0F, _size.x, _size.y}, _scale_q, _fitted,
                  [this](std::int32_t index, float width) { return _fit_text(index, width); }, &_aux);
    // The solver keeps a pane inside its parent with the size that it has now.
    // The stored position follows, so the first frame of a pane (and a frame
    // where its content changed size) does not keep a position that was
    // clamped with the size of the frame before.
    for (auto const& [pane_id, index] : _pane_nodes) {
      auto const& node = _nodes[static_cast<std::size_t>(index)];
      auto const& parent = _nodes[static_cast<std::size_t>(node.parent)];
      auto const inner = vec2{parent.target.w - parent.spec.padding.horizontal(),
                              parent.target.h - parent.spec.padding.vertical()};
      if (inner.x > 0.0F && inner.y > 0.0F) {
        if (auto const found = _panes.find(pane_id); found != _panes.end()) {
          auto& position = found->second.position;
          position.x = std::clamp(position.x, 0.0F, std::max(0.0F, inner.x - node.target.w));
          position.y = std::clamp(position.y, 0.0F, std::max(0.0F, inner.y - node.target.h));
        }
      }
    }
    if (live) {
      _min_viewport = {};
      for (auto const& limiter : _limiters) {
        auto const wanted = layout_solver::natural_size(_nodes[static_cast<std::size_t>(limiter.node)], &_aux);
        _min_viewport.x = std::max(_min_viewport.x, wanted.x + 2.0F * limiter.padding);
        _min_viewport.y = std::max(_min_viewport.y, wanted.y + 2.0F * limiter.padding);
      }
    }
    if (!live || _layout_read) {
      _size_state_hints();
      for (std::size_t i = 1; i < _nodes.size(); ++i) {
        auto& state = _states.obtain(_info[i].id, _state_hints[i]);
        state.target = _nodes[i].target;
        state.has_target = true;
      }
    }
  }

  // A hot or pressed control moves toward the text colour: lighter in a dark
  // theme, darker in a light one.
  [[nodiscard]] color _lift(color c, float amount) const noexcept;

  // The layout inside the anchor `a`, solved again in the animated size of the
  // anchor. The nodes of its subtree are in a copy with their links moved to
  // start at 0, and the results are relative to the anchor.
  void _solve_anchor(std::size_t a);

  // exp() and the division are done once per frame for each kind of motion.
  struct _channel {
    spring_coeffs k{};
    bool instant{false};
  };

  [[nodiscard]] _channel _make_channel(float response,
                                       character c = character::settle) const noexcept;

  // Returns true if the spring still moves.
  [[nodiscard]] bool _step(spring& s, _channel const& channel, float epsilon,
                           bool snap) const noexcept;

  [[nodiscard]] bool _declared_now(id_type id) const;

  // How far a shadow reaches past its node (spread and offset, and one pixel).
  [[nodiscard]] static float _shadow_reach(shadow_style const& shadow) noexcept;

  void _size_state_hints();

  void _finish();

  // Hover text ------------------------------------------------------------------

  struct _hover_spec {
    std::int32_t node{0};
    id_type id{0};
    std::string text;
    float delay{0.5F};
    anchor_side side{anchor_side::bottom};
    bool on_focus{false};
  };

  struct _hover_area {
    std::int32_t node{0};
    id_type id{0};
    rect area;
    rect clip;
    std::size_t spec{0};
  };

  struct _tip_state {
    id_type node{0};
    double since{0.0};
    bool suppressed{false};
    bool shown{false};
    std::string text;
    float delay{0.5F};
    anchor_side side{anchor_side::bottom};
  };

  void _note_hover(std::int32_t node, id_type id, hover_text_style const& style);

  // Asks for a frame at the absolute time `at` (a delay that ends).
  void _wake_at(double at) noexcept;

  // Can the pointer, that is over `under` (0: nothing), see node `c`? Not when
  // something unrelated is on top of it.
  [[nodiscard]] bool _reaches(std::int32_t c, id_type under) const noexcept;

  void _update_tip();

  void _declare_tip();

  // Menus -------------------------------------------------------------------------

  struct _menu_entry {
    id_type id{0};
    bool sub{false};
    char32_t letter{0};
  };

  // What a menu remembers while it is open (by the id of its popup).
  struct _menu_level {
    std::uint64_t seen{0};
    id_type open_sub{0};  // the item whose submenu is open
    bool sub_flag{false};  // its popup's open flag
    id_type sub_popup{0};
    id_type last_hot{0};
    id_type hover_sub{0};
    double hover_since{0.0};
    double close_at{-1.0};
    vec2 aim{};  // the pointer, last seen on the item of the open submenu
  };

  struct _menu_bar_state {
    std::uint64_t seen{0};
    id_type open{0};
    bool flag{false};
    int move{0};
    id_type last_hot{0};
    std::vector<id_type> headers;
  };

  struct _menu_decl {
    id_type id{0};
    _menu_level* level{nullptr};
    bool* open{nullptr};
    bool is_sub{false};
    _menu_bar_state* bar{nullptr};
    menu_options options;
    std::vector<_menu_entry> items;
  };

  [[nodiscard]] static char32_t _fold_letter(char32_t c) noexcept;

  // A press that closed `popup` because it was outside is its own opener's
  // press: the opener decides.
  void _keep_popup(id_type popup) {
    std::erase(_popup_outside, popup);
  }

  void _menu_close_chain();

  template <typename body>
  void _menu_popup(std::string_view id, menu_options const& options, anchor_style const& anchor, bool* open,
                   bool is_sub, _menu_bar_state* bar, body& declare, bool hostable = false) {
    auto inner = [&](context& c) {
      auto const node = c._info[c._open.back()].id;
      auto& level = c._menu_levels[node];
      if (level.seen == 0U || level.seen + 1U < c._frame) {
        level = _menu_level{};
      }
      level.seen = c._frame;
      c._menu_stack.push_back({node, &level, open, is_sub, bar, options, {}});
      _call(declare, c);
      c._menu_finish();
      c._menu_stack.pop_back();
    };
    _popup(id,
           popup_options{.anchor = anchor,
                         .open = open,
                         .width = fit(std::isfinite(options.min_width) ? std::clamp(options.min_width, 0.0F, 1.0e5F) : 160.0F),
                         .padding = edges{_t().spacing * 0.5F},
                         .gap = 1.0F},
           inner, hostable && bar == nullptr);
  }

  // One row of a menu: the left slot (icon or check mark), the label, the
  // shortcut and, for a submenu, an arrow. Disabled: dim, not interactive.
  [[nodiscard]] interaction _menu_row(std::string_view name, menu_item_options const& item, bool sub);

  // The keys and the pointer for the menu that has just been declared.
  void _menu_finish();

  // Tree ---------------------------------------------------------------------------

  void _emit_text(_text_draw const& text, rect area, float visibility);

  void _emit_image(image_style const& style, rect area, float visibility);

  // Keys that were not popped in the node that closes (rare, out of line:
  // _close is inlined into every scope guard).
  [[gnu::noinline]] void _drop_keys() {
    while (!_keys.empty() && _keys.back().owner == _open.back()) {
      _misuse = true;
      _keys.pop_back();
    }
  }

  [[nodiscard]] bool _keys_open() const noexcept;

  [[nodiscard]] id_type _seed() const noexcept;

  void _push_key(id_type seed);

  [[nodiscard]] static id_type _mix(id_type seed, std::uint64_t key) noexcept;

  // The cache entry of a text node, with the plain layout up to date.
  _text_cache& _text_cache_of(id_type id, std::string_view content, float size);

  // After the solve: the layout of a node at the width it got. Returns the
  // content height the node should have.
  float _fit_text(std::int32_t index, float width);

  // The id the next node with these options gets, without counting it.
  [[nodiscard]] id_type _peek_id(node_options const& options) const;

  // Turns `options.anchor` into a floating node with a computed offset (from
  // the inner corner of the parent). Hidden while the place is not known: the
  // node, the target or the parent has no rectangle yet, or a value is not
  // finite.
  void _resolve_anchor(node_options& o, id_type id) const;

  // Where a floating node must be put (relative to the inner corner of the open
  // node) to start at the corner of the window. No value while the open node has
  // no rectangle yet.
  [[nodiscard]] std::optional<vec2> _window_origin() const;

  template <typename body>
  void _modal(std::string_view id, modal_options const& options, body& declare) {
    if (options.open != nullptr && !*options.open) {
      return;
    }
    node_options s;
    s.id = id;
    auto const scrim_id = _peek_id(s);
    auto const off = _disabled_depth > 0U;
    auto const scrim = _interaction(scrim_id, off);
    if (_live && options.open != nullptr && !off) {
      auto const escaped = std::find(_popup_escaped.begin(), _popup_escaped.end(), scrim_id) != _popup_escaped.end();
      if (escaped || (options.dismiss_on_scrim && scrim.clicked && _popup_outside.empty())) {
        *options.open = false;
        _delivered = true;
        return;
      }
    }
    auto const origin = _window_origin();
    s.width = px(_size.x);
    s.height = px(_size.y);
    s.justify = alignment::center;
    s.align_items = alignment::center;
    s.floating = true;
    s.offset = origin.value_or(vec2{});
    s.fill = with_alpha_scaled(_t().text, std::clamp(std::isfinite(options.scrim) ? options.scrim : 0.0F, 0.0F, 1.0F));
    s.interactive = true;
    s.visible = origin.has_value();
    s.layout_motion = motion::none;
    s.keep_inside = false;
    s.z = (1 << 19) + 8 + static_cast<int>(_modal_count++);
    s.keeps_focus = true;
    s.focus_scope = focus_scope_style{true, true};
    auto const scrim_scope = _scope(s, axis::column);
    _popup_ids.push_back(scrim_id);
    auto const sized = options.size.x > 0.0F || options.size.y > 0.0F;
    auto const wanted = vec2{std::min(std::max(0.0F, options.size.x), _size.x), std::min(std::max(0.0F, options.size.y), _size.y)};
    node_options p;
    p.id = "panel";
    p.width = wanted.x > 0.0F ? px(wanted.x) : fit();
    p.height = wanted.y > 0.0F ? px(wanted.y) : fit();
    p.clip = sized;
    p.interactive = true;
    p.shadow = _t().shadow;
    p.keeps_focus = true;
    _panel_defaults(p);
    auto const panel_scope = _scope(p, axis::column);
    auto const closable = options.closable && options.open != nullptr;
    auto const bar_height = std::max(14.0F, std::round(_t().control_height * 0.75F));
    auto const has_bar = !options.title.empty() || closable;
    if (has_bar) {
      node_options b;
      b.id = "bar";
      b.width = grow();
      b.height = px(bar_height);
      b.padding = edges{_t().spacing * 0.25F, 0.0F};
      b.gap = _t().spacing * 0.5F;
      b.align_items = alignment::center;
      auto const bar_scope = _scope(b, axis::row);
      if (!options.title.empty()) {
        box({.id = "title", .layout_motion = motion::none, .text = text_style{.content = options.title, .tint = _t().text}});
      }
      box({.id = "spacer", .width = grow(), .layout_motion = motion::none});
      if (closable) {
        auto const side = std::max(0.0F, bar_height - 2.0F);
        node_options c;
        c.width = px(side);
        c.height = px(side);
        c.radius = 4.0F;
        c.layout_motion = motion::none;
        c.cursor = cursor_shape::hand;
        c.text = text_style{.content = "x", .tint = _t().text};
        if (button("close", c).clicked && _live) {
          *options.open = false;
          _delivered = true;
        }
      }
    }
    if (sized) {
      auto const room = vec2{std::max(1.0F, wanted.x - p.padding.left - p.padding.right),
                             std::max(1.0F, wanted.y - p.padding.top - p.padding.bottom - (has_bar ? bar_height + p.gap : 0.0F))};
      auto const seed = _seed();
      scroll("body scroll", scroll_options{.horizontal = true},
             {.width = wanted.x > 0.0F ? px(room.x) : grow(), .height = wanted.y > 0.0F ? px(room.y) : grow()}, [&] {
               _push_key(seed);
               _call(declare, *this);
               pop_id();
             });
    } else {
      _call(declare, *this);
    }
  }

  template <typename body>
  void _popup(std::string_view id, popup_options const& options, body& declare, bool hostable) {
    node_options o{.id = id,
                   .width = options.width,
                   .height = options.height,
                   .padding = options.padding,
                   .gap = options.gap,
                   .shadow = _t().shadow,
                   .z = options.z,
                   .focus_scope = focus_scope_style{true, true},
                   .anchor = options.anchor};
    auto const node_id = _peek_id(o);
    if (_live && options.open != nullptr && *options.open && _popup_dismissed(node_id)) {
      *options.open = false;
    }
    if (options.open != nullptr && !*options.open) {
      return;
    }
    if (hostable && _popup_hook && _host_popup(node_id, id, options, declare)) {
      return;
    }
    _panel_defaults(o);
    auto const inner = _scope(o, axis::column);
    _popup_ids.push_back(node_id);
    _call(declare, *this);
  }

  // The popup in its own OS window: the panel is the whole window, so it has
  // no anchor, no shadow (the window would cut it) and no place of its own.
  template <typename body>
  void _popup_root(std::string_view id, popup_options const& options, body& declare) {
    node_options o{.id = id,
                   .width = options.width,
                   .height = options.height,
                   .padding = options.padding,
                   .gap = options.gap,
                   .focus_scope = focus_scope_style{true, true}};
    auto const node_id = _peek_id(o);
    if (_live && options.open != nullptr && *options.open && _popup_dismissed(node_id)) {
      *options.open = false;
    }
    if (options.open != nullptr && !*options.open) {
      return;
    }
    _panel_defaults(o);
    auto const inner = _scope(o, axis::column);
    _popup_ids.push_back(node_id);
    _call(declare, *this);
  }

  [[nodiscard]] std::optional<rect> _anchor_target(anchor_style const& style) const;

  template <typename body>
  bool _host_popup(id_type node_id, std::string_view id, popup_options const& options, body& declare) {
    std::function<void(context&)> const run = [&](context& other) { other._popup_root(id, options, declare); };
    return _host_os(node_id, options.anchor, options.open, false, run);
  }

  // True when the node is an OS window now. It becomes one when its place in
  // the window (from the size of the last frame) is not exact (see
  // anchor_placement::exact), and stays one while it is declared.
  bool _host_os(id_type node_id, anchor_style const& style, bool* open, bool tooltip,
                std::function<void(context&)> const& run);

  [[nodiscard]] bool _popup_dismissed(id_type id) const;

  // Plots: state and drawing ---------------------------------------------------------
  struct _plot_state {
    std::vector<plot_series> series;
    std::vector<plot_marker> marks;
    plot_probe probe;
    plot_view from{};
    plot_view to{};
    plot_view shown{};
    spring blend;  // 0 at `from`, 1 at `to`
    std::uint64_t stepped{~std::uint64_t{0}};
    std::uint64_t used{0};
    bool known{false};
    bool user_view{false};  // the user moved the view: the data is not followed
    bool zoom_enabled{false};
    double wheel{0.0};    // notches: both axes (or the axis that the pointer is not on the strip of)
    double wheel_x{0.0};  // Shift: x only
    double wheel_y{0.0};  // Ctrl: y only
    vec2 wheel_at{};
    vec2 last_pointer{};
    bool dragging{false};
    int drag_mode{0};  // 0 both axes, 1 x only (the strip under the plot), 2 y only (the strip at the left)
    double last_click{-1.0e9};
    std::vector<std::pair<double, double>> points;  // scratch of the painter
    std::deque<plot_ring> rings;                    // the ring series of the plot
    std::deque<std::vector<double>> store;          // data that the frame made itself (histograms): per plot, so a second plot does not free it
    std::vector<char> hidden;                       // by series number: hidden by a click on the legend
    std::vector<std::pair<double, double>> ranges;  // by series number: the colour range of a heatmap
    heat_grid grid;                                 // scratch of the heatmap painter
    std::uint64_t seen_x{0};                        // the last link stamp that this plot took or made
    std::uint64_t seen_y{0};
    plot_corner legend_corner{plot_corner::top_right};
  };

  // The view of a link name, one for x and one for y: set by the plot that the user moved.
  struct _plot_link {
    double lo{0.0};
    double hi{1.0};
    std::uint64_t stamp{0};
    bool snap{false};  // the change was a drag: followers do not use the spring
    std::uint64_t used{0};
  };
  std::unordered_map<id_type, _plot_link> _plot_links;

  [[nodiscard]] static double _plot_tx(bool log, double v) noexcept;

  // The view that holds the data (in the axis units: log10 on a log axis).
  [[nodiscard]] plot_view _plot_fit(_plot_state const& state, plot_options const& o) const;

  [[nodiscard]] color _plot_colour(std::size_t index) const;

  [[nodiscard]] bool _plot_light() const noexcept;
  // Rise and fall of a candle: from the palette that fits the theme.
  [[nodiscard]] std::pair<color, color> _plot_up_down() const noexcept;
  // The default colour scale of a heatmap, low to high.
  [[nodiscard]] std::array<color, 4> _plot_ramp() const noexcept;

  [[nodiscard]] float _plot_text_width(std::string_view text, float size) const;

  // The top left of a box of `w` x `h` in the corner `place` of `inner` (4 units from the edges).
  [[nodiscard]] static vec2 _plot_corner_at(plot_place place, rect inner, float w, float h) noexcept;
  [[nodiscard]] static plot_place _plot_place_of(plot_corner c) noexcept;
  [[nodiscard]] static unsigned _plot_corner_index(plot_place p) noexcept;
  [[nodiscard]] static bool _plot_is_corner(plot_place p) noexcept;

  bool _plot_node(std::string_view name, id_type id, _plot_state& state, plot_options const& o_in, node_options box_options);

  // The theme in force at this point of the declaration: `theme`, or the
  // innermost override on top of it.
  [[nodiscard]] ui::theme const& _t() const noexcept;
  [[nodiscard]] ui::theme const& _theme_of(std::uint32_t ref) const noexcept;

  template <typename source>
  [[nodiscard]] static bool _has_style(source const& s) noexcept {
    return
#define MM_UI_STYLE_ANY(name, field, type) s.name.has_value() |
      (MM_UI_STYLE_FIELDS(MM_UI_STYLE_ANY) false);
  }

  template <typename source>
  void _push_style(source const& s) {
    if (_styles_used == _styles.size()) {
      _styles.emplace_back();
    }
    auto& slot = _styles[_styles_used];
    slot.value = _t();
    slot.prev = _cur;
#define MM_UI_STYLE_SET(name, field, type) \
  if (s.name) {                            \
    slot.value.field = *s.name;            \
  }
    MM_UI_STYLE_FIELDS(MM_UI_STYLE_SET)
    ++_styles_used;
    _cur = _styles_used;
  }

  void _pop_style() noexcept;

  static void _strip_style(node_options& o) noexcept;

  // Held by a control for the whole call: the overrides of its options apply
  // to everything it reads and declares. The overrides are taken out of the
  // options, so the node itself does not push them again.
  class _style_guard {
  public:
    _style_guard() noexcept = default;
    explicit _style_guard(context* owner) noexcept : _owner{owner} {}
    _style_guard(_style_guard const&) = delete;
    _style_guard& operator=(_style_guard const&) = delete;
    _style_guard(_style_guard&& other) noexcept;
    _style_guard& operator=(_style_guard&&) = delete;
    ~_style_guard();

  private:
    context* _owner{nullptr};
  };

  [[nodiscard]] _style_guard _own_style(node_options& o);

  void _apply_disabled(node_options& o) const;

  [[nodiscard]] scope _scope(node_options const& options, axis direction);

  [[nodiscard]] [[gnu::noinline]] scope _scope_special(node_options const& options, axis direction) {
    if (_has_style(options)) {
      auto resolved = options;
      _strip_style(resolved);
      _push_style(options);
      auto made = _scope(resolved, direction);
      _info[_open.back()].owns_style = true;
      return made;
    }
    auto resolved = options;
    _apply_disabled(resolved);
    auto made = _scope_core(resolved, direction);
    if (options.disabled) {
      _info[_open.back()].owns_disabled = true;
      ++_disabled_depth;
    }
    return made;
  }

  [[nodiscard]] scope _scope_core(node_options const& options, axis direction);

  void _add_ext(layout_node& node, node_options const& options);

  void _close();

  // Text fields -------------------------------------------------------------------

  // What the last edit was: typing (or Backspace) in a row is one undo step.
  enum class _edit_kind : std::uint8_t { none, typed, backspace, erase, other };

  struct _text_snapshot {
    std::string value;
    std::size_t caret{0};
    std::size_t anchor{0};
  };

  struct _text_state {
    id_type panel{0};       // the shared panel whose body declared the field (moves with it)
    std::size_t caret{0};   // byte offset
    std::size_t anchor{0};  // the other end of the selection (the caret: none)
    float scroll{0.0F};     // how far the text is moved to the left
    double activity{0.0};   // the last time the caret moved: it shows solid then
    bool focused{false};
    _edit_kind last{_edit_kind::none};
    std::vector<_text_snapshot> undo;
    std::vector<_text_snapshot> redo;
    // Text area only.
    bool upstream{false};       // the caret is drawn at the end of the wrapped line before it
    float goal_x{-1.0F};        // the column that Up and Down keep (negative: none)
    std::size_t seen_caret{~std::size_t{0}};  // the caret the view was last moved to show
    std::string preedit;        // the text an input method composes
    std::int32_t preedit_start{0};
    std::int32_t preedit_length{0};
    std::shared_ptr<text_layout const> cache;
    std::shared_ptr<std::vector<visual_line> const> cache_lines;
    std::string cache_text;
    float cache_size{0.0F};
    float cache_width{0.0F};
    std::uint64_t cache_version{0};
  };

  struct _handoff {
    std::unordered_map<id_type, _text_state> texts;
    std::unordered_map<id_type, _scroll_state> scrolls;
    std::unordered_map<id_type, _dock_space> docks;
    id_type focus{0};
    bool ring{false};
  };

  struct _panel_range {
    id_type panel;
    std::size_t first;
    std::size_t last;
  };
  class _panel_guard {
  public:
    _panel_guard(_panel_guard const&) = delete;
    _panel_guard& operator=(_panel_guard const&) = delete;
    _panel_guard(_panel_guard&&) = delete;
    _panel_guard& operator=(_panel_guard&&) = delete;
    ~_panel_guard();

  private:
    friend class context;
    _panel_guard(context& owner, id_type panel) noexcept;
    context& _owner;
    id_type _panel;
    id_type _previous;
    std::size_t _first;
  };

  void _tag_panel(_text_state& state) const noexcept;
  void _tag_panel(_scroll_state& state) const noexcept;

  // The body of a shared panel starts here. When the context that had the
  // panel before is another one, its state for the panel moves here.
  [[nodiscard]] _panel_guard _enter_panel(id_type panel);

  void _take_panel(id_type panel, _handoff& out);

  void _put_panel(_handoff& in);

  // Keys and text for the node that had the focus when they came.
  struct _edit_event {
    id_type target{0};
    key code{key::unknown};
    modifiers mods{};
    bool repeat{false};
    char32_t codepoint{0};
    bool is_text{false};
    bool is_preedit{false};  // an input method composes `preedit` (empty: it ended)
    std::string preedit{};
    std::int32_t preedit_start{0};
    std::int32_t preedit_length{0};
  };

  static constexpr std::size_t _undo_steps = 100;
  static constexpr std::size_t _undo_bytes = 1U << 16U;  // a longer value has no undo

  // How many more code points can be typed at the caret (replacing the
  // selection) under `rules.max_length`.
  [[nodiscard]] static std::size_t _text_room(text_rules const& rules, std::string_view value,
                                              _text_state const& state) noexcept;

  void _text_touch(_text_state& state) const noexcept;

  [[nodiscard]] static bool _text_insertable(char32_t cp) noexcept;

  // Pasted text: bad UTF-8 becomes U+FFFD, line breaks and tabs become spaces,
  // other control characters are dropped.
  [[nodiscard]] static std::string _text_clean(std::string_view text);

  // What a text area allows to be inserted.
  struct _edit_policy {
    bool multiline{false};
    int tab_width{4};
    std::size_t max_length{0};
    std::function<bool(char32_t)> const* filter{nullptr};
  };

  [[nodiscard]] static std::size_t _count_points(std::string_view text) noexcept;

  // The text that may go in place of [low, high) of `value`: bad UTF-8 is
  // U+FFFD, CR LF and CR are one line break (a space when the area is single
  // line), a tab is `tab_width` spaces, other controls are dropped, the filter
  // is applied, and no more code points than `max_length` leaves room for.
  [[nodiscard]] static std::string _text_prepare(std::string_view text, _edit_policy const& policy,
                                                 std::string_view value, std::size_t low, std::size_t high);

  void _text_record(_text_state& state, std::string const& value, _edit_kind kind) const;

  // Replaces [low, high) and puts the caret after the new text. True if the
  // value changed.
  [[nodiscard]] bool _text_replace(_text_state& state, std::string& value, std::size_t low, std::size_t high,
                                   std::string_view with, _edit_kind kind) const;

  [[nodiscard]] bool _text_step(_text_state& state, std::string& value, bool redo) const;

  void _clipboard_write(std::string_view text);

  [[nodiscard]] std::string _clipboard_read() const {
    return _clipboard_get ? _clipboard_get() : _clipboard_text;
  }

  void _text_key(_text_state& state, std::string& value, _edit_event const& input, bool& changed,
                 bool& submitted, text_rules const& rules, _edit_policy const* policy = nullptr);

  // Focus ------------------------------------------------------------------------

  // After the frame: the order of Tab (the focusable nodes in declaration
  // order), the focus scopes, a focus on a node that is not there any more is
  // dropped, and the chain of the focused node up to the root.
  void _update_focus();

  [[nodiscard]] _focus_entry const* _find_focusable(id_type id) const noexcept;

  // No scope: everything is in. Otherwise only the nodes of the active scope.
  [[nodiscard]] bool _in_active_scope(std::size_t index) const noexcept;

  // The focus is on the node `ancestor` or in its subtree, as of the last frame.
  [[nodiscard]] bool _focus_in(id_type ancestor) const noexcept;

  [[nodiscard]] key_use _focus_uses() const noexcept;

  // The arrow key moves the focus to the nearest focusable node on that side
  // of the focused one (in the active scope), by the rectangles as presented.
  // The cost is the gap along the direction plus twice the gap across it;
  // then the distance of the centres across, then the order of declaration.
  void _navigate(key code);

  // Page Up / Page Down for what does not use them: the scroll region around
  // the focused node (the nearest one that can move that way), else the one
  // under the pointer. `direction` is +1 for Page Down.
  void _scroll_page(float direction, bool sideways = false);

  // How many steps a held key makes: 1, then more the longer it is held.
  [[nodiscard]] int _hold_factor(double held) const noexcept;

  // Input -------------------------------------------------------------------------

  // Sets a widget value to `next` if it differs; true if it did, and the
  // frame then gets a settle pass.
  [[nodiscard]] bool _deliver(float& value, float next) noexcept;

  static void _focusable_control(node_options& options, std::string_view name) noexcept;

  [[nodiscard]] _hit _hit_test(vec2 p) const noexcept;

  [[nodiscard]] rect _presented(id_type id) const;

  void _process_events();

  // The wheel goes to the topmost scroll region under the pointer that can
  // still move that way: a list at its end hands the wheel to its parent.
  void _on_wheel(vec2 delta, modifiers mods = {}, double time = 0.0);

  // Gives `rest` to the regions of `chain`, the topmost first. True when
  // nothing is left of it.
  bool _wheel_chain(std::vector<id_type> const& chain, vec2& rest, double time);

  // The keys of a focused region (`keyed`): arrows step, Home and End go to
  // the ends, Shift makes Home, End and the pages sideways. True: taken.
  [[nodiscard]] bool _scroll_key(key_changed const& pressed);

  // Losing the window focus: a held button is released (the release may go to
  // another window), and a held key is not held any more.
  void _on_window_focus(bool focused);

  // Does the focused node take this key for itself? A text node takes every key
  // without Ctrl, Alt or Super (not Escape, not F1 to F12, Tab only with
  // `key_use::tab`); other nodes take Enter and Space (activation), the arrows
  // and pages they declare, Home and End. With Ctrl, Alt or Super the key
  // belongs to shortcuts.
  [[nodiscard]] bool _focus_claims(chord const& what) const noexcept;

  [[nodiscard]] bool _focus_chain_has(id_type focus, id_type ancestor) const noexcept;

  // Records a key press for the shortcuts. True when a shortcut declared in
  // the last frame has this chord (and the focused node does not claim it):
  // the key is then not given to the focus, Tab, the arrows and the like.
  [[nodiscard]] bool _note_key_press(key_changed const& pressed);

  [[nodiscard]] double _debug_now() const;

  void _debug_panel();

  // The numbers of this frame, the hovered node and the outlines. Runs at the
  // end of `_finish`, only while the overlay is shown.
  void _debug_finish();

  bool _shortcut_fire(chord const& what, shortcut_scope where, bool enabled, bool repeat, bool from_menu);

  void _on_key(key_changed const& pressed, double time);

  // A press that hit `under` (0: nothing): the popups of the last pass that do
  // not contain that node were pressed outside.
  void _note_popup_press(id_type under);

  void _on_button(pointer_button_changed const& change, double time);

  // Is a node with these options disabled (by its own flag or by an enclosing
  // one)? A widget asks before it reads its events: the node itself is
  // declared later, and the events of the frame that disables it still come
  // from the frame before.
  [[nodiscard]] bool _off(node_options const& options) const noexcept {
    return options.disabled || _disabled_depth > 0;
  }

  [[nodiscard]] interaction _interaction(id_type id, bool off = false);

  // State -------------------------------------------------------------------------

  std::vector<timed_event> _queue;
  std::vector<layout_node> _nodes;
  std::vector<_node_info> _info;
  std::vector<std::uint32_t> _state_hints;  // by node position: its index in the state pool last frame
  std::vector<std::size_t> _open;
  std::vector<_key_level> _keys;
  layout_solver _solver;
  layout_aux _aux;
  _state_table _states;
  std::vector<_hit_entry> _hits;
  std::vector<_result> _results;
  std::vector<_snapshot_item> _snapshot;
  std::vector<_snapshot_item> _snapshot_next;
  std::vector<_ghost> _ghosts;
  std::size_t _signature_count{0};
  std::uint64_t _signature_sum{0};
  std::uint64_t _signature_xor{0};
  std::vector<_emit_item> _emit_items;
  std::vector<std::int32_t> _emit_late;
  std::vector<_emit_step> _emit_stack;
  std::vector<std::int32_t> _emit_kids;
  std::vector<rect> _presented_rects;
  id_type _raise_request{0};
  int _z_counter{0};
  id_type _focus{0};
  id_type _focus_panel{0};  // the shared panel that holds the focus (as of the last frame), else 0
  id_type _panel_now{0};    // the shared panel whose body is being declared
  std::vector<_panel_range> _panel_ranges;  // the nodes of each panel body in this pass
  bool _focus_visible{false};  // the ring shows after the keyboard was used, not after a click
  std::vector<_focus_entry> _focus_order;
  std::vector<id_type> _tab;
  std::vector<std::size_t> _scope_nodes;   // nodes with a focus scope, in declaration order
  std::vector<_scope_entry> _scope_stack;  // the scopes that are there, oldest first
  std::size_t _scope_first{0};             // the active scope: the nodes [first, last)
  std::size_t _scope_last{0};
  id_type _scope_active{0};
  std::vector<id_type> _focus_chain;       // the focused node, then its parents
  bool _window_focused{true};
  key _hold_key{key::unknown};             // the arrow key that is held
  double _hold_start{0.0};
  std::u32string _typed;
  std::vector<std::int32_t> _anchors;
  std::vector<layout_node> _anchor_copy;
  std::vector<rect> _anchor_rects;
  std::size_t _solved_anchor{0};
  std::vector<_limiter> _limiters;
  std::vector<std::pair<id_type, std::int32_t>> _pane_nodes;  // the panes of this pass and their nodes
  std::vector<std::int32_t> _fitted;  // nodes whose text depends on their width
  std::unordered_map<id_type, _text_cache> _text_caches;
  std::unordered_map<id_type, _pane_state> _panes;
  struct _foreign_drag {
    id_type pane{0};
    vec2 point{};
  };
  _foreign_drag _foreign;
  id_type _card_drag{0};
  std::unordered_map<id_type, _dock_space> _docks;
  shared_state* _shared{nullptr};
  _dock_space* _dock_current{nullptr};  // the space whose body is being declared
  std::unordered_map<id_type, float> _grabs;  // value of a splitter when it was pressed
  std::unordered_map<id_type, _scroll_state> _scrolls;
  std::unordered_map<id_type, _text_state> _texts;
  std::vector<_edit_event> _edit_events;
  struct _key_press {
    chord what;
    bool repeat{false};
    id_type focus{0};      // the focus when the key came
    bool claimed{false};   // the focused node takes the key (see `_focus_claims`)
    bool consumed{false};  // a shortcut has used it (it is not used twice)
  };
  std::vector<_key_press> _key_presses;  // the key presses of this frame, in order
  struct _shortcut_reg {
    std::uint32_t code{0};
    shortcut_scope scope{shortcut_scope::window};
    id_type node{0};
    bool from_menu{false};
  };
  std::vector<_shortcut_reg> _shortcut_regs;  // declared in the last live pass
  std::vector<_shortcut_reg> _shortcut_regs_prev;  // the same, as it was at the start of this frame
  struct _pass_record {
    bool dry{false};
    bool settled{false};
  };
  _pass_record _passes;  // of the last frame
  struct _debug_state {
    bool started{false};
    bool visible{false};
    bool active{false};  // the last live pass declared the overlay
    debug_options options;
    debug_stats stats;
    std::function<double()> clock;
    std::size_t panel_first{0};  // the nodes of the panel: no outline, no hover
    std::size_t panel_last{0};
  };
  _debug_state _debug;
  std::optional<std::pair<id_type, _text_state>> _text_return;  // the field state of a window that docks again
  std::function<std::string()> _clipboard_get;
  std::function<void(std::string_view)> _clipboard_set;
  std::string _clipboard_text;
  std::optional<rect> _text_input_area;       // the caret of a focused text area, this frame
  std::optional<rect> _text_input_area_last;  // the one of the last frame
  double _blink_next{-1.0};  // when the caret of a focused field toggles next (this frame's tree)
  double _blink_at{-1.0};    // the same, of the last frame; negative: none
  bool _scroll_moving{false};
  std::size_t _virtual_nodes{0};      // nodes of this pass with virtual_item
  std::vector<std::uint8_t> _virtual_mode;  // per node: 0 none, 1 virtual, 2 virtual in a new list
  native_window_hook _native_window;
  os_popup_hook _popup_hook;
  struct _os_popup {
    std::uint64_t seen{0};
    vec2 size{};
  };
  std::unordered_map<id_type, _os_popup> _os_popups;  // popups that are OS windows
  bool _chain_closed{false};
  vec2 _min_viewport{};
  draw_list _draw;

  vec2 _size{};
  float _scale{1.0F};
  scale_factor _scale_q{1};
  double _time{0.0};
  float _dt{0.0F};
  std::uint64_t _frame{0};
  vec2 _pointer{};
  vec2 _press_position{};
  vec2 _wheel{};
  vec2 _last_click_position{};
  double _last_click_time{-1.0e9};
  id_type _last_click_id{0};
  int _click_count{0};
  id_type _hot{0};
  id_type _active{0};
  pointer_button _active_button{pointer_button::left};
  struct _side_press_state {
    id_type id{0};
    pointer_button button{pointer_button::left};
  };
  _side_press_state _side_press{};
  bool _pointer_valid{false};
  bool _over_ui{false};
  bool _started{false};
  bool _text_retry{false};
  mutable bool _anchor_retry{false};  // an anchored node waits for its size: one more frame
  std::vector<_hover_spec> _hover_specs;  // this pass; the first _hover_count are used
  std::size_t _hover_count{0};
  std::vector<std::int32_t> _hover_lookup;
  std::vector<_hover_area> _hover_areas;  // of the last frame, in stacking order
  _tip_state _tip;
  std::unordered_map<id_type, _menu_level> _menu_levels;
  std::unordered_map<id_type, _menu_bar_state> _menu_bars;
  std::vector<_menu_decl> _menu_stack;
  _menu_bar_state* _bar_now{nullptr};
  bool _tip_press{false};
  bool _tip_wheel{false};
  double _timer_next{-1.0};  // the earliest delay that ends (this frame)
  double _timer_at{-1.0};    // the same, of the last frame; negative: none
  font_library* _fonts{nullptr};
  image_atlas* _images{nullptr};
  unsigned _disabled_depth{0};
  std::unordered_map<id_type, _plot_state> _plots;
  std::vector<std::string> _plot_labels;
  std::string _plot_readout;
  std::vector<std::pair<double, double>> _spark_points;  // scratch of the sparkline painter
  std::vector<vec2> _arc_points;                         // scratch of the gauge painter
  std::vector<std::function<void(draw_list&, rect, float)>> _paints;
  std::vector<gradient_style> _gradients;
  // Style cascade: slot i holds the theme as it is inside the i-th override
  // pushed in this pass (`prev`: what was in force before). `_cur` is the slot
  // + 1 in force, 0 is `theme`. Slots are reused, so a UI without overrides
  // never touches this.
  struct _style_slot {
    ui::theme value;
    std::uint32_t prev{0};
  };
  std::deque<_style_slot> _styles;
  std::uint32_t _styles_used{0};
  std::uint32_t _cur{0};
  bool _disabled_applied{false};
  bool _first_pass{false};
  bool _snap{false};
  bool _moving{false};
  bool _live{true};
  bool _layout_read{false};
  bool _dry_next{false};
  bool _dry_ran{false};
  bool _delivered{false};
  bool _escape_seen{false};  // Escape went down in this frame
  std::uint32_t _modal_count{0};  // modals declared open in this pass (their z follows)
  std::vector<id_type> _popup_ids;      // popups declared open in the last pass, in order
  std::vector<id_type> _popup_outside;  // a press fell outside these (this frame)
  std::vector<id_type> _popup_escaped;  // Escape goes to these (this frame)
  vec2 _window_grab{};
  std::optional<vec2> _window_request;
  bool _grip_declared{false};
  bool _drag_declared{false};
  id_type _drag_id{0};
  bool _misuse{false};
  bool _close_requested{false};
  cursor_shape _cursor{cursor_shape::arrow};
  bool _duplicate_ids{false};
#if !defined(NDEBUG) || defined(MM_UI_CHECK_IDS)
  std::unordered_set<id_type> _seen_ids;
#endif
};

#ifdef MM_UI_BODIES
MM_UI_INLINE context::~context() {
  if (_shared != nullptr) {
    for (auto& entry : _shared->_panels) {
      if (entry.second.host == this) {
        entry.second.host = nullptr;  // the panel goes back to the window that declared it
      }
      if (entry.second.declarer == this) {
        auto kept = std::make_shared<_handoff>();
        _take_panel(entry.first, *kept);
        entry.second.carried = std::move(kept);
        entry.second.declarer = nullptr;
      }
    }
  }
}

MM_UI_INLINE context::scope::scope(scope&& other) noexcept : _owner{std::exchange(other._owner, nullptr)} {}

MM_UI_INLINE context::scope::~scope() {
  if (_owner != nullptr) {
    _owner->_close();
  }
}

MM_UI_INLINE void context::push(event const& value, double time) {
  _queue.push_back({time, value});
}

MM_UI_INLINE double context::redraw_after() const noexcept {
  auto at = _blink_at;
  if (_timer_at >= 0.0 && (at < 0.0 || _timer_at < at)) {
    at = _timer_at;
  }
  return at < 0.0 ? -1.0 : std::max(0.0, at - _time);
}

MM_UI_INLINE void context::redraw_in(double seconds) noexcept {
  if (std::isfinite(seconds)) {
    _wake_at(_time + std::max(0.0, seconds));
  }
}

MM_UI_INLINE void context::set_clipboard(
    std::function<std::string()> get,
    std::function<void(std::string_view)> set) {
  _clipboard_get = std::move(get);
  _clipboard_set = std::move(set);
}

MM_UI_INLINE auto context::content_size() const noexcept -> vec2 {
  return _nodes.empty() ? vec2{} : _nodes[0].fit_size;
}

MM_UI_INLINE auto context::row(node_options const& options) -> scope {
  return _scope(options, axis::row);
}

MM_UI_INLINE auto context::column(node_options const& options) -> scope {
  return _scope(options, axis::column);
}

MM_UI_INLINE auto context::stack(node_options const& options) -> scope {
  return _scope(options, axis::stack);
}

MM_UI_INLINE auto context::grid(node_options const& options) -> scope {
  return _scope(options, axis::stack);
}

MM_UI_INLINE auto context::panel(node_options options) -> scope {
  if (_has_style(options)) [[unlikely]] {
    _push_style(options);
    _strip_style(options);
    _panel_defaults(options);
    auto made = _scope(options, axis::column);
    _info[_open.back()].owns_style = true;
    return made;
  }
  _panel_defaults(options);
  return _scope(options, axis::column);
}

MM_UI_INLINE auto context::confirm(
    std::string_view id,
    bool* open,
    std::string_view title,
    std::string_view message,
    std::string_view ok_label,
    std::string_view cancel_label) -> confirm_result {
  if (open == nullptr || !*open) {
    return confirm_result::pending;
  }
  auto answer = confirm_result::pending;
  modal(id, modal_options{.open = open, .title = std::string{title}}, [&] {
    label(message);
    row({.id = "buttons", .gap = _t().spacing, .justify = alignment::end}, [&] {
      if (button("cancel", {.text = text_style{.content = cancel_label}})) {
        answer = confirm_result::cancel;
      }
      if (button("ok", {.text = text_style{.content = ok_label}})) {
        answer = confirm_result::ok;
      }
    });
  });
  if (answer != confirm_result::pending) {
    *open = false;
    return answer;
  }
  return *open ? confirm_result::pending : confirm_result::cancel;
}

MM_UI_INLINE void context::tree_expand(std::string_view name, std::vector<std::size_t> path) {
  _data_of(id_of(name)).pending.push_back(std::move(path));
}

MM_UI_INLINE void context::tree_collapse_all(std::string_view name) { _data_of(id_of(name)).collapse_all = true; }

MM_UI_INLINE std::size_t context::tree_expanded_count(std::string_view name) {
  return _data_of(id_of(name)).index.expanded_count();
}

MM_UI_INLINE std::size_t context::tree_rows(std::string_view name) { return _data_of(id_of(name)).index.rows(); }

MM_UI_INLINE std::uint64_t context::tree_cursor(id_type id) {
  auto const& st = _data_of(id);
  return st.cursor.valid ? st.cursor.key : 0U;
}

MM_UI_INLINE float context::table_width(std::string_view name, std::uint64_t column) {
  auto const& st = _data_of(id_of(name));
  auto const found = st.widths.find(column);
  return found != st.widths.end() ? found->second : 0.0F;
}

MM_UI_INLINE void context::table_set_width(std::string_view name, std::uint64_t column, float width) {
  _data_of(id_of(name)).widths[column] = width;
}

MM_UI_INLINE std::uint64_t context::table_cursor(id_type id) {
  auto const& st = _data_of(id);
  return st.cursor.valid ? st.cursor.key : 0U;
}

MM_UI_INLINE void context::box(node_options const& options) {
  auto const inner = _scope(options, axis::column);
}

MM_UI_INLINE std::string context::save_dock(std::string_view space) const {
  auto const found = _docks.find(id_of(space));
  return found != _docks.end() ? dock::save(found->second.tree) : dock::save(dock::tree{});
}

MM_UI_INLINE bool context::load_dock(std::string_view space, std::string_view text) {
  auto loaded = dock::load(text);
  if (!loaded) {
    return false;
  }
  auto& state = _docks[id_of(space)];
  if (state.seen_live) {
    loaded->retain([&state](dock::panel_id panel) { return state.has(panel); });
  }
  state.tree = std::move(*loaded);
  return true;
}

MM_UI_INLINE std::string context::save_panes() const { return saved::save_panes(_pane_records()); }

MM_UI_INLINE bool context::load_panes(std::string_view text) {
  auto loaded = saved::load_panes(text);
  if (!loaded) {
    return false;
  }
  _apply_panes(*loaded);
  return true;
}

MM_UI_INLINE std::string context::save_layout() const {
  std::vector<std::pair<std::uint64_t, std::string>> docks;
  for (auto const& [id, space] : _docks) {
    docks.emplace_back(id, dock::save(space.tree));
  }
  return saved::save_layout(std::move(docks), save_panes());
}

MM_UI_INLINE bool context::load_layout(std::string_view text) {
  auto loaded = saved::load_layout(text);
  if (!loaded) {
    return false;
  }
  for (auto& [id, tree] : loaded->docks) {
    auto& state = _docks[id];
    if (state.seen_live) {
      tree.retain([&state](dock::panel_id panel) { return state.has(panel); });
    }
    state.id = id;
    state.tree = std::move(tree);
  }
  if (loaded->panes) {
    _apply_panes(*loaded->panes);
  }
  return true;
}

MM_UI_INLINE auto context::dock_tree(std::string_view space) -> dock::tree* {
  auto const found = _docks.find(id_of(space));
  return found != _docks.end() ? &found->second.tree : nullptr;
}

MM_UI_INLINE auto context::dock_hidden_tabs(std::string_view space) const -> std::vector<dock::panel_id> {
  auto const found = _docks.find(id_of(space));
  if (found == _docks.end()) {
    return {};
  }
  // The list is from the last frame that declared the space: a panel that left the tree since is not in it.
  auto out = found->second.hidden;
  std::erase_if(out, [&found](dock::panel_id panel) { return !found->second.tree.contains(panel); });
  return out;
}

MM_UI_INLINE bool context::dock_overflow_open(std::string_view space) const {
  auto const found = _docks.find(id_of(space));
  return found != _docks.end() && found->second.overflow_open;
}

MM_UI_INLINE auto context::dock_layout(std::string_view space) const -> dock::layout_result const* {
  auto const found = _docks.find(id_of(space));
  return found != _docks.end() ? &found->second.layout : nullptr;
}

MM_UI_INLINE bool context::pane_collapsed(std::string_view pane) const {
  auto const found = _panes.find(id_of(pane));
  return found != _panes.end() && found->second.collapsed;
}

MM_UI_INLINE void context::set_pane_collapsed(std::string_view pane, bool collapsed) {
  auto& state = _panes[id_of(pane)];
  state.collapsed = collapsed;
  state.collapse_set = true;
}

MM_UI_INLINE void context::dim_overlay(float strength) {
  box({.id = "mm_dim",
       .width = px(_size.x),
       .height = px(_size.y),
       .floating = true,
       .offset = {0.0F, 0.0F},
       .fill = {0.0F, 0.0F, 0.0F, std::clamp(strength, 0.0F, 1.0F)},
       .radius = _t().radius * 1.5F,
       .keep_inside = false,
       .z = (1 << 21) + 8,
       .passes_pointer = true});
}

MM_UI_INLINE auto context::plot_view_of(id_type id) const -> std::optional<plot_view> {
  auto const found = _plots.find(id);
  return found != _plots.end() && found->second.known ? std::optional<plot_view>{found->second.shown} : std::nullopt;
}

MM_UI_INLINE auto context::plot_probe_of(id_type id) const -> std::optional<plot_probe> {
  auto const found = _plots.find(id);
  return found != _plots.end() && found->second.probe.found ? std::optional<plot_probe>{found->second.probe} : std::nullopt;
}

MM_UI_INLINE void context::sparkline(
    std::span<double const> values,
    sparkline_options const& options,
    node_options box_options) {
  auto const disabled = box_options.disabled || _disabled_depth > 0;
  if (box_options.width.kind == size_kind::fit && !(box_options.content.x > 0.0F)) {
    box_options.width = px(96.0F);
  }
  if (box_options.height.kind == size_kind::fit && !(box_options.content.y > 0.0F)) {
    box_options.height = px(24.0F);
  }
  box_options.clip = true;
  auto const tint = options.tint.value_or(_t().accent);
  auto const dim = disabled ? _t().disabled_alpha : 1.0F;
  auto const index = static_cast<std::uint32_t>(_paints.size() + 1U);
  _paints.push_back([=, this](draw_list& d, rect a, float visibility) {
    auto const inset = 2.0F;
    auto const area = rect{a.x + inset, a.y + inset, std::max(1.0F, a.w - 2.0F * inset), std::max(1.0F, a.h - 2.0F * inset)};
    auto const fade = visibility * dim;
    auto low = options.low.value_or(std::numeric_limits<double>::quiet_NaN());
    auto high = options.high.value_or(std::numeric_limits<double>::quiet_NaN());
    if (!std::isfinite(low) || !std::isfinite(high)) {
      auto const range = value_range(values);
      low = std::isfinite(low) ? low : range.first;
      high = std::isfinite(high) ? high : range.second;
    }
    if (!std::isfinite(low) || !std::isfinite(high)) {
      return;
    }
    if (!(low < high)) {
      low -= 0.5;
      high += 0.5;
    }
    sparkline_points(values, static_cast<std::size_t>(std::max(1.0F, area.w)), _spark_points);
    auto const colour = with_alpha_scaled(tint, fade);
    auto const bound = [](float v) { return std::isnan(v) ? 0.0F : std::clamp(v, -1.0e5F, 1.0e5F); };
    auto const at = [&](std::pair<double, double> const& q) {
      auto const y = (q.second - low) / (high - low);
      return vec2{bound(area.x + static_cast<float>(q.first) * area.w), bound(area.y + (1.0F - static_cast<float>(std::clamp(y, -0.5, 1.5))) * area.h)};
    };
    d.push_clip(a);
    auto previous = std::optional<vec2>{};
    auto last = std::optional<vec2>{};
    for (auto const& q : _spark_points) {
      if (!std::isfinite(q.second)) {
        previous.reset();
        continue;
      }
      auto const p = at(q);
      if (previous) {
        d.add_segment(*previous, p, options.thickness, colour);
        if (options.fill) {
          auto const mid = (previous->y + p.y) * 0.5F;
          auto const x0 = std::min(previous->x, p.x);
          d.add_shape({x0, mid, std::max(0.5F, std::abs(p.x - previous->x)), std::max(0.0F, area.y + area.h - mid)},
                      with_alpha_scaled(colour, 0.2F), {}, 0.0F, 0.0F);
        }
      }
      previous = p;
      last = p;
    }
    if (options.last_dot && last) {
      d.add_shape({last->x - 2.5F, last->y - 2.5F, 5.0F, 5.0F}, colour, {}, 0.0F, 2.5F);
    }
    d.pop_clip();
  });
  auto const node = _scope(box_options, axis::stack);
  _info[_open.back()].style.paint = index;
}

MM_UI_INLINE void context::gauge(
    double value,
    double low,
    double high,
    gauge_options const& options,
    node_options box_options) {
  auto const disabled = box_options.disabled || _disabled_depth > 0;
  auto const size = std::clamp(std::isfinite(options.size) ? options.size : 72.0F, 8.0F, 2048.0F);
  box_options.width = px(size);
  box_options.height = px(size);
  auto const fraction = gauge_fraction(value, low, high);
  auto const shown = std::isfinite(value) ? format_tick(value, nice_step(std::abs(high - low), 20)) : std::string{"--"};
  auto const font = _t().font_size;
  if (options.show_value) {
    box_options.text = text_style{.content = shown, .size = std::round(size * 0.22F > font * 1.6F ? font * 1.6F : std::max(8.0F, size * 0.22F)),
                                  .tint = with_alpha_scaled(_t().text, disabled ? _t().disabled_alpha : 1.0F)};
  }
  auto const tint = options.tint.value_or(_t().accent);
  auto const track = _t().widget;
  auto const dim = disabled ? _t().disabled_alpha : 1.0F;
  auto const index = static_cast<std::uint32_t>(_paints.size() + 1U);
  _paints.push_back([=, this](draw_list& d, rect a, float visibility) {
    auto const fade = visibility * dim;
    auto const thickness = std::clamp(options.thickness, 1.0F, size * 0.5F);
    auto const radius = std::max(1.0F, std::min(a.w, a.h) * 0.5F - thickness * 0.5F - 1.0F);
    auto const centre = vec2{a.x + a.w * 0.5F, a.y + a.h * 0.5F};
    auto const pi = 3.14159265358979323846;
    auto const a0 = std::clamp(options.start_degrees, -3600.0, 3600.0) * pi / 180.0;
    auto const sweep = std::clamp(options.sweep_degrees, -360.0, 360.0) * pi / 180.0;
    auto const segments = std::clamp(options.segments, 4, 360);
    arc_points(centre, radius, a0, a0 + sweep, segments, _arc_points);
    for (std::size_t k = 1; k < _arc_points.size(); ++k) {
      d.add_segment(_arc_points[k - 1U], _arc_points[k], thickness, with_alpha_scaled(track, fade));
    }
    if (fraction > 0.0) {
      auto const count = std::max(1, static_cast<int>(std::ceil(static_cast<double>(segments) * fraction)));
      arc_points(centre, radius, a0, a0 + sweep * fraction, count, _arc_points);
      for (std::size_t k = 1; k < _arc_points.size(); ++k) {
        d.add_segment(_arc_points[k - 1U], _arc_points[k], thickness, with_alpha_scaled(tint, fade));
      }
    }
  });
  auto const node = _scope(box_options, axis::stack);
  _info[_open.back()].style.paint = index;
  if (!options.label.empty()) {
    box({.id = "label",
         .width = px(size),
         .height = fit(),
         .floating = true,
         .offset = {0.0F, size * 0.66F},
         .layout_motion = motion::none,
         .keep_inside = false,
         .text = text_style{.content = options.label, .size = std::round(font * 0.8F),
                            .tint = with_alpha_scaled(_t().text, disabled ? _t().disabled_alpha : 0.7F)},
         .passes_pointer = true});
  }
}

MM_UI_INLINE auto context::id_of(std::string_view name) const noexcept -> id_type {
  return hash_id(name, _seed());
}

MM_UI_INLINE void context::push_id(std::string_view key) {
  _push_key(hash_id(key, hash_combine(_seed(), 0x6b657931U)));
}

MM_UI_INLINE void context::pop_id() {
  if (!_keys_open()) {
    _misuse = true;
    return;
  }
  _keys.pop_back();
}

MM_UI_INLINE context::id_guard::id_guard(id_guard&& other) noexcept : _owner{std::exchange(other._owner, nullptr)} {}

MM_UI_INLINE context::id_guard::~id_guard() {
  if (_owner != nullptr) {
    _owner->pop_id();
  }
}

MM_UI_INLINE auto context::next_id() const noexcept -> id_type {
  if (_open.empty()) {
    return hash_combine(root_id, 0U);
  }
  return hash_combine(_seed(), _keys_open() ? _keys.back().unnamed : _info[_open.back()].unnamed);
}

MM_UI_INLINE auto context::rect_of(id_type id) -> rect {
  if (_live) {
    _layout_read = true;
  }
  auto const* state = _states.find(id);
  return state != nullptr && state->has_target ? state->target : rect{};
}

MM_UI_INLINE void context::label(std::string_view content, node_options options) {
  auto const _style = _own_style(options);
  options.text = options.text.value_or(text_style{.content = content, .align = alignment::start});
  options.text->content = content;
  box(options);
}

MM_UI_INLINE auto context::button(std::string_view name, node_options options) -> interaction {
  auto const _style = _own_style(options);
  _focusable_control(options, name);
  _control_defaults(options, _t().button_width, _t().control_height);
  auto const id = id_of(name);
  auto const result = _interaction(id, _off(options));
  box(options);
  return result;
}

MM_UI_INLINE bool context::checkbox(std::string_view name, bool& value, node_options options) {
  auto const _style = _own_style(options);
  _focusable_control(options, name);
  _control_defaults(options, _t().control_height, _t().control_height);
  options.padding = _t().control_height * 0.25F;
  auto const result = _interaction(id_of(name), _off(options));
  auto changed = false;
  if (result.clicked) {
    value = !value;
    changed = true;
    _delivered = true;
  }
  auto const outer = _scope(options, axis::stack);
  box({.id = "mark",
       .width = grow(),
       .height = grow(),
       .fill = _t().accent,
       .radius = std::max(0.0F, _t().radius - 2.0F),
       .visible = value,
       .layout_motion = motion::pinned});
  return changed;
}

MM_UI_INLINE bool context::splitter(
    std::string_view name,
    float& size,
    axis direction,
    float low,
    float high,
    node_options options) {
  return _splitter(name, size, direction, low, high, std::move(options), false);
}

MM_UI_INLINE bool context::_splitter(
    std::string_view name,
    float& size,
    axis direction,
    float low,
    float high,
    node_options options,
    bool pill) {
  auto const _style = _own_style(options);
  auto const id = id_of(name);
  auto const result = _interaction(id, _off(options));
  auto& grab = _grabs[id];
  auto changed = false;
  if (_live) {
    if (result.pressed) {
      grab = size;
    }
    if (result.held) {
      auto const next = std::clamp(grab + (direction == axis::row ? result.drag.x : result.drag.y),
                                   low, std::max(low, high));
      changed = _deliver(size, next);
    }
    if (result.step != 0 || result.page != 0) {
      // The arrow keys along the divider: 8 units for each step (Down makes
      // the first thing of a column higher). Page Up and Page Down: a tenth
      // of the range.
      auto const sign = direction == axis::column ? -1.0F : 1.0F;
      auto const amount = sign * 8.0F * static_cast<float>(result.step) +
                          static_cast<float>(result.page) * (std::max(low, high) - low) / 10.0F;
      changed = _deliver(size, std::clamp(size + amount, low, std::max(low, high))) || changed;
    }
  }
  _focusable_control(options, name);
  options.uses_keys = (direction == axis::row ? key_use::horizontal : key_use::vertical) | key_use::page;
  options.drives_layout = true;
  options.cursor = direction == axis::row ? cursor_shape::resize_h : cursor_shape::resize_v;
  if (!(options.fill.a > 0.0F)) {
    options.fill = _t().border;
  }
  if (!(options.radius > 0.0F)) {
    options.radius = 3.0F;
  }
  if (direction == axis::row) {
    if (options.width.kind == size_kind::fit) options.width = px(6.0F);
    if (options.height.kind == size_kind::fit) options.height = grow();
  } else {
    if (options.width.kind == size_kind::fit) options.width = grow();
    if (options.height.kind == size_kind::fit) options.height = px(6.0F);
  }
  if (!pill) {
    box(options);
    return changed;
  }
  // The strip has no fill; its pill is a child, so it moves with the strip's own motion.
  auto const shown = _control_spring(hash_combine(id, 0x70696c6cU), (result.hovered || result.held) ? 1.0F : 0.0F);
  auto const pill_colour = with_alpha_scaled(_t().text, std::clamp(shown, 0.0F, 1.0F) * (result.held ? 0.55F : 0.4F));
  options.fill = {0.0F, 0.0F, 0.0F, 0.0F};
  options.justify = alignment::center;
  options.align_items = alignment::center;
  auto const strip = _scope(options, axis::stack);
  auto const row = direction == axis::row;
  box({.id = "pill",
       .width = px(row ? 4.0F : 40.0F),
       .height = px(row ? 40.0F : 4.0F),
       .fill = pill_colour,
       .radius = 2.0F,
       .layout_motion = motion::none,
       .passes_pointer = true});
  return changed;
}

MM_UI_INLINE float context::_thin_now(id_type id, bool active) {
  auto const k = _control_spring(hash_combine(id, 0x7065656bU), active ? 1.0F : 0.0F);
  auto const peek = std::max(_t().handle_peek, _t().handle_thin);
  return _t().handle_thin + (peek - _t().handle_thin) * std::clamp(k, 0.0F, 1.0F);
}

MM_UI_INLINE auto context::_bar(bool vertical, std::string_view name, sizing main) -> node_options {
  node_options o;
  o.id = name;
  (vertical ? o.height : o.width) = main;
  (vertical ? o.width : o.height) = grow();
  o.layout_motion = motion::pinned;
  return o;
}

MM_UI_INLINE void context::_handle_layer(
    std::string_view row_name,
    std::string_view box_name,
    std::string_view part_name,
    float t,
    float radius,
    node_options part_options,
    float thin_now,
    bool vertical) {
  auto const full = _t().handle_width;
  auto const thin = std::clamp(thin_now, 0.0F, full);
  auto const span = std::clamp(2.0F * std::min(t, 1.0F - t), 0.0F, 1.0F);
  auto box_size = percent(span);
  box_size.min = thin;
  auto part_size = percent(1.0F);
  part_size.max = full;
  part_options.id = part_name;
  (vertical ? part_options.height : part_options.width) = part_size;
  (vertical ? part_options.width : part_options.height) = grow();
  part_options.radius = radius;
  part_options.layout_motion = motion::pinned;
  if (!(part_options.fill.a > 0.0F)) {
    part_options.fill = _t().handle;
  }
  auto const holder = [&] {
    auto o = _bar(vertical, box_name, box_size);
    o.justify = alignment::center;
    o.align_items = alignment::center;
    stack(o, [&] { box(part_options); });
  };
  _line(vertical, _bar(vertical, row_name, grow()), [&] {
    // the row itself fills the track on both axes
    if (t <= 0.5F) {
      holder();
      box(_bar(vertical, "rest", grow()));
    } else {
      box(_bar(vertical, "lead", grow()));
      holder();
    }
  });
}

MM_UI_INLINE void context::_handle_fill_layer(
    float t_low,
    float t_high,
    bool from_start,
    float radius,
    float thin_now,
    bool vertical,
    bool to_end) {
  auto const thin = std::clamp(thin_now, 0.0F, _t().handle_width);
  auto const floored = [&](float fraction) {
    auto size = percent(std::clamp(fraction, 0.0F, 1.0F));
    size.min = thin * 0.5F;
    return size;
  };
  auto const ratio = [](float part, float whole) { return whole > 0.0F ? part / whole : 0.0F; };
  auto const part = [&](std::string_view name) { box(_bar(vertical, name, grow())); };
  auto const filled = [&] {
    auto o = _bar(vertical, "fill", grow());
    o.fill = _t().accent;
    o.radius = radius;
    box(o);
  };
  if (from_start) {
    t_low = 0.0F;
  }
  if (to_end) {
    t_high = 1.0F;
  }
  auto const sized = [&](std::string_view name, sizing main) { return _bar(vertical, name, main); };
  _line(vertical, sized("fill_row", grow()), [&] {
    if (t_high <= 0.5F) {
      _line(vertical, sized("head", floored(t_high)), [&] {
        if (from_start) {
          filled();
        } else {
          box(sized("pre", floored(ratio(t_low, t_high))));
          filled();
        }
      });
      part("rest");
    } else if (t_low <= 0.5F) {
      if (!from_start) {
        box(sized("pre", floored(t_low)));
      }
      filled();
      if (!to_end) {
        box(sized("post", floored(1.0F - t_high)));
      }
    } else {
      part("lead");
      _line(vertical, sized("tail", floored(1.0F - t_low)), [&] {
        filled();
        if (!to_end) {
          box(sized("post", floored(ratio(1.0F - t_high, 1.0F - t_low))));
        }
      });
    }
  });
}

MM_UI_INLINE bool context::slider(
    std::string_view name,
    float& value,
    float low,
    float high,
    node_options options) {
  return slider(name, value, low, high, axis::row, std::move(options));
}

MM_UI_INLINE bool context::slider(
    std::string_view name,
    float& value,
    float low,
    float high,
    axis direction,
    node_options options) {
  return slider(name, value, low, high, direction, slider_options{}, std::move(options));
}

MM_UI_INLINE bool context::slider(
    std::string_view name,
    float& value,
    float low,
    float high,
    slider_options const& kind,
    node_options options) {
  return slider(name, value, low, high, axis::row, kind, std::move(options));
}

MM_UI_INLINE bool context::slider(
    std::string_view name,
    float& value,
    float low,
    float high,
    axis direction,
    slider_options const& kind,
    node_options options) {
  auto const _style = _own_style(options);
  auto const vertical = direction == axis::column;
  _focusable_control(options, name);
  options.uses_keys = (vertical ? key_use::vertical : key_use::horizontal) | key_use::page;
  // At least the normal length, and it fills what its parent gives it: in a
  // pane that is resized it grows, and in a parent that sizes to its
  // content it keeps the normal length.
  auto& length = vertical ? options.height : options.width;
  if (length.kind == size_kind::fit && !((vertical ? options.content.y : options.content.x) > 0.0F)) {
    length = grow(1.0F, _t().slider_width);
  }
  if (vertical) {
    _control_defaults(options, _t().control_height, _t().slider_width);
  } else {
    _control_defaults(options, _t().slider_width, _t().control_height);
  }
  options.padding = 0.0F;
  auto const id = id_of(name);
  auto const result = _interaction(id, _off(options));
  auto changed = false;
  if (_live && result.held && high > low) {
    auto const track = _presented(id);
    auto const extent = vertical ? track.h : track.w;
    if (extent > 0.0F) {
      auto const along = vertical ? 1.0F - (_pointer.y - track.y) / extent : (_pointer.x - track.x) / extent;
      changed = _deliver(value, low + std::clamp(along, 0.0F, 1.0F) * (high - low));
    }
  }
  if (_live && (result.step != 0 || result.page != 0) && high > low) {
    // The arrow keys: a twentieth of the range for each step. Page Up and
    // Page Down: a tenth.
    auto const next = std::clamp(value + static_cast<float>(result.step) * (high - low) / 20.0F +
                                   static_cast<float>(result.page) * (high - low) / 10.0F,
                                 low, high);
    changed = _deliver(value, next) || changed;
  }
  auto const share = high > low ? std::clamp((value - low) / (high - low), 0.0F, 1.0F) : 0.0F;
  auto const t = std::isfinite(share) ? share : 0.0F;
  auto const radius = std::max(0.0F, _t().radius - 2.0F);
  auto const track = _scope(options, axis::stack);
  auto const thin = _thin_now(id, result.hovered || result.held);
  if (vertical) {
    _handle_fill_layer(1.0F - t, 1.0F, false, radius, thin, true, true);
    _handle_layer("handle_row", "handle_box", "handle", 1.0F - t, radius, {}, thin, true);
  } else {
    _handle_fill_layer(0.0F, t, true, radius, thin);
    _handle_layer("handle_row", "handle_box", "handle", t, radius, {}, thin);
  }
  if (kind.value_label) {
    _value_label(*kind.value_label, {value}, vertical ? 1.0F - t : 0.0F, vertical ? 1.0F : t, !vertical, vertical, thin,
                 vertical);
  }
  return changed;
}

MM_UI_INLINE void context::_value_label(
    value_label_style const& style,
    std::initializer_list<float> values,
    float lo,
    float hi,
    bool lo_open,
    bool hi_open,
    float thin,
    bool vertical) {
  auto const decimals = std::min(style.decimals, 9);
  std::string text;
  for (auto const v : values) {
    if (!text.empty()) {
      text += " - ";
    }
    text += style.prefix;
    if (!std::isfinite(v)) {
      text += '-';
    } else if (decimals < 0) {
      text += std::format("{}", v);
    } else {
      text += std::format("{:.{}f}", v, decimals);
    }
    text += style.suffix;
  }
  node_options o;
  o.id = "value_label";
  o.width = grow();
  o.height = grow();
  o.content = {1.0F, 1.0F};  // a long text is cut, it does not make the track wider
  o.layout_motion = motion::pinned;
  o.passes_pointer = true;
  o.text = text_style{.content = text, .size = style.size, .ellipsis = ellipsis_style{}};
  auto const layer = _scope(o, axis::stack);
  if (auto& drawn = _info[_open.back()].style.text) {
    auto const dim = _disabled_depth > 0U ? std::clamp(_t().disabled_alpha, 0.0F, 1.0F) : 1.0F;
    drawn->split = _text_split{vertical, lo_open, hi_open, std::isfinite(lo) ? lo : 0.0F, std::isfinite(hi) ? hi : 0.0F,
                               thin * 0.5F, with_alpha_scaled(_t().on_accent, dim)};
  }
}

MM_UI_INLINE bool context::text_field(
    std::string_view name,
    std::string& value,
    text_rules const& rules,
    node_options options) {
  return text_edit(name, value, rules, std::move(options)).changed;
}

MM_UI_INLINE bool context::text_field(std::string_view name, std::string& value, node_options options) {
  return text_edit(name, value, text_rules{}, std::move(options)).changed;
}

MM_UI_INLINE auto context::search_field(
    std::string_view name,
    std::string& value,
    text_rules rules,
    node_options options) -> interaction {
  rules.clear_button = true;
  if (!options.placeholder) {
    options.placeholder = placeholder_style{.content = "Search"};
  }
  return text_edit(name, value, rules, std::move(options));
}

MM_UI_INLINE auto context::search_field(
    std::string_view name,
    std::string& value,
    node_options options) -> interaction {
  return search_field(name, value, text_rules{}, std::move(options));
}

MM_UI_INLINE auto context::password_field(
    std::string_view name,
    std::string& value,
    text_rules rules,
    node_options options) -> interaction {
  rules.secret = true;
  return text_edit(name, value, rules, std::move(options));
}

MM_UI_INLINE auto context::password_field(
    std::string_view name,
    std::string& value,
    node_options options) -> interaction {
  return password_field(name, value, text_rules{}, std::move(options));
}

MM_UI_INLINE auto context::text_selection_of(id_type id) const -> text_selection {
  auto const found = _texts.find(id);
  return found == _texts.end() ? text_selection{} : text_selection{found->second.anchor, found->second.caret};
}

MM_UI_INLINE void context::select_text(std::string_view name, std::size_t anchor, std::size_t caret) {
  select_text(id_of(name), anchor, caret);
}

MM_UI_INLINE void context::select_text(id_type id, std::size_t anchor, std::size_t caret) {
  auto& state = _texts[id];
  _tag_panel(state);
  state.anchor = anchor;
  state.caret = caret;
  state.last = _edit_kind::none;
  state.upstream = false;
  state.goal_x = -1.0F;
  state.activity = _time;
}

MM_UI_INLINE auto context::text_edit(
    std::string_view name,
    std::string& value,
    node_options options) -> interaction {
  return text_edit(name, value, text_rules{}, std::move(options));
}

MM_UI_INLINE auto context::text_edit(
    std::string_view name,
    std::string& value,
    text_rules const& rules,
    node_options options) -> interaction {
  auto const _style = _own_style(options);
  _focusable_control(options, name);
  options.cursor = cursor_shape::text;
  // With text in it the arrows are the field's. An empty field has nothing
  // to move in, so they move the focus.
  options.uses_keys = (value.empty() ? key_use::none : key_use::arrows) | key_use::text;
  _control_defaults(options, _t().slider_width, _t().control_height);
  if (!(options.padding.horizontal() > 0.0F) && !(options.padding.vertical() > 0.0F)) {
    options.padding = edges{8.0F, 0.0F};
  }
  if (!options.fill_active) {
    options.fill_active = options.fill;  // a press does not flash the field
  }
  auto const size = options.text && options.text->size > 0.0F ? options.text->size : _t().font_size;
  auto const tint = options.text && options.text->tint ? *options.text->tint : _t().text;
  auto const hint = options.placeholder;
  auto const padding = options.padding;
  options.text.reset();
  options.placeholder.reset();
  auto const clear_size = rules.clear_button ? std::round(_t().control_height * 0.7F) : 0.0F;
  if (rules.clear_button && !(options.gap > 0.0F)) {
    options.gap = 4.0F;
  }

  auto const id = id_of(name);
  auto const off = _off(options);
  auto result = _interaction(id, off);
  auto const clear_result = rules.clear_button ? _interaction(hash_id("clear", id), off) : interaction{};
  auto& state = _texts[id];
  _tag_panel(state);
  auto const* known = _states.find(id);
  auto const width = options.width.kind == size_kind::px ? options.width.value
                     : known != nullptr && known->has_target ? known->target.w : 0.0F;
  auto const height = options.height.kind == size_kind::px ? options.height.value
                      : known != nullptr && known->has_target ? known->target.h : _t().control_height;
  auto const inner_w = std::max(0.0F, width - padding.horizontal() -
                                          (rules.clear_button ? clear_size + options.gap : 0.0F));
  auto const inner_h = std::max(0.0F, height - padding.vertical());
  auto const origin_x = (known != nullptr ? known->presented.x : 0.0F) + padding.left;

  state.caret = utf8::align_cluster_down(value, state.caret);
  state.anchor = utf8::align_cluster_down(value, state.anchor);
  // A secret field draws one mask for each cluster: `masked` is that text and
  // `starts` the cluster starts of the value.
  auto const secret = rules.secret;
  auto mask_unit = std::string{};
  utf8::append(mask_unit, _text_insertable(rules.mask) ? rules.mask : U'\u2022');
  auto starts = std::vector<std::size_t>{};
  auto masked = std::string{};
  auto const rebuild = [&] {
    if (!secret) {
      return;
    }
    starts.clear();
    masked.clear();
    for (std::size_t i = 0; i < value.size();) {
      starts.push_back(i);
      masked += mask_unit;
      auto const next = utf8::next_cluster(value, i);
      i = next > i ? next : i + 1U;
    }
    starts.push_back(value.size());
  };
  rebuild();
  auto const shown = [&]() -> std::string const& { return secret ? masked : value; };
  auto const to_shown = [&](std::size_t offset) {
    return secret ? static_cast<std::size_t>(std::lower_bound(starts.begin(), starts.end(), offset) - starts.begin()) *
                      mask_unit.size()
                  : offset;
  };
  auto const from_shown = [&](std::size_t offset) {
    return secret ? starts[std::min(offset / mask_unit.size(), starts.size() - 1U)] : offset;
  };
  auto const lay_out = [&] { return _fonts != nullptr ? _fonts->layout(shown(), size) : text_layout{}; };
  auto layout = lay_out();
  auto changed = false;
  auto submitted = false;
  if (_live) {
    if (clear_result.clicked && !value.empty()) {
      changed = _text_replace(state, value, 0, value.size(), {}, _edit_kind::other);
      _focus = id;
      _focus_visible = false;
    }
    if (result.focused != state.focused) {
      state.focused = result.focused;
      if (result.focused) {
        _text_touch(state);
      }
    }
    auto const at = [&](float x) {
      return utf8::align_cluster_down(
          value, from_shown(offset_at(layout, shown(), x - origin_x + state.scroll)));
    };
    if (result.pressed) {
      state.caret = state.anchor = at(_press_position.x);
      _text_touch(state);
    }
    if (result.held) {
      state.caret = at(_pointer.x);
      _text_touch(state);
    }
    if (result.clicked && result.clicks >= 2) {
      if (result.clicks >= 3) {
        state.anchor = 0;
        state.caret = value.size();
      } else if (secret) {
        state.anchor = 0;
        state.caret = value.size();
      } else {
        auto const word = utf8::word_range(value, state.caret);
        state.anchor = word.begin;
        state.caret = word.end;
      }
      _text_touch(state);
    }
    for (auto const& entry : _edit_events) {
      if (entry.target != id || off) {
        continue;
      }
      if (entry.is_text) {
        if (_text_insertable(entry.codepoint) && text_accepts(rules, entry.codepoint) &&
            _text_room(rules, value, state) >= 1U) {
          auto text = std::string{};
          utf8::append(text, entry.codepoint);
          changed = _text_replace(state, value, std::min(state.caret, state.anchor),
                                  std::max(state.caret, state.anchor), text, _edit_kind::typed) || changed;
        }
      } else {
        _text_key(state, value, entry, changed, submitted, rules);
      }
    }
    if (changed) {
      rebuild();
      layout = lay_out();
    }
  }
  auto const caret_at = caret_x(layout, to_shown(state.caret));
  if (_live) {
    if (inner_w > 0.0F) {
      if (caret_at - state.scroll < 0.0F) {
        state.scroll = caret_at;
      } else if (caret_at - state.scroll > inner_w - 1.0F) {
        state.scroll = caret_at - (inner_w - 1.0F);
      }
    }
    state.scroll = std::clamp(state.scroll, 0.0F, std::max(0.0F, layout.size.x + 1.0F - inner_w));
  }
  if (changed || submitted) {
    _delivered = true;
  }
  result.changed = changed;
  result.submitted = submitted;

  auto const line = _fonts != nullptr ? std::ceil(_fonts->metrics(size).line_height()) : size;
  auto const text_y = std::max(0.0F, (inner_h - line) * 0.5F);
  auto const focused = result.focused;
  if (rules.clear_button) {
    options.align_items = alignment::center;
  }
  auto const outer = _scope(options, rules.clear_button ? axis::row : axis::stack);
  {
  auto const view = _scope({.id = "view", .width = grow(), .height = grow(), .clip = true}, axis::stack);
  auto const part = [&](std::string_view part_id, vec2 offset, int z) {
    node_options o;
    o.id = part_id;
    o.floating = true;
    o.offset = offset;
    o.layout_motion = motion::none;
    o.keep_inside = false;
    o.passes_pointer = true;
    o.z = z;
    return o;
  };
  if (focused && state.caret != state.anchor) {
    auto const low = caret_x(layout, to_shown(std::min(state.caret, state.anchor)));
    auto const high = caret_x(layout, to_shown(std::max(state.caret, state.anchor)));
    auto o = part("selection", {low - state.scroll, text_y}, 0);
    o.width = px(std::max(0.0F, high - low));
    o.height = px(line);
    o.fill = with_alpha_scaled(_t().accent, 0.45F);
    box(o);
  }
  if (!value.empty()) {
    auto o = part("text", {-state.scroll, text_y}, 1);
    o.text = text_style{.content = shown(), .size = size, .tint = tint, .align = alignment::start};
    box(o);
  } else if (hint && !hint->content.empty()) {
    auto o = part("placeholder", {0.0F, text_y}, 1);
    o.text = text_style{.content = hint->content, .size = size,
                        .tint = hint->tint ? hint->tint : std::optional<color>{with_alpha_scaled(tint, 0.4F)},
                        .align = alignment::start};
    box(o);
  }
  if (focused && _window_focused) {
    auto const blinks = _t().motion_scale > 0.0F;
    auto const phase = std::fmod(std::max(0.0, _time - state.activity), 1.06);
    auto o = part("caret", {caret_at - state.scroll, text_y}, 2);
    o.width = px(1.0F);
    o.height = px(line);
    o.fill = !blinks || phase < 0.53 ? tint : color{0.0F, 0.0F, 0.0F, 0.0F};
    box(o);
    if (blinks) {
      auto const toggle = _time + (phase < 0.53 ? 0.53 : 1.06) - phase;
      _blink_next = _blink_next < 0.0 ? toggle : std::min(_blink_next, toggle);
    }
  }
  }
  if (rules.clear_button) {
    node_options b;
    b.id = "clear";
    b.width = px(clear_size);
    b.height = px(clear_size);
    b.justify = alignment::center;
    b.align_items = alignment::center;
    b.radius = clear_size * 0.5F;
    b.interactive = !value.empty();
    b.keeps_focus = true;
    b.visible = !value.empty();
    b.fill = with_alpha_scaled(_t().widget, 0.0F);
    b.fill_hot = with_alpha_scaled(_t().widget, 0.7F);
    b.fill_active = with_alpha_scaled(_t().widget, 1.0F);
    b.cursor = cursor_shape::hand;
    b.text = text_style{.content = "\u00D7", .tint = with_alpha_scaled(tint, 0.6F), .align = alignment::center};
    box(b);
  }
  return result;
}

MM_UI_INLINE bool context::text_area(
    std::string_view name,
    std::string& value,
    text_area_options const& area,
    node_options options) {
  return text_area_edit(name, value, area, std::move(options)).changed;
}

MM_UI_INLINE auto context::text_area_edit(
    std::string_view name,
    std::string& value,
    text_area_options const& area,
    node_options options) -> interaction {
  auto const _style = _own_style(options);
  _focusable_control(options, name);
  options.cursor = cursor_shape::text;
  options.uses_keys = (value.empty() ? key_use::none : key_use::arrows | key_use::page) |
                      (area.tab == tab_mode::spaces ? key_use::tab : key_use::none) | key_use::text;
  _control_defaults(options, _t().slider_width, _t().control_height * 4.0F);
  if (!(options.padding.horizontal() > 0.0F) && !(options.padding.vertical() > 0.0F)) {
    options.padding = edges{8.0F, 6.0F};
  }
  if (!options.fill_active) {
    options.fill_active = options.fill;
  }
  auto const size = options.text && options.text->size > 0.0F ? options.text->size : _t().font_size;
  auto const tint = options.text && options.text->tint ? *options.text->tint : _t().text;
  auto const hint = options.placeholder;
  auto const padding = options.padding;
  options.text.reset();
  options.placeholder.reset();
  auto const disabled = options.disabled || _disabled_depth > 0;

  auto const id = id_of(name);
  auto result = _interaction(id);
  auto& state = _texts[id];
  _tag_panel(state);
  auto& scroll = _scrolls[id];
  _tag_panel(scroll);
  auto const* known = _states.find(id);
  auto const have = known != nullptr && known->has_target;
  auto const width = options.width.kind == size_kind::px ? options.width.value : have ? known->target.w : 0.0F;
  auto const height = options.height.kind == size_kind::px ? options.height.value
                      : have                               ? known->target.h
                                                           : _t().control_height * 4.0F;
  auto const inner_w = std::max(0.0F, width - padding.horizontal() - _t().scrollbar_width);
  auto const view_h = std::max(0.0F, height);
  auto const wrap_w = area.wrap && inner_w > 0.0F ? inner_w : 0.0F;
  auto const line_h = _fonts != nullptr ? std::max(1.0F, _fonts->metrics(size).line_height()) : size;
  auto const origin = have ? vec2{known->presented.x, known->presented.y} : vec2{};
  _edit_policy const policy{true, area.tab_width, area.max_length, &area.filter};

  state.caret = utf8::align_cluster_down(value, state.caret);
  state.anchor = utf8::align_cluster_down(value, state.anchor);
  auto const lay_out = [&] {
    auto const version = _fonts != nullptr ? _fonts->version() : std::uint64_t{0};
    if (state.cache == nullptr || state.cache_text != value || !detail::same_bits(state.cache_size, size) ||
        !detail::same_bits(state.cache_width, wrap_w) || state.cache_version != version) {
      auto fresh = _fonts != nullptr ? _fonts->layout(value, size, wrap_w) : text_layout{};
      state.cache_lines = std::make_shared<std::vector<visual_line> const>(line_table(fresh, value));
      state.cache = std::make_shared<text_layout const>(std::move(fresh));
      state.cache_text = value;
      state.cache_size = size;
      state.cache_width = wrap_w;
      state.cache_version = version;
    }
  };
  lay_out();
  auto changed = false;
  auto submitted = false;
  if (_live && !disabled) {
    if (result.focused != state.focused) {
      state.focused = result.focused;
      if (result.focused) {
        _text_touch(state);
      } else {
        state.preedit.clear();
      }
    }
    auto const last_row = [&] { return state.cache_lines->size() - 1U; };
    auto const at = [&](vec2 point) {
      auto const x = point.x - origin.x - padding.left + state.scroll;
      auto const y = point.y - origin.y - padding.top + scroll.value.value;
      auto const row = y < 0.0F ? 0.0F : std::floor(y / line_h);
      auto const clamped = static_cast<std::size_t>(std::min(row, static_cast<float>(last_row())));
      auto pos = offset_at_line(*state.cache, *state.cache_lines, clamped, x);
      pos.offset = utf8::align_cluster_down(value, pos.offset);
      return pos;
    };
    if (result.pressed) {
      auto const pos = at(_press_position);
      state.caret = state.anchor = pos.offset;
      state.upstream = pos.upstream;
      state.goal_x = -1.0F;
      _text_touch(state);
    }
    if (result.held) {
      auto const pos = at(_pointer);
      state.caret = pos.offset;
      state.upstream = pos.upstream;
      state.goal_x = -1.0F;
      _text_touch(state);
    }
    if (result.clicked && result.clicks >= 2) {
      if (result.clicks >= 3) {
        auto const from = state.caret == 0U ? std::string::npos : value.rfind('\n', state.caret - 1U);
        auto const to = value.find('\n', state.caret);
        state.anchor = from == std::string::npos ? std::size_t{0} : from + 1U;
        state.caret = to == std::string::npos ? value.size() : to;
      } else {
        auto const word = utf8::word_range(value, state.caret);
        state.anchor = word.begin;
        state.caret = word.end;
      }
      state.upstream = false;
      _text_touch(state);
    }
    auto const typed = [&](std::string_view text, _edit_kind kind) {
      auto const low = std::min(state.caret, state.anchor);
      auto const high = std::max(state.caret, state.anchor);
      auto const prepared = _text_prepare(text, policy, value, low, high);
      if (!prepared.empty()) {
        changed = _text_replace(state, value, low, high, prepared, kind) || changed;
      }
    };
    auto const page_rows = static_cast<std::size_t>(std::max(1.0F, std::floor(view_h / line_h) - 1.0F));
    for (auto const& entry : _edit_events) {
      if (entry.target != id) {
        continue;
      }
      if (entry.is_preedit) {
        state.preedit = entry.preedit;
        state.preedit_start = entry.preedit_start;
        state.preedit_length = entry.preedit_length;
        state.activity = _time;
        continue;
      }
      auto const before = value.size();
      auto const was_changed = changed;
      auto const was_upstream = state.upstream;
      auto vertical = false;
      state.upstream = false;
      if (entry.is_text) {
        state.preedit.clear();
        auto text = std::string{};
        utf8::append(text, entry.codepoint);
        typed(text, _edit_kind::typed);
      } else {
        auto const shift = entry.mods.shift;
        auto const ctrl = entry.mods.control;
        auto const move = [&](text_pos to) {
          state.caret = to.offset;
          state.upstream = to.upstream;
          if (!shift) {
            state.anchor = to.offset;
          }
          _text_touch(state);
        };
        auto const step_rows = [&](std::size_t rows, bool up) {
          vertical = true;
          auto const now = line_of(*state.cache_lines, state.caret, was_upstream);
          auto const x = state.goal_x >= 0.0F ? state.goal_x : caret_x_on(*state.cache, now, state.caret);
          state.goal_x = x;
          if (up && now < rows) {
            move({0U, false});
          } else if (!up && now + rows > last_row()) {
            move({value.size(), false});
          } else {
            auto pos = offset_at_line(*state.cache, *state.cache_lines, up ? now - rows : now + rows, x);
            pos.offset = utf8::align_cluster_down(value, pos.offset);
            move(pos);
          }
        };
        switch (entry.code) {
          case key::enter:
            if (ctrl) {
              submitted = submitted || !entry.repeat;
            } else {
              typed("\n", _edit_kind::typed);
            }
            break;
          case key::tab:
            if (area.tab == tab_mode::spaces && !shift) {
              auto const low = std::min(state.caret, state.anchor);
              auto const begin = low == 0U ? std::string::npos : value.rfind('\n', low - 1U);
              auto const from = begin == std::string::npos ? std::size_t{0} : begin + 1U;
              auto const column = _count_points(std::string_view{value}.substr(from, low - from));
              auto const stop = static_cast<std::size_t>(std::max(1, area.tab_width));
              typed(std::string(stop - column % stop, ' '), _edit_kind::other);
            }
            break;
          case key::up:
            step_rows(1U, true);
            break;
          case key::down:
            step_rows(1U, false);
            break;
          case key::page_up:
          case key::page_down: {
            auto const up = entry.code == key::page_up;
            step_rows(page_rows, up);
            scroll.target = std::clamp(scroll.target + (up ? -1.0F : 1.0F) * static_cast<float>(page_rows) * line_h,
                                       0.0F, scroll.max);
            break;
          }
          case key::home:
          case key::end: {
            auto const home = entry.code == key::home;
            auto const& line = (*state.cache_lines)[line_of(*state.cache_lines, state.caret, was_upstream)];
            if (ctrl) {
              move({home ? std::size_t{0} : value.size(), false});
            } else if (home) {
              move({line.begin, false});
            } else {
              move({line.end, line.soft});
            }
            break;
          }
          default:
            _text_key(state, value, entry, changed, submitted, text_rules{}, &policy);
            break;
        }
      }
      if (!vertical) {
        state.goal_x = -1.0F;
      }
      if (changed != was_changed || value.size() != before) {
        lay_out();
      }
    }
  }
  auto const& layout = *state.cache;
  auto const& lines = *state.cache_lines;
  auto const row_count = lines.size();
  auto const total = static_cast<float>(row_count) * line_h + padding.vertical();
  auto const caret_row = line_of(lines, state.caret, state.upstream);
  auto const caret_at = caret_x_on(layout, caret_row, state.caret);
  if (_live) {
    if (inner_w > 0.0F && !area.wrap) {
      if (caret_at - state.scroll < 0.0F) {
        state.scroll = caret_at;
      } else if (caret_at - state.scroll > inner_w - 1.0F) {
        state.scroll = caret_at - (inner_w - 1.0F);
      }
    }
    auto const room = area.wrap ? 0.0F : std::max(0.0F, layout.size.x + 1.0F - inner_w);
    state.scroll = std::clamp(state.scroll, 0.0F, room);
    // The view follows the caret when the caret or the text moved.
    if (state.seen_caret != state.caret || changed) {
      state.seen_caret = state.caret;
      auto const top = caret_row == 0U ? 0.0F : padding.top + static_cast<float>(caret_row) * line_h;
      auto const bottom =
          caret_row + 1U == row_count ? total : padding.top + static_cast<float>(caret_row + 1U) * line_h;
      if (top < scroll.target) {
        scroll.target = top;
      } else if (bottom > scroll.target + view_h) {
        scroll.target = bottom - view_h;
      }
    }
  }
  if (changed || submitted) {
    _delivered = true;
  }
  result.changed = changed;
  result.submitted = submitted;

  auto const focused = result.focused;
  auto const first_row = static_cast<std::size_t>(
      std::max(0.0F, std::floor((std::min(scroll.value.value, scroll.target) - padding.top) / line_h) - 1.0F));
  auto const end_row = std::min(
      row_count, static_cast<std::size_t>(std::max(
                     0.0F, std::ceil((std::max(scroll.value.value, scroll.target) + view_h - padding.top) / line_h) +
                               1.0F)));
  auto const part = [&](std::string_view part_id, vec2 offset, int z) {
    node_options o;
    o.id = part_id;
    o.floating = true;
    o.offset = offset;
    o.layout_motion = motion::none;
    o.keep_inside = false;
    o.passes_pointer = true;
    o.virtual_item = true;
    o.z = z;
    return o;
  };
  auto const x0 = padding.left - state.scroll;
  auto const y_of = [&](std::size_t row) { return padding.top + static_cast<float>(row) * line_h; };
  auto const caret_xy = vec2{x0 + caret_at, y_of(caret_row)};
  if (_live && focused && _window_focused && !disabled) {
    _text_input_area = rect{origin.x + caret_xy.x, origin.y + caret_xy.y - scroll.value.value, 1.0F, line_h};
  }
  _scroll_extra const extra{.total = std::max(total, 0.0F)};
  auto const body = [&](std::size_t, std::size_t) {
    box({.id = "extent", .width = grow(), .height = px(total), .layout_motion = motion::none});
    auto const low = std::min(state.caret, state.anchor);
    auto const high = std::max(state.caret, state.anchor);
    for (auto row = first_row; row < end_row; ++row) {
      auto const key = scoped_id(row);
      auto const& line = lines[row];
      if (focused && low != high && low <= line.end && high > line.begin) {
        auto const a = caret_x_on(layout, row, std::max(low, line.begin));
        auto const b = caret_x_on(layout, row, std::min(high, line.end));
        auto const wide = b - a + (!line.soft && high > line.end ? size * 0.4F : 0.0F);
        if (wide > 0.0F) {
          auto o = part("selection", {x0 + a, y_of(row)}, 0);
          o.width = px(wide);
          o.height = px(line_h);
          o.fill = with_alpha_scaled(_t().accent, 0.45F);
          box(o);
        }
      }
      if (line.end > line.begin) {
        auto o = part("line", {x0, y_of(row)}, 1);
        o.height = px(line_h);
        o.text = text_style{.content = std::string_view{value}.substr(line.begin, line.end - line.begin),
                            .size = size,
                            .tint = tint,
                            .align = alignment::start};
        box(o);
      }
    }
    if (value.empty() && hint && !hint->content.empty()) {
      auto o = part("placeholder", {padding.left, padding.top}, 1);
      o.height = px(line_h);
      o.text = text_style{.content = hint->content,
                          .size = size,
                          .tint = hint->tint ? hint->tint : std::optional<color>{with_alpha_scaled(tint, 0.4F)},
                          .align = alignment::start};
      box(o);
    }
    if (focused && _window_focused && !state.preedit.empty() && _fonts != nullptr) {
      auto const wide = _fonts->measure(state.preedit, size).x;
      auto o = part("preedit", caret_xy, 2);
      o.height = px(line_h);
      o.width = px(wide);
      o.fill = options.fill;
      o.text = text_style{.content = state.preedit, .size = size, .tint = tint, .align = alignment::start};
      box(o);
      auto u = part("preedit_line", {caret_xy.x, caret_xy.y + line_h - 1.5F}, 3);
      u.width = px(wide);
      u.height = px(1.5F);
      u.fill = tint;
      box(u);
    }
    if (focused && _window_focused) {
      auto const blinks = _t().motion_scale > 0.0F;
      auto const phase = std::fmod(std::max(0.0, _time - state.activity), 1.06);
      auto o = part("caret", caret_xy, 4);
      o.width = px(1.0F);
      o.height = px(line_h);
      o.fill = !blinks || phase < 0.53 ? tint : color{0.0F, 0.0F, 0.0F, 0.0F};
      box(o);
      if (blinks) {
        auto const toggle = _time + (phase < 0.53 ? 0.53 : 1.06) - phase;
        _blink_next = _blink_next < 0.0 ? toggle : std::min(_blink_next, toggle);
      }
    }
  };
  _scroll_region(name, options, nullptr, body, &extra);
  return result;
}

MM_UI_INLINE bool context::radio(
    std::string_view name,
    int& selected,
    int index,
    std::string_view label,
    node_options options) {
  auto const _style = _own_style(options);
  auto const result = _choice_item(name, label, selected == index, true, key_use::none, std::move(options));
  if (_live && result.clicked) {
    _delivered = true;
    if (selected != index) {
      selected = index;
      return true;
    }
  }
  return false;
}

MM_UI_INLINE bool context::radio_group(
    std::string_view name,
    int& selected,
    std::span<std::string_view const> labels,
    node_options options) {
  return radio_group(name, selected, labels, axis::column, std::move(options));
}

MM_UI_INLINE bool context::radio_group(
    std::string_view name,
    int& selected,
    std::span<std::string_view const> labels,
    axis direction,
    node_options options) {
  auto const _style = _own_style(options);
  auto const count = _group_count(labels.size());
  options.id = name;
  if (!(options.gap > 0.0F)) {
    options.gap = direction == axis::row ? _t().spacing * 2.0F : _t().spacing * 0.25F;
  }
  auto const current = selected >= 0 && selected < count ? selected : -1;
  auto const stop = current >= 0 ? current : 0;
  auto next = selected;
  auto focus_to = -1;
  auto const group = _scope(options, direction);
  for (auto i = 0; i < count; ++i) {
    auto const key = scoped_id(i);
    auto const result = _choice_item("item", labels[static_cast<std::size_t>(i)], i == current, i == stop,
                                     key_use::arrows, {});
    if (!_live) {
      continue;
    }
    if (result.clicked) {
      next = i;
      focus_to = i;
    }
    if (result.step != 0 && i == stop) {
      next = _roving_index(result, i, count);
      focus_to = next;
    }
  }
  if (focus_to >= 0) {
    auto const key = scoped_id(focus_to);
    _focus = id_of("item");
    _delivered = true;
  }
  if (next != selected) {
    selected = next;
    return true;
  }
  return false;
}

MM_UI_INLINE bool context::radio_group(
    std::string_view name,
    int& selected,
    std::initializer_list<std::string_view> labels,
    node_options options) {
  return radio_group(name, selected, labels, axis::column, std::move(options));
}

MM_UI_INLINE bool context::radio_group(
    std::string_view name,
    int& selected,
    std::initializer_list<std::string_view> labels,
    axis direction,
    node_options options) {
  return radio_group(name, selected, std::span<std::string_view const>{labels.begin(), labels.size()}, direction,
                     std::move(options));
}

MM_UI_INLINE bool context::toggle(std::string_view name, bool& value, node_options options) {
  auto const _style = _own_style(options);
  _focusable_control(options, name);
  auto const height = std::round(_t().control_height * 0.8F);
  auto const own_fill = options.fill.a > 0.0F;
  if (!(options.radius > 0.0F)) {
    options.radius = height * 0.5F;
  }
  _control_defaults(options, std::round(_t().control_height * 1.6F), height);
  options.padding = 3.0F;
  options.align_items = alignment::center;
  options.cursor = cursor_shape::hand;
  auto const id = id_of(name);
  auto const result = _interaction(id, _off(options));
  auto changed = false;
  if (result.clicked) {
    value = !value;
    changed = true;
    _delivered = true;
  }
  auto const t = std::clamp(_control_spring(id, value ? 1.0F : 0.0F), 0.0F, 1.0F);
  if (!own_fill) {
    options.fill = lerp(_t().widget, _t().accent, t);
  }
  auto const knob = std::max(0.0F, (options.height.kind == size_kind::px ? options.height.value : height) - 6.0F);
  auto const track = _scope(options, axis::row);
  box({.id = "before", .width = grow(t), .height = grow(), .layout_motion = motion::pinned});
  box({.id = "knob",
       .width = px(knob),
       .height = grow(),
       .fill = lerp(_t().border, _t().on_accent, t),
       .radius = knob * 0.5F,
       .layout_motion = motion::pinned});
  box({.id = "after", .width = grow(1.0F - t), .height = grow(), .layout_motion = motion::pinned});
  return changed;
}

MM_UI_INLINE void context::progress(std::string_view name, float value, node_options options) {
  auto const _style = _own_style(options);
  auto const target = value > 0.0F ? std::min(value, 1.0F) : 0.0F;
  auto const t = std::clamp(_control_spring(id_of(name), target), 0.0F, 1.0F);
  _bar_defaults(options, name);
  auto const bar = _scope(options, axis::row);
  box({.id = "fill",
       .width = grow(t),
       .height = grow(),
       .fill = _t().accent,
       .radius = options.radius,
       .layout_motion = motion::pinned});
  box({.id = "rest", .width = grow(1.0F - t), .height = grow(), .layout_motion = motion::pinned});
}

MM_UI_INLINE void context::progress_busy(std::string_view name, progress_style style, node_options options) {
  auto const _style = _own_style(options);
  auto const period = style.period > 0.0F && std::isfinite(style.period) ? style.period : 1.6F;
  auto const length = std::isnan(style.length) ? 0.35F : std::clamp(style.length, 0.05F, 0.9F);
  auto phase = 0.5F;
  if (_t().motion_scale > 0.0F) {
    auto const run = std::fmod(_time / static_cast<double>(period), 1.0);
    phase = static_cast<float>(run < 0.0 ? 0.0 : run);
    phase = phase * phase * (3.0F - 2.0F * phase);
    if (_live) {
      auto const at = _time + 1.0 / 60.0;
      _blink_next = _blink_next < 0.0 ? at : std::min(_blink_next, at);
    }
  }
  auto const start = lerp(-length, 1.0F, phase);
  auto const from = std::clamp(start, 0.0F, 1.0F);
  auto const to = std::clamp(start + length, 0.0F, 1.0F);
  _bar_defaults(options, name);
  auto const bar = _scope(options, axis::row);
  box({.id = "before", .width = grow(from), .height = grow(), .layout_motion = motion::pinned});
  box({.id = "piece",
       .width = grow(to - from),
       .height = grow(),
       .fill = _t().accent,
       .radius = options.radius,
       .layout_motion = motion::pinned});
  box({.id = "after", .width = grow(1.0F - to), .height = grow(), .layout_motion = motion::pinned});
}

MM_UI_INLINE void context::separator(axis direction, node_options options) {
  auto const _style = _own_style(options);
  if (!(options.fill.a > 0.0F)) {
    options.fill = _t().border;
  }
  auto const horizontal = direction == axis::row;
  auto& along = horizontal ? options.width : options.height;
  auto& across = horizontal ? options.height : options.width;
  if (along.kind == size_kind::fit) {
    along = grow();
  }
  if (across.kind == size_kind::fit) {
    across = px(1.0F);
  }
  box(options);
}

MM_UI_INLINE void context::badge(std::string_view content, node_options options) {
  auto const _style = _own_style(options);
  if (!(options.fill.a > 0.0F)) {
    options.fill = _t().accent;
  }
  if (!(options.radius > 0.0F)) {
    options.radius = 999.0F;
  }
  if (!(options.padding.horizontal() > 0.0F) && !(options.padding.vertical() > 0.0F)) {
    options.padding = edges{_t().spacing, 1.0F};
  }
  if (!options.text) {
    options.text = text_style{.content = content, .size = std::round(_t().font_size * 0.85F), .tint = _t().on_accent};
  }
  options.text->content = content;
  box(options);
}

MM_UI_INLINE auto context::chip(
    std::string_view name,
    std::string_view label,
    chip_options style,
    node_options options) -> chip_result {
  auto const _style = _own_style(options);
  _focusable_control(options, name);
  auto const height = std::round(_t().control_height * 0.85F);
  if (options.height.kind == size_kind::fit && !(options.content.y > 0.0F)) {
    options.height = px(height);
  }
  if (!(options.fill.a > 0.0F)) {
    options.fill = style.selected ? lerp(_t().widget, _t().accent, 0.35F) : _t().widget;
  }
  if (!options.border) {
    options.border = border_style{_t().border, _t().border_width};
  }
  if (!(options.radius > 0.0F)) {
    options.radius = 999.0F;
  }
  options.padding = edges{_t().spacing * 1.25F, 0.0F, style.closable ? _t().spacing * 0.5F : _t().spacing * 1.25F, 0.0F};
  options.gap = _t().spacing * 0.5F;
  options.align_items = alignment::center;
  options.cursor = cursor_shape::hand;
  auto const id = id_of(name);
  auto const off = _off(options);
  auto const result = _interaction(id, off);
  auto const close = style.closable ? _interaction(hash_id("close", id), off) : interaction{};
  chip_result out{result.clicked, false};
  if (_live && style.closable && !off) {
    auto keyed = false;
    for (auto const& entry : _edit_events) {
      keyed = keyed || (entry.target == id && !entry.is_text && !entry.repeat &&
                        (entry.code == key::backspace || entry.code == key::delete_key));
    }
    if (close.clicked || keyed) {
      out.closed = true;
      _delivered = true;
    }
  }
  auto const outer = _scope(options, axis::row);
  if (!label.empty()) {
    box({.id = "label",
         .layout_motion = motion::pinned,
         .text = text_style{.content = label, .align = alignment::start}});
  }
  if (style.closable) {
    auto const size = std::max(8.0F, height - 8.0F);
    box({.id = "close",
         .width = px(size),
         .height = px(size),
         .fill = with_alpha_scaled(_t().border, 0.0F),
         .fill_hot = with_alpha_scaled(_t().border, 0.9F),
         .fill_active = _t().border,
         .radius = size * 0.5F,
         .interactive = true,
         .layout_motion = motion::pinned,
         .cursor = cursor_shape::hand,
         .keeps_focus = true,
         .text = text_style{.content = "\xC3\x97", .size = std::round(_t().font_size * 0.9F)}});
  }
  return out;
}

MM_UI_INLINE auto context::number_input(
    std::string_view name,
    double& value,
    number_options const& numbers,
    node_options options) -> interaction {
  auto const _style = _own_style(options);
  auto const range = _number_range_of(numbers);
  auto const id = id_of(name);
  auto const off = _off(options);
  auto const fixed = _number_fix(value, range);
  auto changed = false;
  if (_live && _number_differs(fixed, value)) {
    value = fixed;
    changed = true;
    _delivered = true;
  }
  auto const shown = _live ? value : fixed;
  auto& state = _control_of(id);
  state.wheel_stamp = _frame;
  if (_focus != id || _number_differs(shown, state.last)) {
    state.text = _number_text(shown, numbers.decimals);  // not edited, or changed by the application
  }
  auto result = text_edit(name, state.text, std::move(options));
  if (_live) {
    auto next = value;
    if (result.changed) {
      if (auto const parsed = _number_parse(state.text)) {
        next = _number_round(_number_fix(*parsed, range), numbers.decimals, range);
      }
    }
    auto steps = 0.0;
    for (auto const& entry : _edit_events) {
      if (entry.target != id || entry.is_text || off) {
        continue;
      }
      auto const amount = entry.mods.shift ? 5.0 : 1.0;
      if (entry.code == key::up) {
        steps += amount;
      } else if (entry.code == key::down) {
        steps -= amount;
      } else if (entry.code == key::page_up) {
        steps += 10.0;
      } else if (entry.code == key::page_down) {
        steps -= 10.0;
      }
    }
    if (_number_differs(steps, 0.0)) {
      next = _number_round(_number_fix(next + steps * range.step, range), numbers.decimals, range);
      state.text = _number_text(next, numbers.decimals);
    }
    if (_number_differs(next, value)) {
      value = next;
      changed = true;
      _delivered = true;
    }
    if (result.submitted) {
      state.text = _number_text(value, numbers.decimals);
    }
    state.last = value;
  }
  result.changed = changed;
  return result;
}

MM_UI_INLINE auto context::drag_value(
    std::string_view name,
    double& value,
    number_options const& numbers,
    node_options options) -> interaction {
  auto const _style = _own_style(options);
  auto const range = _number_range_of(numbers);
  auto const id = id_of(name);
  auto& state = _control_of(id);
  if (state.editing && _focus != id) {
    state.editing = false;
  }
  if (state.editing) {
    auto const result = number_input(name, value, numbers, std::move(options));
    if (state.select_all) {
      state.select_all = false;
      select_text(name, 0, state.text.size());
    }
    if (result.submitted) {
      state.editing = false;
    }
    return result;
  }
  auto const fixed = _number_fix(value, range);
  auto changed = false;
  if (_live && _number_differs(fixed, value)) {
    value = fixed;
    changed = true;
    _delivered = true;
  }
  _focusable_control(options, name);
  _control_defaults(options, _t().slider_width, _t().control_height);
  options.uses_keys = key_use::horizontal | key_use::page;
  options.cursor = cursor_shape::resize_h;
  auto result = _interaction(id, _off(options));
  if (_live) {
    auto next = value;
    if (result.pressed) {
      state.grab_value = value;
      state.dragged = false;
    }
    if (result.held && (state.dragged || std::abs(result.drag.x) > 3.0F)) {
      state.dragged = true;
      auto const span = range.high - range.low;
      auto const speed = numbers.drag_speed > 0.0 && std::isfinite(numbers.drag_speed) ? numbers.drag_speed
                         : std::isfinite(span)                                         ? span / 200.0
                                                                                       : range.step / 4.0;
      next = _number_round(_number_fix(state.grab_value + static_cast<double>(result.drag.x) * speed, range), numbers.decimals, range);
    }
    if (result.step != 0 || result.page != 0) {
      auto const amount = static_cast<double>(result.step) + 10.0 * static_cast<double>(result.page);
      next = _number_round(_number_fix(next + amount * range.step, range), numbers.decimals, range);
    }
    if (result.clicked) {
      if (!state.dragged) {
        state.editing = true;
        state.select_all = true;
        state.text = _number_text(next, numbers.decimals);
        _delivered = true;
      }
      state.dragged = false;
    }
    if (_number_differs(next, value)) {
      value = next;
      changed = true;
      _delivered = true;
    }
  }
  auto const text = _number_text(_live ? value : fixed, numbers.decimals);
  options.text = text_style{.content = text};
  box(options);
  result.changed = changed;
  return result;
}

MM_UI_INLINE bool context::stepper(
    std::string_view name,
    double& value,
    number_options const& numbers,
    node_options options) {
  auto const _style = _own_style(options);
  auto const range = _number_range_of(numbers);
  auto const id = id_of(name);
  auto& state = _control_of(id);
  auto const fixed = _number_fix(value, range);
  auto changed = false;
  if (_live && _number_differs(fixed, value)) {
    value = fixed;
    changed = true;
    _delivered = true;
  }
  auto const shown = _live ? value : fixed;
  options.id = name;
  if (!(options.gap > 0.0F)) {
    options.gap = _t().spacing * 0.5F;
  }
  options.align_items = alignment::center;
  auto const row_scope = _scope(options, axis::row);
  auto const part = [&](std::string_view part_name, std::string_view glyph, double direction) {
    auto const allowed = direction < 0.0 ? shown > range.low : shown < range.high;
    auto const result = button(part_name, {.width = px(_t().control_height),
                                           .text = text_style{.content = glyph,
                                                              .tint = allowed ? std::optional<color>{}
                                                                              : with_alpha_scaled(_t().text, 0.4F)}});
    if (!_live || !allowed) {
      return;
    }
    auto const apply = [&] {
      auto const next = _number_round(_number_fix(value + direction * range.step, range), numbers.decimals, range);
      if (_number_differs(next, value)) {
        value = next;
        changed = true;
        _delivered = true;
      }
    };
    if (result.pressed) {
      state.repeat_at = _time + 0.4;
      state.repeated = false;
    }
    if (result.held) {
      if (_time >= state.repeat_at) {
        state.repeat_at = _time + 0.08;
        state.repeated = true;
        apply();
      }
      _blink_next = _blink_next < 0.0 ? state.repeat_at : std::min(_blink_next, state.repeat_at);
    }
    if (result.clicked) {
      if (!state.repeated) {
        apply();
      }
      state.repeated = false;
    }
  };
  part("dec", "-", -1.0);
  auto const text = _number_text(_live ? value : shown, numbers.decimals);
  box({.id = "value",
       .width = fit(_t().control_height * 1.6F),
       .height = px(_t().control_height),
       .padding = edges{_t().spacing, 0.0F},
       .fill = _t().widget,
       .border = border_style{_t().border, _t().border_width},
       .radius = _t().radius,
       .text = text_style{.content = text}});
  part("inc", "+", 1.0);
  return changed;
}

MM_UI_INLINE bool context::range_slider(
    std::string_view name,
    float& low_value,
    float& high_value,
    float low,
    float high,
    node_options options) {
  return range_slider(name, low_value, high_value, low, high, axis::row, std::move(options));
}

MM_UI_INLINE bool context::range_slider(
    std::string_view name,
    float& low_value,
    float& high_value,
    float low,
    float high,
    axis direction,
    node_options options) {
  return range_slider(name, low_value, high_value, low, high, direction, slider_options{}, std::move(options));
}

MM_UI_INLINE bool context::range_slider(
    std::string_view name,
    float& low_value,
    float& high_value,
    float low,
    float high,
    slider_options const& kind,
    node_options options) {
  return range_slider(name, low_value, high_value, low, high, axis::row, kind, std::move(options));
}

MM_UI_INLINE bool context::range_slider(
    std::string_view name,
    float& low_value,
    float& high_value,
    float low,
    float high,
    axis direction,
    slider_options const& kind,
    node_options options) {
  auto const _style = _own_style(options);
  auto const vertical = direction == axis::column;
  auto const lowest = std::isfinite(low) ? low : 0.0F;
  auto const highest = std::isfinite(high) ? std::max(lowest, high) : lowest;
  auto const fix = [&](float v) { return std::isnan(v) ? lowest : std::clamp(v, lowest, highest); };
  auto const span = static_cast<double>(highest) - static_cast<double>(lowest);
  auto changed = false;
  auto const set = [&](float& v, float to) {
    if (std::isnan(v) || to < v || to > v) {
      v = to;
      changed = true;
      _delivered = true;
    }
  };
  auto const lo_fixed = fix(low_value);
  auto const hi_fixed = std::max(lo_fixed, fix(high_value));
  if (_live) {
    set(low_value, lo_fixed);
    set(high_value, hi_fixed);
  }
  options.id = name;
  options.interactive = true;
  auto& length = vertical ? options.height : options.width;
  if (length.kind == size_kind::fit && !((vertical ? options.content.y : options.content.x) > 0.0F)) {
    length = grow(1.0F, _t().slider_width);
  }
  if (vertical) {
    _control_defaults(options, _t().control_height, _t().slider_width);
  } else {
    _control_defaults(options, _t().slider_width, _t().control_height);
  }
  options.padding = 0.0F;
  auto const id = id_of(name);
  auto const off = _off(options);
  auto const track_result = _interaction(id, off);
  auto& state = _control_of(id);
  auto const lo_id = hash_id("lo", hash_id("lo_box", hash_id("lo_row", id)));
  auto const hi_id = hash_id("hi", hash_id("hi_box", hash_id("hi_row", id)));
  auto const lo_result = _interaction(lo_id, off);
  auto const hi_result = _interaction(hi_id, off);
  auto const share = [&](float v) {
    return span > 0.0 ? static_cast<float>(std::clamp((static_cast<double>(v) - static_cast<double>(lowest)) / span, 0.0, 1.0))
                      : 0.0F;
  };
  if (_live && span > 0.0) {
    auto const track = _presented(id);
    auto const travel = vertical ? track.h : track.w;
    auto const along = [&](vec2 p) { return vertical ? track.y + track.h - p.y : p.x - track.x; };
    if (lo_result.pressed) {
      state.which = 0;
    }
    if (hi_result.pressed) {
      state.which = 1;
    }
    if (track_result.pressed && travel > 0.0F) {
      auto const centre_lo = share(low_value) * travel;
      auto const centre_hi = share(high_value) * travel;
      auto const at = along(_press_position);
      state.which = !(centre_lo < centre_hi)                           ? (at < centre_lo ? 0 : 1)
                    : std::abs(at - centre_lo) <= std::abs(at - centre_hi) ? 0
                                                                            : 1;
    }
    if ((track_result.held || lo_result.held || hi_result.held) && travel > 0.0F) {
      auto const t = std::clamp(along(_pointer) / travel, 0.0F, 1.0F);
      auto const v = static_cast<float>(static_cast<double>(lowest) + static_cast<double>(t) * span);
      if (state.which == 0) {
        set(low_value, std::min(v, high_value));
      } else {
        set(high_value, std::max(v, low_value));
      }
    }
    auto const key_move = [&](interaction const& result, float& own, float least, float most) {
      if (result.step == 0 && result.page == 0) {
        return;
      }
      auto const delta = (static_cast<double>(result.step) / 20.0 + static_cast<double>(result.page) / 10.0) * span;
      auto const moved = std::clamp(static_cast<double>(own) + delta, static_cast<double>(least), static_cast<double>(most));
      set(own, static_cast<float>(moved));
    };
    key_move(lo_result, low_value, lowest, high_value);
    key_move(hi_result, high_value, low_value, highest);
  }
  auto const t_lo = share(_live ? low_value : lo_fixed);
  auto const t_hi = std::max(t_lo, share(_live ? high_value : hi_fixed));
  auto const radius = std::max(0.0F, _t().radius - 2.0F);
  auto const outer = _scope(options, axis::stack);
  auto const thin = _thin_now(id_of(name), lo_result.hovered || lo_result.held || hi_result.hovered || hi_result.held);
  if (vertical) {
    _handle_fill_layer(1.0F - t_hi, 1.0F - t_lo, false, radius, thin, true);
  } else {
    _handle_fill_layer(t_lo, t_hi, false, radius, thin);
  }
  for (auto const which : {0, 1}) {
    node_options h;
    h.interactive = true;
    h.focusable = true;
    h.uses_keys = (vertical ? key_use::vertical : key_use::horizontal) | key_use::page;
    auto const t_own = which == 0 ? t_lo : t_hi;
    _handle_layer(which == 0 ? "lo_row" : "hi_row", which == 0 ? "lo_box" : "hi_box", which == 0 ? "lo" : "hi",
                  vertical ? 1.0F - t_own : t_own, radius, h, thin, vertical);
  }
  if (kind.value_label) {
    _value_label(*kind.value_label, {low_value, high_value}, vertical ? 1.0F - t_hi : t_lo,
                 vertical ? 1.0F - t_lo : t_hi, false, false, thin, vertical);
  }
  return changed;
}

MM_UI_INLINE bool context::tabs(
    std::string_view name,
    int& active,
    std::span<std::string_view const> labels,
    node_options options) {
  auto const _style = _own_style(options);
  auto const count = _group_count(labels.size());
  options.id = name;
  if (!(options.gap > 0.0F)) {
    options.gap = 2.0F;
  }
  auto const current = active >= 0 && active < count ? active : -1;
  auto const stop = current >= 0 ? current : 0;
  auto next = active;
  auto focus_to = -1;
  auto const bar = _scope(options, axis::row);
  for (auto i = 0; i < count; ++i) {
    auto const key = scoped_id(i);
    node_options o;
    o.id = "tab";
    o.height = px(_t().control_height);
    o.padding = edges{_t().spacing * 1.5F, 0.0F};
    o.fill = with_alpha_scaled(_t().widget, 0.0F);
    o.fill_hot = with_alpha_scaled(_t().widget, 0.6F);
    o.fill_active = with_alpha_scaled(_t().widget, 0.9F);
    o.radius = _t().radius;
    o.interactive = true;
    o.focusable = i == stop;
    o.uses_keys = key_use::arrows;
    o.cursor = cursor_shape::hand;
    auto const result = _interaction(id_of("tab"));
    auto const on = i == current;
    {
      auto const item = _scope(o, axis::column);
      box({.id = "label",
           .height = grow(),
           .layout_motion = motion::pinned,
           .text = text_style{.content = labels[static_cast<std::size_t>(i)],
                              .tint = on ? _t().text : with_alpha_scaled(_t().text, 0.65F)}});
      box({.id = "line",
           .width = grow(),
           .height = px(2.0F),
           .fill = _t().accent,
           .radius = 1.0F,
           .visible = on,
           .layout_motion = motion::pinned});
    }
    if (!_live) {
      continue;
    }
    if (result.clicked) {
      next = i;
      focus_to = i;
    }
    if (result.step != 0 && i == stop) {
      next = _roving_index(result, i, count);
      focus_to = next;
    }
  }
  if (focus_to >= 0) {
    auto const key = scoped_id(focus_to);
    _focus = id_of("tab");
    _delivered = true;
  }
  if (next != active) {
    active = next;
    return true;
  }
  return false;
}

MM_UI_INLINE bool context::tabs(
    std::string_view name,
    int& active,
    std::initializer_list<std::string_view> labels,
    node_options options) {
  auto const _style = _own_style(options);
  return tabs(name, active, std::span<std::string_view const>{labels.begin(), labels.size()}, std::move(options));
}

MM_UI_INLINE bool context::shortcut(chord const& what, shortcut_options const& options) {
  return _shortcut_fire(what, options.scope, options.enabled, options.repeat, false);
}

MM_UI_INLINE bool context::shortcut(std::string_view what, shortcut_options const& options) {
  auto const parsed = parse_chord(what);
  if (!parsed) {
    _misuse = true;
    return false;
  }
  return shortcut(*parsed, options);
}

MM_UI_INLINE bool context::shortcut(chord const& what, shortcut_scope where) { return shortcut(what, shortcut_options{.scope = where}); }

MM_UI_INLINE bool context::shortcut(std::string_view what, shortcut_scope where) { return shortcut(what, shortcut_options{.scope = where}); }

MM_UI_INLINE bool context::debug_overlay(debug_options const& options) {
  if (!_debug.started) {
    _debug.started = true;
    _debug.visible = options.start_visible;
  }
  if (options.toggle && shortcut(*options.toggle)) {
    _debug.visible = !_debug.visible;
  }
  if (!_debug.visible) {
    return false;
  }
  if (_live) {
    _debug.active = true;
    _debug.options = options;
  }
  if (options.stats) {
    _debug_panel();
  }
  return true;
}

MM_UI_INLINE void context::set_debug_overlay(bool visible) noexcept {
  _debug.started = true;
  _debug.visible = visible;
}

MM_UI_INLINE void context::set_debug_clock(std::function<double()> now) { _debug.clock = std::move(now); }

MM_UI_INLINE void context::post_global_key(key_changed const& pressed) {
  if (_shared == nullptr || !pressed.down) {
    return;
  }
  auto const what = chord{pressed.code, pressed.mods};
  auto const local_wins = std::any_of(_shortcut_regs.begin(), _shortcut_regs.end(), [&](_shortcut_reg const& reg) {
    return reg.code == what.packed() && reg.scope != shortcut_scope::global &&
           (reg.scope != shortcut_scope::focus || _focus_chain_has(_focus, reg.node));
  });
  _shared->_global_keys.push_back({what, pressed.repeat, _focus_claims(what), false, local_wins, this});
}

MM_UI_INLINE bool context::menu_item(std::string_view name, menu_item_options const& item) {
  if (_menu_stack.empty()) {
    _misuse = true;
    return false;
  }
  auto const result = _menu_row(name, item, false);
  auto const fired = item.accelerator && item.enabled &&
                     _shortcut_fire(*item.accelerator, item.accelerator_scope, true, false, true);
  if (_live && item.enabled && (result.clicked || fired)) {
    if (!item.keep_open) {
      _menu_close_chain();
    }
    return true;
  }
  return false;
}

MM_UI_INLINE void context::menu_separator() {
  if (_menu_stack.empty()) {
    _misuse = true;
    return;
  }
  box({.width = grow(), .height = px(1.0F), .margin = edges{0.0F, _t().spacing * 0.5F}, .fill = _t().border});
}

MM_UI_INLINE void context::host_access::set_native_window_hook(native_window_hook hook) { _c._host_set_native_window_hook(std::move(hook)); }

MM_UI_INLINE void context::host_access::set_popup_hook(os_popup_hook hook) { _c._host_set_popup_hook(std::move(hook)); }

MM_UI_INLINE void context::_host_pointer_regions(std::vector<rect>& out) const {
  out.clear();
  for (auto const& hit : _hits) {
    if (auto const area = intersect(hit.area, hit.clip); area.w > 0.0F && area.h > 0.0F) {
      out.push_back(area);
    }
  }
}

MM_UI_INLINE bool context::_host_take_chain_closed() noexcept { return std::exchange(_chain_closed, false); }

MM_UI_INLINE auto context::_host_take_card_drag() noexcept -> id_type { return std::exchange(_card_drag, id_type{0}); }

MM_UI_INLINE std::size_t context::_debug_panel_state_count(id_type panel) const {
  auto count = std::size_t{0};
  for (auto const& entry : _texts) {
    count += entry.second.panel == panel ? 1U : 0U;
  }
  for (auto const& entry : _scrolls) {
    count += entry.second.panel == panel ? 1U : 0U;
  }
  for (auto const& entry : _docks) {
    count += entry.second.owner_panel == panel ? 1U : 0U;
  }
  return count;
}

MM_UI_INLINE void context::_host_foreign_drag_end() noexcept {
  if (_foreign.pane == 0U) {
    return;
  }
  for (auto& entry : _docks) {
    entry.second.pending = {};
    entry.second.armed = {};
  }
  _foreign = {};
}

MM_UI_INLINE void context::_host_release_card(id_type pane) {
  if (auto const found = _panes.find(pane); found != _panes.end()) {
    found->second.torn = false;
  }
}

MM_UI_INLINE bool context::_host_foreign_drop() {
  auto docked = false;
  if (_foreign.pane != 0U) {
    auto const home = _panes.find(_foreign.pane);
    auto const found = home != _panes.end() ? _docks.find(home->second.home) : _docks.end();
    if (found != _docks.end()) {
      auto& space = found->second;
      if (space.armed.where != dock::zone::none && dock::same_target(_dock_find(space, space.armed), space.armed) &&
          space.tree.dock(_foreign.pane, space.armed)) {
        if (space.armed.where != dock::zone::center) {
          space.maximized = 0U;
        }
        space.drop = {};
        home->second.torn = false;  // the card is declared no more: it goes
        docked = true;
        _lend_to_here(_foreign.pane, space, _foreign.pane);
      }
    }
    if (!docked && _shared != nullptr && _shared->has(_foreign.pane)) {
      // A card of another window: dock it at the target of the space that shows one.
      for (auto& entry : _docks) {
        auto& space = entry.second;
        auto const local = hash_id(_shared->_panels.find(_foreign.pane)->second.name, space.id);
        if (space.armed.where != dock::zone::none &&
            dock::same_target(_dock_find(space, space.armed), space.armed) &&
            space.tree.dock(local, space.armed)) {
          if (space.armed.where != dock::zone::center) {
            space.maximized = 0U;
          }
          space.drop = {};
          docked = true;
          _lend_to_here(_foreign.pane, space, local);
          break;
        }
      }
    }
  }
  if (!docked && _foreign.pane != 0U && _foreign_inside_window()) {
    docked = _foreign_as_pane();
  }
  _host_foreign_drag_end();
  return docked;
}

MM_UI_INLINE void context::_host_window_grip(grip_style const& style) {
  auto const id = id_of("window_grip");
  auto const result = _interaction(id);
  _grip_declared = true;
  if (_live) {
    if (result.pressed) {
      _window_grab = _size;
    }
    if (result.held) {
      _window_request = vec2{std::max(1.0F, _window_grab.x + result.drag.x),
                             std::max(1.0F, _window_grab.y + result.drag.y)};
    }
  }
  box({.id = "window_grip",
       .width = px(style.size),
       .height = px(style.size),
       .floating = true,
       .offset = {std::max(0.0F, _size.x - style.size), std::max(0.0F, _size.y - style.size)},
       .fill = style.visible ? _t().border : color{0.0F, 0.0F, 0.0F, 0.0F},
       .radius = 4.0F,
       .interactive = true,
       .layout_motion = motion::none,
       .cursor = cursor_shape::resize_diagonal,
       .z = 1 << 20});
}

MM_UI_INLINE auto context::_host_window_grip_rect() const -> std::optional<rect> {
  return _grip_declared ? std::optional{presented_of("window_grip")} : std::nullopt;
}

MM_UI_INLINE void context::_host_window_drag(std::string_view name) {
  _drag_id = id_of(name);
  _drag_declared = true;
}

MM_UI_INLINE auto context::_host_window_drag_rect() const -> std::optional<rect> {
  return _drag_declared ? std::optional{_presented(_drag_id)} : std::nullopt;
}

MM_UI_INLINE auto context::_control_of(id_type id) -> _control_state& {
  if (_frame > _controls_pruned + 512U) {
    _controls_pruned = _frame;
    for (auto it = _controls.begin(); it != _controls.end();) {
      it = it->second.used + 256U < _frame ? _controls.erase(it) : std::next(it);
    }
  }
  auto& state = _controls[id];
  state.used = _frame;
  return state;
}

MM_UI_INLINE float context::_control_spring(id_type id, float target) {
  auto& state = _control_of(id);
  if (!state.known) {
    state.known = true;
    state.value.snap(target);
    state.before = state.value;
    state.stepped = _frame;
    return target;
  }
  auto const channel = _make_channel(_t().response.layout);
  if (state.stepped != _frame) {
    state.stepped = _frame;
    state.before = state.value;
    state.value.target = target;
    _control_moving = _step(state.value, channel, 0.001F, _snap) || _control_moving;
  } else if (target < state.value.target || target > state.value.target) {
    state.value = state.before;
    state.value.target = target;
    _control_moving = _step(state.value, channel, 0.001F, _snap) || _control_moving;
  }
  return state.value.value;
}

MM_UI_INLINE auto context::_choice_item(
    std::string_view name,
    std::string_view label,
    bool on,
    bool tab_stop,
    key_use keys,
    node_options options) -> interaction {
  auto const _style = _own_style(options);
  options.id = name;
  options.interactive = true;
  options.focusable = tab_stop;
  options.uses_keys = keys;
  options.cursor = cursor_shape::hand;
  options.align_items = alignment::center;
  options.gap = _t().spacing;
  if (!(options.padding.horizontal() > 0.0F)) {
    options.padding = edges{_t().spacing * 0.5F, 0.0F};
  }
  if (options.height.kind == size_kind::fit && !(options.content.y > 0.0F)) {
    options.height = px(_t().control_height);
  }
  if (!(options.radius > 0.0F)) {
    options.radius = _t().radius;
  }
  options.fill = with_alpha_scaled(_t().widget, 0.0F);
  options.fill_hot = with_alpha_scaled(_t().widget, 0.6F);
  options.fill_active = with_alpha_scaled(_t().widget, 0.9F);
  auto const result = _interaction(id_of(name), _off(options));
  auto const size = std::round(_t().control_height * 0.64F);
  auto const item = _scope(options, axis::row);
  {
    auto const dot = _scope({.id = "dot",
                             .width = px(size),
                             .height = px(size),
                             .padding = size * 0.25F,
                             .fill = _t().widget,
                             .border = border_style{_t().border, _t().border_width},
                             .radius = size * 0.5F,
                             .layout_motion = motion::pinned},
                            axis::stack);
    box({.id = "mark",
         .width = grow(),
         .height = grow(),
         .fill = _t().accent,
         .radius = size * 0.25F,
         .visible = on,
         .layout_motion = motion::pinned});
  }
  if (!label.empty()) {
    box({.id = "label",
         .layout_motion = motion::pinned,
         .text = text_style{.content = label, .align = alignment::start}});
  }
  return result;
}

MM_UI_INLINE void context::_region_floor(node_options& options) const {
  if (options.width.kind == size_kind::grow && !(options.width.min > 0.0F)) {
    options.width.min = _t().region_min_width;
  }
  if (options.height.kind == size_kind::grow && !(options.height.min > 0.0F)) {
    options.height.min = _t().region_min_height;
  }
}

MM_UI_INLINE void context::_bar_defaults(node_options& options, std::string_view name) const {
  options.id = name;
  if (options.width.kind == size_kind::fit && !(options.content.x > 0.0F)) {
    options.width = grow(1.0F, _t().slider_width);
  }
  if (options.height.kind == size_kind::fit && !(options.content.y > 0.0F)) {
    options.height = px(std::max(4.0F, std::round(_t().control_height * 0.28F)));
  }
  if (!(options.fill.a > 0.0F)) {
    options.fill = _t().widget;
  }
  if (!options.border) {
    options.border = border_style{_t().border, _t().border_width};
  }
  if (!(options.radius > 0.0F)) {
    options.radius = 999.0F;
  }
  options.padding = 0.0F;
}

MM_UI_INLINE int context::_group_count(std::size_t size) noexcept {
  return static_cast<int>(std::min<std::size_t>(size, std::size_t{1} << 30U));
}

MM_UI_INLINE int context::_roving_index(interaction const& result, int current, int count) noexcept {
  if (count <= 0) {
    return current;
  }
  if (result.step <= -1000) {
    return 0;
  }
  if (result.step >= 1000) {
    return count - 1;
  }
  auto const size = static_cast<long long>(count);
  auto const moved = static_cast<long long>(current) + static_cast<long long>(result.step_x) +
                     static_cast<long long>(result.step_y);
  return static_cast<int>(((moved % size) + size) % size);
}

MM_UI_INLINE auto context::_number_range_of(number_options const& numbers) noexcept -> _number_range {
  constexpr auto big = std::numeric_limits<double>::max();
  _number_range range;
  range.low = std::isnan(numbers.low) ? -big : std::clamp(numbers.low, -big, big);
  range.high = std::isnan(numbers.high) ? big : std::clamp(numbers.high, -big, big);
  range.high = std::max(range.low, range.high);
  auto const step = std::abs(numbers.step);
  range.step = step > 0.0 && std::isfinite(step) ? step : 1.0;
  return range;
}

MM_UI_INLINE bool context::_number_differs(double a, double b) noexcept {
  return a < b || a > b || std::isnan(a) != std::isnan(b);
}

MM_UI_INLINE double context::_number_fix(double v, _number_range const& range) noexcept {
  if (std::isnan(v)) {
    v = 0.0;
  } else if (std::isinf(v)) {
    v = v > 0.0 ? std::numeric_limits<double>::max() : std::numeric_limits<double>::lowest();
  }
  return std::clamp(v, range.low, range.high);
}

MM_UI_INLINE double context::_number_round(double v, int decimals, _number_range const& range) noexcept {
  if (decimals < 0 || !std::isfinite(v)) {
    return v;
  }
  auto const scale = std::pow(10.0, static_cast<double>(std::min(decimals, 12)));
  auto const scaled = v * scale;
  return std::abs(scaled) < 1.0e15 ? std::clamp(std::round(scaled) / scale, range.low, range.high) : v;
}

MM_UI_INLINE std::string context::_number_text(double v, int decimals) {
  if (!(v < 0.0 || v > 0.0)) {
    v = 0.0;  // no "-0"
  }
  std::array<char, 512> buffer{};
  auto done = decimals >= 0 ? std::to_chars(buffer.data(), buffer.data() + buffer.size(), v,
                                            std::chars_format::fixed, std::min(decimals, 12))
                            : std::to_chars(buffer.data(), buffer.data() + buffer.size(), v);
  if (done.ec != std::errc{}) {
    done = std::to_chars(buffer.data(), buffer.data() + buffer.size(), v);
  }
  return done.ec == std::errc{} ? std::string{buffer.data(), done.ptr} : std::string{"0"};
}

MM_UI_INLINE std::optional<double> context::_number_parse(std::string_view text) noexcept {
  while (!text.empty() && text.front() == ' ') {
    text.remove_prefix(1);
  }
  while (!text.empty() && text.back() == ' ') {
    text.remove_suffix(1);
  }
  if (text.size() > 1 && text.front() == '+' && (text[1] == '.' || (text[1] >= '0' && text[1] <= '9'))) {
    text.remove_prefix(1);
  }
  if (text.empty()) {
    return std::nullopt;
  }
  auto v = 0.0;
  auto const done = std::from_chars(text.data(), text.data() + text.size(), v);
  if (done.ec != std::errc{} || done.ptr != text.data() + text.size() || !std::isfinite(v)) {
    return std::nullopt;
  }
  return v;
}

MM_UI_INLINE auto context::_state_table::find(id_type id) noexcept -> _node_state* {
  auto i = _slot_of(id);
  while (_slots[i].id != 0U) {
    if (_slots[i].id == id) {
      return &_states[_slots[i].index];
    }
    i = (i + 1U) & _mask();
  }
  return nullptr;
}

MM_UI_INLINE auto context::_state_table::find(id_type id) const noexcept -> _node_state const* {
  return const_cast<_state_table*>(this)->find(id);
}

MM_UI_INLINE auto context::_state_table::obtain(id_type id, std::uint32_t& hint) -> _node_state& {
  if (hint < _states.size() && _states[hint].id == id) {
    return _states[hint];
  }
  auto& state = obtain(id);
  hint = static_cast<std::uint32_t>(&state - _states.data());
  return state;
}

MM_UI_INLINE auto context::_state_table::obtain(id_type id) -> _node_state& {
  if (auto* const found = find(id)) {
    return *found;
  }
  if ((_states.size() + 1U) * 4U > _slots.size() * 3U) {
    _rebuild(_slots.size() * 2U);
  }
  _slots[_free_slot(id)] = {id, static_cast<std::uint32_t>(_states.size())};
  auto& state = _states.emplace_back();
  state.id = id;
  return state;
}

MM_UI_INLINE void context::_state_table::collect(std::uint64_t oldest) {
  std::erase_if(_states, [oldest](_node_state const& s) { return s.seen < oldest; });
  _rebuild(_slots.size());
}

MM_UI_INLINE std::size_t context::_state_table::_slot_of(id_type id) const noexcept {
  return (id ^ (id >> 29U)) & _mask();
}

MM_UI_INLINE std::size_t context::_state_table::_free_slot(id_type id) const noexcept {
  auto i = _slot_of(id);
  while (_slots[i].id != 0U) {
    i = (i + 1U) & _mask();
  }
  return i;
}

MM_UI_INLINE void context::_state_table::_rebuild(std::size_t capacity) {
  _slots.assign(capacity, slot{});
  for (std::size_t k = 0; k < _states.size(); ++k) {
    _slots[_free_slot(_states[k].id)] = {_states[k].id, static_cast<std::uint32_t>(k)};
  }
}

MM_UI_INLINE float context::_clean_width(float width) noexcept {
  return std::isfinite(width) && width > 0.0F ? std::min(width, 1.0e7F) : 0.0F;
}

MM_UI_INLINE auto context::_target_rect(id_type id) const -> rect const* {
  auto const* state = _states.find(id);
  return state != nullptr && state->has_target ? &state->target : nullptr;
}

MM_UI_INLINE void context::_fling_note(
    float& fling,
    double& last,
    double time,
    float amount,
    scroll_inertia_style const& style) noexcept {
  auto const gap = time - last;
  if (!(gap < 0.0 || gap > 0.0) && std::isfinite(gap)) {
    return;
  }
  last = time;
  if (!(gap > 0.0) || !(gap <= static_cast<double>(style.window)) || !std::isfinite(amount)) {
    fling = 0.0F;
    return;
  }
  auto const speed = static_cast<float>(static_cast<double>(amount) / std::max(gap, 1.0 / 240.0)) * style.gain;
  if (!std::isfinite(speed) || fling * speed < 0.0F) {
    fling = 0.0F;
  }
  auto const limit = std::max(0.0F, style.max_speed);
  fling = std::clamp(std::isfinite(speed) ? 0.5F * fling + 0.5F * speed : 0.0F, -limit, limit);
}

MM_UI_INLINE bool context::_fling_step(
    float& target,
    float max,
    float& fling,
    double since,
    float dt,
    scroll_inertia_style const& style) noexcept {
  if (!(fling < 0.0F || fling > 0.0F)) {
    return false;
  }
  if (!(since > static_cast<double>(style.window))) {
    return true;
  }
  auto const next = std::clamp(target + fling * dt, 0.0F, max);
  auto const blocked = (fling > 0.0F && next >= max) || (fling < 0.0F && next <= 0.0F);
  target = next;
  fling *= std::exp(-dt / std::max(style.decay, 1.0e-3F));
  if (blocked || std::abs(fling) < 8.0F || !std::isfinite(fling)) {
    fling = 0.0F;
  }
  return fling < 0.0F || fling > 0.0F;
}

MM_UI_INLINE bool context::_scroll_by(_scroll_state& state, float amount) noexcept {
  if (!std::isfinite(amount)) {
    return false;
  }
  auto const next = std::clamp(state.target + amount, 0.0F, state.max);
  if (!(next < state.target || next > state.target)) {
    return false;
  }
  state.target = next;
  return true;
}

MM_UI_INLINE bool context::_scroll_by_x(_scroll_state& state, float amount) noexcept {
  if (!std::isfinite(amount)) {
    return false;
  }
  auto const next = std::clamp(state.x_target + amount, 0.0F, state.x_max);
  if (!(next < state.x_target || next > state.x_target)) {
    return false;
  }
  state.x_target = next;
  return true;
}

MM_UI_INLINE auto context::_data_of(id_type id) -> _data_state& {
  if (_frame > _data_pruned + 512U) {
    _data_pruned = _frame;
    for (auto it = _data.begin(); it != _data.end();) {
      it = it->second.used + 4096U < _frame ? _data.erase(it) : std::next(it);
    }
  }
  auto& state = _data[id];
  state.used = _frame;
  return state;
}

MM_UI_INLINE void context::_show_row(_scroll_state& scroll, std::size_t row, float row_height) noexcept {
  if (!(scroll.view > 0.0F)) {
    return;
  }
  auto const top = static_cast<float>(static_cast<double>(row) * static_cast<double>(row_height));
  auto const bottom = top + row_height;
  if (top < scroll.target) {
    scroll.target = top;
  } else if (bottom > scroll.target + scroll.view) {
    scroll.target = bottom - scroll.view;
  }
  // A jump of more than two views does not walk: the rows are there at once.
  if (std::abs(scroll.target - scroll.value.value) > 2.0F * scroll.view) {
    scroll.value.snap(scroll.target);
  }
}

MM_UI_INLINE auto context::_data_row(
    interaction const& pointer,
    id_type view,
    _data_state& st,
    select_mode mode,
    std::unordered_set<std::uint64_t>& selected,
    std::size_t row,
    std::uint64_t key,
    fn_ref<std::uint64_t(std::size_t)> key_at) -> _row_input {
  auto out = _row_input{};
  if (!_live) {
    return out;
  }
  auto const plain = !pointer.mods.control && !pointer.mods.shift;
  if (pointer.pressed) {
    _focus = view;
    _focus_visible = false;
    if (mode == select_mode::multi && plain && selected.size() > 1U && selected.contains(key)) {
      st.defer_key = key;  // a press on a selected row may start a drag of all
      st.cursor.valid = true;
      st.cursor.key = key;
      st.cursor.row = row;
    } else {
      st.defer_key = 0;
      out.selection_changed = select_row(mode, selected, st.cursor, row, key, pointer.mods, key_at);
    }
  }
  if (pointer.clicked) {
    if (st.defer_key == key) {
      out.selection_changed = select_row(mode, selected, st.cursor, row, key, {}, key_at) || out.selection_changed;
    }
    st.defer_key = 0;
    out.activated = pointer.clicks >= 2;
  }
  if (pointer.released) {
    st.defer_key = 0;
  }
  if (pointer.right_clicked) {
    out.right_clicked = true;
    out.at = pointer.at;
  }
  return out;
}

MM_UI_INLINE auto context::_selected_fill(bool on, float strength) const noexcept -> color {
  return with_alpha_scaled(_t().accent, on ? strength : 0.0F);
}

MM_UI_INLINE void context::_fix_after_toggle(
    _data_state& st,
    std::size_t row,
    std::size_t removed,
    std::size_t added) noexcept {
  auto& c = st.cursor;
  if (c.valid && c.row > row) {
    if (removed > 0U && c.row <= row + removed) {
      c.row = row;  // inside what was collapsed: the node itself
      c.key = 0;    // fix_cursor reads the key of the node again
    } else if (removed > 0U) {
      c.row -= removed;
    } else {
      c.row += added;
    }
  }
  if (c.anchor_valid && c.anchor_row > row) {
    if (removed > 0U && c.anchor_row <= row + removed) {
      c.anchor_valid = false;
    } else if (removed > 0U) {
      c.anchor_row -= removed;
    } else {
      c.anchor_row += added;
    }
  }
}

MM_UI_INLINE auto context::_tree(
    std::string_view name,
    node_options options,
    tree_style const& style,
    std::unordered_set<std::uint64_t>& selected,
    tree_model const& model,
    fn_ref<void(std::uint64_t, tree_row const&)> body) -> tree_result {
  auto const _style = _own_style(options);
  auto result = tree_result{};
  auto const id = id_of(name);
  auto& st = _data_of(id);
  auto const h = std::max(1.0F, style.item_height);
  auto const indent = std::max(0.0F, style.indent);
  auto const off = options.disabled || _disabled_depth > 0U;
  if (st.collapse_all) {
    st.collapse_all = false;
    st.index.collapse_all(model);
  }
  st.index.refresh(model);
  for (auto const& path : st.pending) {
    (void)st.index.expand_path(path, model);
  }
  st.pending.clear();
  auto const key_at = [&](std::size_t r) -> std::uint64_t {
    auto const entry = st.index.at(r, model);
    return entry ? entry->key : 0U;
  };
  fix_cursor(st.cursor, st.index.rows(), 64U, key_at);
  auto& scroll = _scrolls[id];
  auto const toggle = [&](std::size_t row, bool want) {
    auto const entry = st.index.at(row, model);
    if (!entry) {
      return;
    }
    auto const before = st.index.rows();
    auto const change = st.index.set_expanded(row, want, model);
    if (!change.changed) {
      return;
    }
    auto const after = st.index.rows();
    _fix_after_toggle(st, row, change.removed, after > before ? after - before : 0U);
    st.cursor.key = st.cursor.valid ? key_at(st.cursor.row) : 0U;
    result.expansion_changed = true;
    result.toggled = entry->key;
    _delivered = true;
  };
  if (_live && !off) {
    auto const nav = _data_keys(
      id, st, style.select, selected, st.index.rows(), h, scroll, key_at,
      [&](_edit_event const& entry, auto const& move) {
        if (entry.is_text) {
          if (!style.label) {
            return true;
          }
          auto const letter = _fold_letter(entry.codepoint);
          auto const first = [&](std::size_t r) -> char32_t {
            auto const text = style.label(key_at(r));
            auto at = std::size_t{0};
            return text.empty() ? char32_t{0} : _fold_letter(utf8::decode(text, at));
          };
          if (auto const found = find_prefix(st.index.rows(), st.cursor.valid ? st.cursor.row : no_row, letter, first,
                                             100000U)) {
            move(*found, modifiers{});
          }
          return true;
        }
        if (entry.code != key::left && entry.code != key::right) {
          return false;
        }
        if (!st.cursor.valid) {
          return true;
        }
        auto const at = st.index.at(st.cursor.row, model);
        if (!at) {
          return true;
        }
        if (entry.code == key::left) {
          if (at->expanded) {
            toggle(at->row, false);
          } else if (at->parent_row != no_row) {
            move(at->parent_row, entry.mods);
          }
        } else if (model.count(at->key) > 0U) {
          if (at->expanded) {
            move(at->row + 1U, entry.mods);
          } else {
            toggle(at->row, true);
          }
        }
        return true;
      });
    result.selection_changed = nav.selection_changed;
    if (nav.activated != 0U) {
      result.activated = nav.activated;
    }
    _delivered = _delivered || nav.moved || nav.selection_changed;
  }
  // A drag that was started: where it is, or that it ended.
  if (_live && st.drag_key != 0U) {
    if (_active != st.drag_node) {
      result.dropped = true;
      result.dragging = st.drag_key;
      result.drag_over = st.drag_over;
      result.drag_where = st.drag_where;
      st.drag_key = 0;
      st.drag_node = 0;
      _delivered = true;
    } else {
      st.drag_over = 0;
      auto const* area = _target_rect(id);
      if (area != nullptr && area->contains(_pointer)) {
        auto const y = static_cast<double>(_pointer.y - area->y + scroll.value.value);
        auto const r = y / static_cast<double>(h);
        if (r >= 0.0 && r < static_cast<double>(st.index.rows())) {
          auto const row = static_cast<std::size_t>(r);
          auto const part = r - static_cast<double>(row);
          st.drag_over = key_at(row);
          st.drag_where = part < 0.25 ? drop_where::before : (part > 0.75 ? drop_where::after : drop_where::inside);
        }
      }
      result.dragging = st.drag_key;
      result.drag_over = st.drag_over;
      result.drag_where = st.drag_where;
    }
  }
  auto const rows = _list_rows{st.index.rows(), h, style.overscan};
  options.focusable = true;
  options.uses_keys = key_use::arrows | key_use::page;
  auto toggle_row = no_row;
  auto toggle_want = false;
  auto const ring_on = _focus == id && focus_ring_visible();
  _scroll_region(name, std::move(options), &rows, [&](std::size_t first, std::size_t last) {
    for (auto r = first; r < last; ++r) {
      auto const entry = st.index.at(r, model);
      if (!entry) {
        continue;
      }
      auto const pushed = scoped_id(entry->key);
      auto const frame = _scope({.width = grow(),
                                 .height = px(h),
                                 .layout_motion = motion::none,
                                 .virtual_item = true},
                                axis::column);
      auto const has = model.count(entry->key) > 0U;
      auto const chosen = selected.contains(entry->key);
      auto const here = st.cursor.valid && st.cursor.key == entry->key;
      node_options o;
      o.id = "row";
      o.width = grow();
      o.height = grow();
      o.align_items = alignment::center;
      o.fill = _selected_fill(chosen);
      o.fill_hot = chosen ? _selected_fill(true, 0.4F) : with_alpha_scaled(_t().widget, 0.6F);
      o.fill_active = chosen ? _selected_fill(true, 0.5F) : with_alpha_scaled(_t().widget, 0.9F);
      o.radius = _t().radius;
      o.border = border_style{.tint = _t().accent, .width = here && ring_on ? 1.0F : 0.0F};
      o.interactive = true;
      o.layout_motion = motion::none;
      auto const row_id = id_of("row");
      auto const pointer = _interaction(row_id);
      auto const in_row = _data_row(pointer, id, st, style.select, selected, entry->row, entry->key, key_at);
      result.selection_changed = result.selection_changed || in_row.selection_changed;
      if (in_row.activated) {
        result.activated = entry->key;
        if (has) {
          toggle_row = entry->row;
          toggle_want = !entry->expanded;
        }
      }
      if (in_row.right_clicked) {
        result.context_key = entry->key;
        result.context_at = in_row.at;
      }
      if (_live && style.drag && st.drag_key == 0U && pointer.held) {
        auto const moved = pointer.drag;
        if (moved.x * moved.x + moved.y * moved.y > 16.0F) {
          st.drag_key = entry->key;
          st.drag_node = row_id;
          st.drag_over = 0;
          result.drag_started = true;
          result.dragging = entry->key;
        }
      }
      auto const line = _scope(o, axis::row);
      box({.id = "indent",
           .width = px(_t().spacing * 0.5F + static_cast<float>(entry->depth) * indent),
           .layout_motion = motion::none});
      {
        node_options c;
        c.id = "mark";
        c.width = px(std::min(h, 20.0F));
        c.height = grow();
        c.justify = alignment::center;
        c.align_items = alignment::center;
        c.interactive = has;
        c.layout_motion = motion::none;
        c.cursor = cursor_shape::hand;
        c.keeps_focus = true;
        auto const mark_id = id_of("mark");
        auto const mark = _interaction(mark_id);
        if (_live && mark.clicked && has) {
          _focus = id;
          toggle_row = entry->row;
          toggle_want = !entry->expanded;
        }
        auto const t = has ? std::clamp(_control_spring(mark_id, entry->expanded ? 1.0F : 0.0F), 0.0F, 1.0F) : 0.0F;
        auto const glyph = _scope(c, axis::stack);
        if (has) {
          box({.id = "bar", .width = px(8.0F), .height = px(2.0F), .fill = _t().text, .layout_motion = motion::none});
          box({.id = "post",
               .width = px(2.0F),
               .height = px(8.0F * (1.0F - t)),
               .fill = _t().text,
               .layout_motion = motion::none});
        }
      }
      body(entry->key, tree_row{entry->row, entry->depth, has, entry->expanded, chosen, here});
    }
  });
  if (toggle_row != no_row) {
    toggle(toggle_row, toggle_want);
  }
  return result;
}

MM_UI_INLINE auto context::_table(
    std::string_view name,
    node_options options,
    std::span<table_column const> columns,
    std::size_t row_count,
    table_style const& style,
    table_sort& sort,
    std::unordered_set<std::uint64_t>& selected,
    fn_ref<std::uint64_t(std::size_t)> row_key,
    fn_ref<void(std::size_t, std::size_t)> cell) -> table_result {
  auto const _style = _own_style(options);
  auto result = table_result{};
  auto const id = id_of(name);
  auto& st = _data_of(id);
  auto const h = std::max(1.0F, style.row_height);
  auto const head = style.header_height > 0.0F ? style.header_height : _t().control_height;
  auto const pad = _t().spacing;
  auto const count = columns.size();
  auto const off = options.disabled || _disabled_depth > 0U;
  for (auto it = st.widths.begin(); it != st.widths.end();) {
    auto const known = std::any_of(columns.begin(), columns.end(),
                                   [&](table_column const& c) { return c.key == it->first; });
    it = known ? std::next(it) : st.widths.erase(it);
  }
  std::vector<float> widths(count);
  auto total = 0.0F;
  for (std::size_t c = 0; c < count; ++c) {
    auto const& column = columns[c];
    auto const found = st.widths.find(column.key);
    widths[c] = clamp_column_width(found != st.widths.end() ? found->second : column.width, column.min_width,
                                   column.max_width);
    total += widths[c];
  }
  if (st.natural_frame != _frame) {
    st.natural_frame = _frame;
    st.natural = st.natural_next;
    st.natural_next.assign(count, 0.0F);
  }
  st.natural.resize(count, 0.0F);
  st.natural_next.resize(count, 0.0F);
  auto const key_at = [&](std::size_t r) -> std::uint64_t { return r < row_count ? row_key(r) : 0U; };
  fix_cursor(st.cursor, row_count, std::min<std::size_t>(row_count, std::size_t{1} << 20U), key_at);
  auto& scroll = _scrolls[id];
  if (_live && !off) {
    auto const nav = _data_keys(
      id, st, style.select, selected, row_count, h, scroll, key_at,
      [&](_edit_event const& entry, auto const&) {
        if (!entry.is_text && (entry.code == key::left || entry.code == key::right)) {
          (void)_scroll_by_x(scroll, (entry.code == key::right ? 1.0F : -1.0F) * _t().scroll_step);
          return true;
        }
        return false;
      });
    result.selection_changed = nav.selection_changed;
    if (nav.activated != 0U) {
      result.activated = nav.activated;
      result.activated_row = nav.activated_row;
    }
    _delivered = _delivered || nav.moved || nav.selection_changed;
  }
  auto const rows = _list_rows{row_count, h, style.overscan};
  auto const extra = _scroll_extra{head, std::max(total, 1.0F)};
  options.focusable = true;
  options.uses_keys = key_use::arrows | key_use::page;
  auto const ring_on = _focus == id && focus_ring_visible();
  auto const header_fill = _t().widget;
  _scroll_region(
    name, std::move(options), &rows, &extra,
    [&](std::size_t first, std::size_t last) {
      for (auto r = first; r < last; ++r) {
        auto const key = row_key(r);
        auto const pushed = scoped_id(key);
        auto const frame = _scope({.width = grow(),
                                   .height = px(h),
                                   .layout_motion = motion::none,
                                   .virtual_item = true},
                                  axis::column);
        auto const chosen = selected.contains(key);
        auto const here = st.cursor.valid && st.cursor.key == key;
        node_options o;
        o.id = "row";
        o.width = grow();
        o.height = grow();
        o.fill = _selected_fill(chosen);
        o.fill_hot = chosen ? _selected_fill(true, 0.4F) : with_alpha_scaled(_t().widget, 0.6F);
        o.fill_active = chosen ? _selected_fill(true, 0.5F) : with_alpha_scaled(_t().widget, 0.9F);
        o.border = border_style{.tint = _t().accent, .width = here && ring_on ? 1.0F : 0.0F};
        o.interactive = true;
        o.layout_motion = motion::none;
        auto const pointer = _interaction(id_of("row"));
        auto const in_row = _data_row(pointer, id, st, style.select, selected, r, key, key_at);
        result.selection_changed = result.selection_changed || in_row.selection_changed;
        if (in_row.activated) {
          result.activated = key;
          result.activated_row = r;
        }
        if (in_row.right_clicked) {
          result.context_key = key;
          result.context_at = in_row.at;
        }
        auto const line = _scope(o, axis::row);
        for (std::size_t c = 0; c < count; ++c) {
          auto const column_key = scoped_id(columns[c].key);
          node_options box_options;
          box_options.id = "cell";
          box_options.width = px(widths[c]);
          box_options.height = grow();
          box_options.padding = edges{pad, 0.0F};
          box_options.align_items = alignment::center;
          box_options.justify = columns[c].align;
          box_options.clip = true;
          box_options.layout_motion = motion::none;
          auto const holder = _scope(box_options, axis::row);
          auto const fitted = _scope({.id = "fit", .width = fit(), .height = grow(), .align_items = alignment::center,
                                      .layout_motion = motion::none},
                                     axis::row);
          if (auto const* known = _target_rect(_info[_open.back()].id)) {
            st.natural_next[c] = std::max(st.natural_next[c], known->w + 2.0F * pad);
          }
          cell(r, c);
        }
      }
    },
    [&](float x) {
      auto const header = _scope({.id = "header",
                                  .width = px(total),
                                  .height = px(head),
                                  .floating = true,
                                  .offset = {-x, 0.0F},
                                  .fill = header_fill,
                                  .layout_motion = motion::none,
                                  .keep_inside = false},
                                 axis::row);
      for (std::size_t c = 0; c < count; ++c) {
        auto const& column = columns[c];
        auto const column_key = scoped_id(column.key);
        auto const active = sort.column == column.key && sort.direction != sort_direction::none;
        node_options o;
        o.id = "head";
        o.width = px(widths[c]);
        o.height = grow();
        o.padding = edges{pad, 0.0F, 0.0F, 0.0F};
        o.gap = _t().spacing * 0.5F;
        o.align_items = alignment::center;
        o.fill = header_fill;
        o.fill_hot = _lift(header_fill, 0.08F);
        o.fill_active = _lift(header_fill, 0.16F);
        o.border = border_style{.tint = _t().border, .width = 0.0F};
        o.interactive = column.sortable;
        o.cursor = column.sortable ? cursor_shape::hand : cursor_shape::arrow;
        o.clip = true;
        o.layout_motion = motion::none;
        auto const pointer = _interaction(id_of("head"));
        if (_live && pointer.clicked && column.sortable) {
          sort = next_sort(sort, column.key);
          result.sort_changed = true;
          _focus = id;
        }
        auto const cell_scope = _scope(o, axis::row);
        box({.id = "title",
             .layout_motion = motion::none,
             .text = text_style{.content = column.title, .align = alignment::start}});
        if (auto const* known = _target_rect(hash_id("title", id_of("head")))) {
          st.natural_next[c] = std::max(st.natural_next[c], known->w + 3.0F * pad + (column.sortable ? 12.0F : 0.0F));
        }
        if (active) {
          auto const arrow = _scope({.id = "arrow", .width = px(8.0F), .height = px(8.0F), .justify = alignment::center,
                                     .align_items = alignment::center, .layout_motion = motion::none},
                                    axis::column);
          auto const up = sort.direction == sort_direction::ascending;
          for (auto k = 0; k < 4; ++k) {
            auto const width = static_cast<float>(up ? 2 + 2 * k : 8 - 2 * k);
            box({.width = px(width), .height = px(2.0F), .fill = _t().text, .layout_motion = motion::none});
          }
        }
        box({.id = "space", .width = grow(), .layout_motion = motion::none});
        if (column.resizable) {
          auto const grip = _interaction(id_of("grip"));
          if (_live) {
            if (grip.pressed) {
              st.grab_column = column.key;
              st.grab_width = widths[c];
            }
            auto next = widths[c];
            if (grip.held && st.grab_column == column.key) {
              next = clamp_column_width(st.grab_width + grip.drag.x, column.min_width, column.max_width);
            } else if (grip.clicked && grip.clicks >= 2) {
              next = clamp_column_width(st.natural[c], column.min_width, column.max_width);
            }
            if (next < widths[c] || next > widths[c]) {
              st.widths[column.key] = next;
              result.widths_changed = true;
              _delivered = true;
            }
          }
          node_options g;
          g.id = "grip";
          g.width = px(6.0F);
          g.height = grow();
          g.fill = with_alpha_scaled(_t().border, 0.0F);
          g.fill_hot = with_alpha_scaled(_t().border, 0.8F);
          g.fill_active = _t().accent;
          g.interactive = true;
          g.drives_layout = true;
          g.layout_motion = motion::none;
          g.cursor = cursor_shape::resize_h;
          g.keeps_focus = true;
          box(g);
        }
      }
    });
  return result;
}

MM_UI_INLINE bool context::_dock_space::has(dock::panel_id panel) const noexcept {
  return std::any_of(declared.begin(), declared.end(),
                     [panel](_dock_panel_info const& info) { return info.panel == panel; });
}

MM_UI_INLINE auto context::_pane_records() const -> std::vector<saved::pane_record> {
  std::vector<saved::pane_record> records;
  for (auto const& [id, pane] : _panes) {
    if (!pane.placed || std::any_of(_docks.begin(), _docks.end(),
                                    [id = id](auto const& entry) { return entry.second.tree.contains(id); })) {
      continue;
    }
    records.push_back({id, pane.position, pane.size, pane.z});
  }
  return records;
}

MM_UI_INLINE void context::_apply_panes(std::vector<saved::pane_record> const& records) {
  for (auto const& record : records) {
    auto& pane = _panes[record.id];
    pane.position = record.position;
    pane.size = record.size;
    pane.z = record.z;
    pane.placed = true;
    _z_counter = std::max(_z_counter, record.z);
  }
}

MM_UI_INLINE auto context::_pane_size(
    _pane_state const& pane,
    window_options const& options,
    id_type id) const -> vec2 {
  auto const* known = _target_rect(id);
  auto const last = known != nullptr ? vec2{known->w, known->h} : vec2{};
  return {pane.size.x > 0.0F ? pane.size.x : (options.size.x > 0.0F ? options.size.x : last.x),
          pane.size.y > 0.0F ? pane.size.y : (options.size.y > 0.0F ? options.size.y : last.y)};
}

MM_UI_INLINE auto context::_dock_origin(_dock_space const& space) const -> vec2 {
  auto const open = _open.back();
  auto const* target = open > 0U ? _target_rect(_info[open].id) : nullptr;
  if (target == nullptr) {
    return {space.area.x, space.area.y};
  }
  auto const& padding = _nodes[open].spec.padding;
  return {target->x + padding.left, target->y + padding.top};
}

MM_UI_INLINE void context::_lend_to_here(id_type panel, _dock_space const& space, id_type local) {
  if (_shared == nullptr) {
    return;
  }
  if (auto const found = _shared->_panels.find(panel); found != _shared->_panels.end()) {
    found->second.host = this;
    found->second.space = space.id;
    found->second.local = local;
    found->second.hosted_frame = _frame;
  }
}

MM_UI_INLINE void context::_host_lent(_dock_space& space) {
  if (_shared == nullptr) {
    return;
  }
  for (auto& [panel, entry] : _shared->_panels) {
    if (entry.host != this || entry.space != space.id || space.has(entry.local != 0U ? entry.local : panel)) {
      continue;
    }
    entry.hosted_frame = _frame;
    auto options = entry.options;
    options.dock->title = entry.title;
    auto const key = panel;
    auto hooked = [&entry, key](context& target) {
      auto const panel_scope = target._enter_panel(key);
      entry.body(target);
    };
    _window(entry.name, options, hooked);
  }
}

MM_UI_INLINE bool context::_foreign_inside_window() const noexcept {
  return _foreign.point.x >= 0.0F && _foreign.point.y >= 0.0F && _foreign.point.x < _size.x &&
         _foreign.point.y < _size.y;
}

MM_UI_INLINE bool context::_foreign_as_pane() {
  auto place = [&](id_type pane_id, _dock_space const& space) {
    auto const* area = _target_rect(space.id);
    auto const origin = area != nullptr ? vec2{area->x, area->y} : vec2{};
    auto const size = _target_rect(pane_id);
    auto& pane = _panes[pane_id];
    pane.position = {_foreign.point.x - origin.x - (size != nullptr ? size->w * 0.5F : 60.0F),
                     _foreign.point.y - origin.y - 12.0F};
    pane.placed = true;
    pane.torn = false;
    pane.z = ++_z_counter;
  };
  if (auto const home = _panes.find(_foreign.pane); home != _panes.end()) {
    if (auto const space = _docks.find(home->second.home); space != _docks.end()) {
      place(_foreign.pane, space->second);
      return true;
    }
  }
  if (_shared != nullptr && _shared->has(_foreign.pane)) {
    for (auto& entry : _docks) {
      auto const local = hash_id(_shared->_panels.find(_foreign.pane)->second.name, entry.second.id);
      place(local, entry.second);
      _lend_to_here(_foreign.pane, entry.second, local);
      return true;
    }
  }
  return false;
}

MM_UI_INLINE bool context::_foreign_accepts(_dock_space const& space) const {
  if (_shared != nullptr && _foreign.pane != 0U && _inside_panel(space.owner_panel, _foreign.pane)) {
    return false;  // a panel cannot dock inside itself
  }
  if (auto const home = _panes.find(_foreign.pane); home != _panes.end() && home->second.home == space.id) {
    return true;
  }
  return _shared != nullptr && _shared->has(_foreign.pane);
}

MM_UI_INLINE bool context::_inside_panel(id_type panel, id_type ancestor) const {
  for (auto depth = 0; panel != 0U && depth < 64; ++depth) {
    if (panel == ancestor) {
      return true;
    }
    auto const found = _shared->_panels.find(panel);
    panel = found == _shared->_panels.end() ? id_type{0} : found->second.outer;
  }
  return false;
}

MM_UI_INLINE auto context::_dock_look() const -> dock_theme const& {
  static dock_theme const defaults{};
  return _t().dock ? *_t().dock : defaults;
}

MM_UI_INLINE auto context::_dock_point() const noexcept -> vec2 { return _foreign.pane != 0U ? _foreign.point : _pointer; }

MM_UI_INLINE auto context::_dock_find(
    _dock_space const& space,
    dock::drop_target const& held) const -> dock::drop_target {
  if (!space.drop_set) {
    return dock::find_drop(space.layout, space.area, _dock_point());
  }
  return dock::find_drop(space.layout, space.area, _dock_point(), *space.drop_set, space.tab_height, held,
                         space.outer_set ? &*space.outer_set : nullptr);
}

MM_UI_INLINE void context::_dock_hover(_dock_space& space) {
  space.hovering = true;
  space.drop = {};
  if (space.cancelled) {
    space.pending = {};
    space.armed = {};
    return;
  }
  auto const raw = _dock_find(space, space.pending);
  if (!dock::same_target(raw, space.pending)) {
    space.pending = raw;
    space.pending_since = _time;
  }
  auto const dwell = space.drop_set ? static_cast<double>(std::max(0.0F, space.drop_set->dwell)) : 0.0;
  auto const ready_at = space.pending_since + dwell;
  if (raw.where != dock::zone::none && _time + 1.0e-9 >= ready_at) {
    space.drop = raw;
  } else if (raw.where != dock::zone::none) {
    _blink_next = _blink_next < 0.0 ? ready_at : std::min(_blink_next, ready_at);
  }
  space.armed = space.drop;
}

MM_UI_INLINE void context::_dock_maximize(_dock_space& space) {
  space.group_count = space.layout.main_count();
  if (space.maximized == 0U) {
    return;
  }
  auto const found = std::find_if(space.layout.groups.begin(), space.layout.groups.end(),
                                  [&space](dock::group_box const& g) { return !g.floating && g.node == space.maximized; });
  if (found == space.layout.groups.end()) {
    space.maximized = 0U;
    return;
  }
  auto only = *found;
  only.area = space.area;
  std::erase_if(space.layout.groups, [](dock::group_box const& g) { return !g.floating; });
  space.layout.groups.insert(space.layout.groups.begin(), only);
  space.layout.dividers.clear();
}

MM_UI_INLINE void context::_dock_toggle_maximize(_dock_space& space, std::uint32_t node) {
  if (space.maximized == node) {
    space.maximized = 0U;
  } else if (space.maximized != 0U || space.group_count >= 2U) {
    space.maximized = node;
  }
  _delivered = true;
}

MM_UI_INLINE int context::_dock_z(_dock_space const& space, dock::group_box const& group) const {
  if (!group.floating) {
    return 0;
  }
  auto const found = space.float_z.find(group.node);
  return found != space.float_z.end() ? found->second : 0;
}

MM_UI_INLINE void context::_dock_float_z(_dock_space& space) {
  std::erase_if(space.float_z, [&space](auto const& entry) {
    return std::none_of(space.layout.groups.begin(), space.layout.groups.end(),
                        [&entry](dock::group_box const& g) { return g.floating && g.node == entry.first; });
  });
  for (auto const& group : space.layout.groups) {
    if (group.floating && space.float_z.find(group.node) == space.float_z.end()) {
      space.float_z[group.node] = ++_z_counter;
    }
  }
}

MM_UI_INLINE void context::_dock_groups(_dock_space& space) {
  auto const& look = _dock_look();
  auto const origin = vec2{space.area.x, space.area.y};
  _dock_float_z(space);
  for (auto const& group : space.layout.groups) {
    auto const key = scoped_id(group.node);
    if (group.floating) {
      auto const background = id_of("group");
      if (_live && _raise_request == background) {
        _raise_request = 0;
        space.float_z[group.node] = ++_z_counter;
        space.tree.raise_float(group.node);
      }
      box({.id = "group",
           .width = px(group.area.w),
           .height = px(group.area.h),
           .floating = true,
           .offset = {group.area.x - origin.x, group.area.y - origin.y},
           .fill = look.group_fill.value_or(with_alpha_scaled(_t().panel, _t().panel_opacity)),
           .border = border_style{_t().border, _t().border_width},
           .radius = look.group_radius.value_or(_t().panel_radius),
           .layout_motion = motion::none,
           .keep_inside = false,
           .shadow = _t().shadow,
           .z = space.float_z[group.node],
           .raise_on_press = true});
      continue;
    }
    box({.id = "group",
         .width = px(group.area.w),
         .height = px(group.area.h),
         .floating = true,
         .offset = {group.area.x - origin.x, group.area.y - origin.y},
         .fill = look.group_fill.value_or(with_alpha_scaled(_t().panel, _t().panel_opacity)),
         .border = border_style{_t().border, _t().border_width},
         .radius = look.group_radius.value_or(_t().panel_radius),
         .keep_inside = false,
         .z = -2,  // under the tab bars and the dividers (z -1) and the panes
         .passes_pointer = true});
  }
}

MM_UI_INLINE float context::_distance_to(rect r, vec2 p) noexcept {
  auto const dx = std::max({r.x - p.x, 0.0F, p.x - (r.x + r.w)});
  auto const dy = std::max({r.y - p.y, 0.0F, p.y - (r.y + r.h)});
  return std::sqrt(dx * dx + dy * dy);
}

MM_UI_INLINE void context::_dock_tabs(_dock_space& space) {
  auto const& look = _dock_look();
  auto const accent = look.accent.value_or(_t().accent);
  auto const origin = vec2{space.area.x, space.area.y};
  auto const height = space.tab_height;
  for (auto const& group : space.layout.groups) {
    auto const key = scoped_id(group.node);
    auto const bar_id = id_of("tabs");
    auto const* bar_target = _target_rect(bar_id);
    auto const bar_x = bar_target != nullptr ? bar_target->x : 0.0F;
    auto const bar_rect = rect{group.area.x, group.area.y, group.area.w, height};
    auto const group_z = _dock_z(space, group);
    auto const group_off = _disabled_depth > 0U;
    // A group that a Shift drag has just made: its bar takes the press that the tab held.
    if (_live && group.floating && space.float_handoff == group.node) {
      space.float_handoff = 0U;
      if (auto const stored = space.tree.float_area(group.node)) {
        space.float_moving = group.node;
        space.float_grab = *stored;
        _active = bar_id;
        _press_position = _pointer;
      }
    }
    auto const bar_hit = group.floating ? _interaction(bar_id, group_off) : interaction{};
    if (_live && group.floating && !group_off) {
      if (bar_hit.pressed) {
        if (auto const stored = space.tree.float_area(group.node)) {
          space.float_moving = group.node;
          space.float_grab = *stored;
        }
      }
      if (bar_hit.held && space.float_moving == group.node) {
        auto const room = vec2{std::max(0.0F, space.area.w - group.area.w), std::max(0.0F, space.area.h - group.area.h)};
        space.tree.set_float_area(group.node, {std::clamp(space.float_grab.x + bar_hit.drag.x, 0.0F, room.x),
                                               std::clamp(space.float_grab.y + bar_hit.drag.y, 0.0F, room.y),
                                               space.float_grab.w, space.float_grab.h});
      } else if (!bar_hit.held && space.float_moving == group.node) {
        space.float_moving = 0U;
      }
    }
    id_type active_tab = 0;
    // The tabs that fit. The widths are those of the last time a tab was
    // declared (a tab never seen counts as a typical one), so the choice
    // does not depend on which tabs are shown now.
    auto const count = group.panels.size();
    std::vector<bool> shown(count, true);
    auto const reserved = space.maximize_set && space.maximize_set->button && !group.floating ? look.maximize_size + 12.0F : 0.0F;
    auto const room = std::max(0.0F, group.area.w - reserved);
    auto has_overflow = false;
    if (space.overflow_menu_set && count > 1U) {
      auto const width_of = [&](dock::panel_id panel) {
        auto const found = space.tab_widths.find(panel);
        return found != space.tab_widths.end() ? found->second : 2.0F * look.tab_padding + 56.0F;
      };
      auto total = 0.0F;
      for (auto const panel : group.panels) {
        total += width_of(panel);
      }
      if (total > room + 0.5F) {
        has_overflow = true;
        auto const available = std::max(0.0F, room - look.overflow_width);
        auto used = group.active < count ? width_of(group.panels[group.active]) : 0.0F;
        std::fill(shown.begin(), shown.end(), false);
        if (group.active < count) {
          shown[group.active] = true;
        }
        for (auto index = std::size_t{0}; index < count; ++index) {
          if (index == group.active) {
            continue;
          }
          if (used + width_of(group.panels[index]) > available) {
            break;
          }
          used += width_of(group.panels[index]);
          shown[index] = true;
        }
      }
    }
    auto end_slot = std::size_t{0};  // after the last tab that is shown
    for (auto index = std::size_t{0}; index < count; ++index) {
      if (shown[index]) {
        end_slot = index + 1U;
      } else {
        space.hidden.push_back(group.panels[index]);
      }
    }
    auto const bar = _scope({.id = "tabs",
                             .width = px(group.area.w),
                             .height = px(height),
                             .align_items = alignment::center,
                             .clip = true,
                             .floating = true,
                             .offset = {group.area.x - origin.x, group.area.y - origin.y},
                             .interactive = group.floating,
                             .layout_motion = group.floating ? motion::none : motion::smooth,
                             .keep_inside = false,
                             .cursor = group.floating ? cursor_shape::move : cursor_shape::arrow,
                             .z = group.floating ? group_z : -1,
                             .keeps_focus = group.floating},
                            axis::row);
    // Where a tab would go: before the first tab whose middle is right of the pointer.
    auto const held_here = space.reorder_on && std::find(group.panels.begin(), group.panels.end(),
                                                          space.reorder_panel) != group.panels.end();
    auto held_from = std::size_t{0};
    auto marker = group.panels.size() + 1U;  // no marker
    if (held_here) {
      auto slot = end_slot;
      for (auto index = std::size_t{0}; index < group.panels.size(); ++index) {
        if (!shown[index]) {
          continue;
        }
        auto const item_key = scoped_id(group.panels[index]);
        auto const* cell = _target_rect(id_of("cell"));
        if (group.panels[index] == space.reorder_panel) {
          held_from = index;
        }
        if (slot == end_slot && cell != nullptr && _pointer.x < cell->x + cell->w * 0.5F) {
          slot = index;
        }
      }
      space.reorder_slot = slot;
      if ((slot > held_from ? slot - 1U : slot) != held_from) {
        marker = slot;
      }
    }
    auto const gap = [&](char const* name, bool on) {
      box({.id = name,
           .width = px(on ? look.marker_width : 0.0F),
           .height = px(std::max(0.0F, height - 10.0F)),
           .fill = accent,
           .radius = look.marker_width * 0.5F,
           .passes_pointer = true});
    };
    for (auto index = std::size_t{0}; index < group.panels.size(); ++index) {
      auto const panel = group.panels[index];
      auto const* info = _dock_info(space, panel);
      if (info == nullptr || !shown[index]) {
        continue;
      }
      auto const chosen = index == group.active;
      auto const item_key = scoped_id(panel);
      auto const cell_id = id_of("cell");
      if (auto const* known = _target_rect(cell_id)) {
        space.tab_widths[panel] = known->w;
      }
      auto const tab_id = hash_id("tab", cell_id);
      auto const close_id = hash_id("x", cell_id);
      auto const tab = _interaction(tab_id);
      auto const close = info->open != nullptr ? _interaction(close_id) : interaction{};
      if (chosen) {
        active_tab = tab_id;
      }
      auto const reordering = space.reorder_on && space.reorder_panel == panel;
      if (_live) {
        if (tab.pressed) {
          space.tree.set_active(panel);
          space.reorder_panel = panel;
          space.reorder_on = false;
          space.reorder_shift = tab.mods.shift;
        }
        if (close.clicked) {
          *info->open = false;
        }
        if (tab.clicked && tab.clicks >= 2 && space.maximize_set && space.maximize_set->double_click && !group.floating) {
          _dock_toggle_maximize(space, group.node);
        }
        if (tab.held && space.reorder_panel == panel) {
          if (_distance_to(bar_rect, _pointer) > look.pull_out_distance) {
            space.end_reorder();
            if (space.reorder_shift && space.floating_set) {
              _dock_pull_out_float(space, panel, group.area);
            } else {
              _dock_pull_out(space, panel);
            }
          } else if (std::abs(tab.drag.x) > 4.0F) {
            space.reorder_on = true;
          }
        }
        if (tab.released && space.reorder_panel == panel) {
          if (space.reorder_on) {
            auto const to = space.reorder_slot > index ? space.reorder_slot - 1U : space.reorder_slot;
            if (space.tree.move_tab(panel, to)) {
              _delivered = true;
            }
          }
          space.end_reorder();
        } else if (!tab.held && !tab.pressed && space.reorder_panel == panel) {
          space.end_reorder();
        }
      }
      gap("gap", marker == index);
      auto const cell = _scope({.id = "cell", .height = px(height),
                                .align_items = alignment::center},
                               axis::row);
      auto text_color = look.tab_text.value_or(_t().text);
      if (!chosen) {
        text_color = with_alpha_scaled(text_color, look.tab_text_dim);
      }
      if (reordering) {
        text_color = with_alpha_scaled(text_color, 0.5F);
      }
      auto const hot = look.tab_hot.value_or(_t().widget);
      box({.id = "tab",
           .height = px(std::max(0.0F, height - look.tab_inset)),
           .padding = edges{look.tab_padding, 0.0F},
           .fill = look.tab_fill.value_or(color{0.0F, 0.0F, 0.0F, 0.0F}),
           .fill_hot = hot,
           .fill_active = hot,
           .radius = look.tab_radius.value_or(_t().radius),
           .interactive = true,
           .text = text_style{.content = info->title, .tint = text_color}});
      if (info->open != nullptr) {
        box({.id = "x",
             .width = px(look.close_size),
             .height = px(look.close_size),
             .fill = {0.0F, 0.0F, 0.0F, 0.0F},
             .fill_hot = hot,
             .fill_active = hot,
             .radius = look.close_radius,
             .interactive = true,
             .text = text_style{.content = "x", .size = _t().font_size * 0.85F, .tint = text_color}});
      }
    }
    gap("gap_end", marker == end_slot);
    auto const* chosen_target = active_tab != 0U ? _target_rect(active_tab) : nullptr;
    auto const show = bar_target != nullptr && chosen_target != nullptr;
    box({.id = "indicator",
         .width = px(show ? chosen_target->w : 0.0F),
         .height = px(look.accent_line),
         .floating = true,
         .offset = {show ? chosen_target->x - bar_x : 0.0F, height - look.accent_line},
         .fill = accent,
         .visible = show,
         .keep_inside = false,
         .z = group_z,
         .passes_pointer = true});
    if (has_overflow) {
      space.overflowing.push_back(group.node);
      auto const button_id = id_of("overflow");
      auto const result = _interaction(button_id, _disabled_depth > 0U);
      auto const open_here = space.overflow_open && space.overflow_group == group.node;
      if (_live) {
        if (result.pressed && open_here) {
          space.overflow_pressed = true;
        }
        if (result.clicked && _disabled_depth == 0U) {
          space.overflow_open = !open_here;
          space.overflow_group = group.node;
        }
      }
      auto const hot = look.tab_hot.value_or(_t().widget);
      box({.id = "overflow",
           .width = px(look.overflow_width),
           .height = px(std::max(0.0F, height - look.tab_inset)),
           .floating = true,
           .offset = {std::max(0.0F, group.area.w - reserved - look.overflow_width), look.tab_inset * 0.5F},
           .fill = open_here ? hot : color{0.0F, 0.0F, 0.0F, 0.0F},
           .fill_hot = hot,
           .fill_active = hot,
           .radius = look.tab_radius.value_or(_t().radius),
           .interactive = true,
           .keep_inside = false,
           .cursor = cursor_shape::hand,
           .z = group_z,
           .focusable = true,
           .text = text_style{.content = "...", .tint = look.tab_text.value_or(_t().text)}});
    }
    if (space.maximize_set && space.maximize_set->button && !group.floating) {
      auto const size = look.maximize_size;
      auto const now = space.maximized == group.node;
      auto const button_id = id_of("maximize");
      auto const button = _interaction(button_id);
      if (_live && button.clicked && (now || space.group_count >= 2U)) {
        _dock_toggle_maximize(space, group.node);
      }
      box({.id = "maximize",
           .width = px(size),
           .height = px(size),
           .floating = true,
           .offset = {std::max(0.0F, group.area.w - size - 8.0F), (height - size) * 0.5F},
           .fill = now ? with_alpha_scaled(accent, 0.6F) : color{0.0F, 0.0F, 0.0F, 0.0F},
           .fill_hot = look.tab_hot.value_or(_t().widget),
           .fill_active = look.tab_hot.value_or(_t().widget),
           .border = border_style{with_alpha_scaled(look.tab_text.value_or(_t().text), 0.7F), 1.5F},
           .radius = 2.0F,
           .interactive = true,
           .keep_inside = false});
    }
  }
  _dock_float_grips(space);
  _dock_overflow_menu(space);
}

MM_UI_INLINE void context::_dock_overflow_menu(_dock_space& space) {
  if (!space.overflow_open) {
    return;
  }
  auto const* group = static_cast<dock::group_box const*>(nullptr);
  for (auto const& candidate : space.layout.groups) {
    if (candidate.node == space.overflow_group &&
        std::find(space.overflowing.begin(), space.overflowing.end(), candidate.node) != space.overflowing.end()) {
      group = &candidate;
    }
  }
  if (group == nullptr || _disabled_depth > 0U) {
    space.overflow_open = false;
    space.overflow_pressed = false;
    return;
  }
  auto const group_key = scoped_id(group->node);
  auto const button_id = hash_id("overflow", id_of("tabs"));
  auto const key = scoped_id(button_id);
  auto const items = [&] {
    for (auto index = std::size_t{0}; index < group->panels.size(); ++index) {
      auto const panel = group->panels[index];
      auto const* info = _dock_info(space, panel);
      if (info == nullptr) {
        continue;
      }
      auto const item = scoped_id(panel);
      if (menu_item("tab", {.label = info->title, .checked = index == group->active})) {
        space.tree.set_active(panel);
        _delivered = true;
      }
    }
  };
  // A long list scrolls instead of leaving the window.
  auto const rows_height = static_cast<float>(group->panels.size()) * _t().control_height;
  auto const limit = std::max(3.0F * _t().control_height, 0.6F * _size.y);
  auto const body = [&] {
    if (rows_height > limit) {
      scroll("list", {.width = px(220.0F), .height = px(limit)}, items);
    } else {
      items();
    }
  };
  if (_live && std::exchange(space.overflow_pressed, false)) {
    _keep_popup(_peek_id(node_options{.id = "overflow menu"}));
  }
  _menu_popup("overflow menu", menu_options{}, {.target = button_id, .side = anchor_side::bottom, .align = alignment::end, .gap = 2.0F},
              &space.overflow_open, false, nullptr, body);
}

MM_UI_INLINE auto context::_dock_info(
    _dock_space const& space,
    dock::panel_id panel) noexcept -> _dock_panel_info const* {
  for (auto const& info : space.declared) {
    if (info.panel == panel) {
      return &info;
    }
  }
  return nullptr;
}

MM_UI_INLINE void context::_dock_pull_out(_dock_space& space, dock::panel_id panel) {
  if (!space.tree.remove(panel)) {
    return;
  }
  auto& pane = _panes[panel];
  pane.placed = true;
  pane.z = ++_z_counter;
  pane.size = {};
  // The pane bar is inside the padding of the pane, 14 high: put it under the pointer.
  pane.position = {_pointer.x - space.area.x - _t().padding - 20.0F,
                   _pointer.y - space.area.y - _t().padding - 7.0F};
  pane.grab = pane.position;
  _active = hash_id("bar", panel);
  _press_position = _pointer;
  space.cancelled = false;
  _delivered = true;
}

MM_UI_INLINE void context::_dock_float_grips(_dock_space& space) {
  auto const origin = vec2{space.area.x, space.area.y};
  auto const group_off = _disabled_depth > 0U;
  for (auto const& group : space.layout.groups) {
    if (!group.floating) {
      continue;
    }
    auto const key = scoped_id(group.node);
    auto const group_z = _dock_z(space, group);
    // The grip in the bottom right corner sets the size.
    constexpr auto grip_size = 14.0F;
    auto const grip = _interaction(id_of("grip"), group_off);
    if (_live && !group_off) {
      if (grip.pressed) {
        if (auto const stored = space.tree.float_area(group.node)) {
          space.float_sizing = group.node;
          space.float_grab = *stored;
        }
      }
      if (grip.held && space.float_sizing == group.node) {
        auto const least = _dock_float_least();
        space.tree.set_float_area(group.node, {space.float_grab.x, space.float_grab.y,
                                               std::clamp(space.float_grab.w + grip.drag.x, least.x, std::max(least.x, space.area.w - space.float_grab.x)),
                                               std::clamp(space.float_grab.h + grip.drag.y, least.y, std::max(least.y, space.area.h - space.float_grab.y))});
      } else if (!grip.held && space.float_sizing == group.node) {
        space.float_sizing = 0U;
      }
    }
    box({.id = "grip",
         .width = px(grip_size),
         .height = px(grip_size),
         .floating = true,
         .offset = {group.area.x - origin.x + group.area.w - grip_size - 2.0F,
                    group.area.y - origin.y + group.area.h - grip_size - 2.0F},
         .fill = with_alpha_scaled(_t().border, 0.5F),
         .fill_hot = _t().widget,
         .fill_active = _t().widget,
         .radius = 3.0F,
         .interactive = true,
         .layout_motion = motion::none,
         .keep_inside = false,
         .cursor = cursor_shape::resize_diagonal,
         .z = group_z,
         .keeps_focus = true});
  }
}

MM_UI_INLINE void context::_dock_pull_out_float(_dock_space& space, dock::panel_id panel, rect from) {
  auto const least = _dock_float_least();
  auto const size = vec2{std::clamp(from.w, least.x, 360.0F), std::clamp(from.h, least.y, 260.0F)};
  (void)space.tree.float_panel(panel, {std::max(0.0F, _pointer.x - space.area.x - 40.0F),
                                       std::max(0.0F, _pointer.y - space.area.y - space.tab_height * 0.5F), size.x, size.y});
  space.float_handoff = space.tree.float_of(panel);
  space.cancelled = false;
  _delivered = true;
}

MM_UI_INLINE void context::_dock_dividers(_dock_space& space) {
  auto const origin = vec2{space.area.x, space.area.y};
  for (auto const& divider : space.layout.dividers) {
    auto const key = scoped_id(divider.split);
    auto first = divider.first;
    auto const row = divider.dir == dock::direction::row;
    node_options options;
    options.width = px(divider.area.w);
    options.height = px(divider.area.h);
    options.floating = true;
    options.keep_inside = false;
    options.z = -1;  // under the panes (a pane that floats over the space covers the divider)
    options.offset = {divider.area.x - origin.x, divider.area.y - origin.y};
    if (_splitter("divider", first, row ? axis::row : axis::column, divider.low, divider.high, options, true)) {
      space.tree.set_first_size(divider.split, first, divider.available);
    }
  }
}

MM_UI_INLINE void context::_dock_preview(_dock_space& space) {
  auto const& look = _dock_look();
  auto const accent = look.accent.value_or(_t().accent);
  auto const on = space.drop.where != dock::zone::none;
  if (!space.preview_set) {
    space.preview = space.area;
    space.preview_set = true;
  }
  auto const& shown = on ? space.drop : space.pending;
  if (shown.where != dock::zone::none) {
    auto const target = dock::zone_rect(shown.group, shown.where);
    auto const inset = look.preview_inset;
    space.preview = {target.x + inset, target.y + inset, std::max(0.0F, target.w - 2.0F * inset),
                     std::max(0.0F, target.h - 2.0F * inset)};
  }
  box({.id = "preview",
       .width = px(space.preview.w),
       .height = px(space.preview.h),
       .floating = true,
       .offset = {space.preview.x - space.area.x, space.preview.y - space.area.y},
       .fill = with_alpha_scaled(accent, look.preview_alpha),
       .border = border_style{accent, look.preview_border},
       .radius = look.tab_radius.value_or(_t().radius),
       .visible = on,
       .layout_character = look.preview_character,
       .keep_inside = false,
       .z = 1 << 20,
       .passes_pointer = true});
}

MM_UI_INLINE void context::_panel_defaults(node_options& o) const {
  if (!(o.padding.horizontal() > 0.0F) && !(o.padding.vertical() > 0.0F)) {
    o.padding = _t().padding;
  }
  if (!(o.gap > 0.0F)) {
    o.gap = _t().spacing;
  }
  if (!(o.fill.a > 0.0F)) {
    o.fill = with_alpha_scaled(_t().panel, _t().panel_opacity);
  }
  if (!o.border) {
    o.border = border_style{_t().border, _t().border_width};
  }
  if (!o.blur) {
    o.blur = _t().panel_blur;
  }
  if (!(o.radius > 0.0F)) {
    o.radius = _t().panel_radius;
  }
}

MM_UI_INLINE void context::_control_defaults(node_options& o, float width, float height) const {
  if (o.width.kind == size_kind::fit && !(o.content.x > 0.0F)) {
    o.width = px(width);
  }
  if (o.height.kind == size_kind::fit && !(o.content.y > 0.0F)) {
    o.height = px(height);
  }
  if (!(o.fill.a > 0.0F)) {
    o.fill = _t().widget;
  }
  if (!o.border) {
    o.border = border_style{_t().border, _t().border_width};
  }
  if (!(o.radius > 0.0F)) {
    o.radius = _t().radius;
  }
}

MM_UI_INLINE void context::_begin(double time, vec2 size, scale_factor scale) {
  auto const first = !_started;
  _dt = first ? 0.0F : std::clamp(static_cast<float>(time - _time), 0.0F, 0.1F);
  _snap = first || !detail::same_bits(size.x, _size.x) ||
          !detail::same_bits(size.y, _size.y) ||
          scale.numerator != _scale_q.numerator ||
          scale.denominator != _scale_q.denominator ||
          (_dry_next && !_dry_ran);  // layout reads start: no stale animation
  _first_pass = first;
  _text_retry = false;
  _anchor_retry = false;
  _escape_seen = false;
  _popup_outside.clear();
  _popup_escaped.clear();
  _chain_closed = false;
  std::erase_if(_os_popups, [this](auto const& entry) { return entry.second.seen + 1U < _frame; });
  if (_fonts != nullptr) {
    _fonts->atlas().begin_frame();
  }
  _started = true;
  _time = time;
  _size = size;
  _scale_q = scale;
  _scale = to_float(scale);
  ++_frame;
  _misuse = false;
  _process_events();
}

MM_UI_INLINE auto context::_lift(color c, float amount) const noexcept -> color {
  return {lerp(c.r, _t().text.r, amount), lerp(c.g, _t().text.g, amount),
          lerp(c.b, _t().text.b, amount), c.a};
}

MM_UI_INLINE void context::_solve_anchor(std::size_t a) {
  auto const end = static_cast<std::size_t>(_info[a].subtree_end);
  auto const base = static_cast<std::int32_t>(a);
  _anchor_copy.assign(_nodes.begin() + static_cast<std::ptrdiff_t>(a),
                      _nodes.begin() + static_cast<std::ptrdiff_t>(end));
  auto const move = [base](std::int32_t link) { return link == no_node ? no_node : link - base; };
  for (auto& node : _anchor_copy) {
    node.parent = move(node.parent);
    node.first_child = move(node.first_child);
    node.last_child = move(node.last_child);
    node.next_sibling = move(node.next_sibling);
  }
  _anchor_copy[0].parent = no_node;
  _anchor_copy[0].next_sibling = no_node;
  auto const size = _presented_rects[a];
  _solver.solve(_anchor_copy, {0.0F, 0.0F, size.w, size.h}, _scale_q, &_aux);
  _anchor_rects.resize(_anchor_copy.size());
  for (std::size_t k = 0; k < _anchor_copy.size(); ++k) {
    _anchor_rects[k] = _anchor_copy[k].target;
  }
  _solved_anchor = a;
}

MM_UI_INLINE auto context::_make_channel(float response, character c) const noexcept -> _channel {
  auto const effective = response * _t().motion_scale;
  if (!(effective > 0.0F) || !(_dt > 0.0F)) {
    return {{}, !(effective > 0.0F)};
  }
  return {spring::make_coeffs(_dt, effective, c), false};
}

MM_UI_INLINE bool context::_step(spring& s, _channel const& channel, float epsilon, bool snap) const noexcept {
  if (s.resting()) {
    return false;
  }
  if (snap || channel.instant) {
    s.snap(s.target);
    return false;
  }
  if (!(_dt > 0.0F)) {
    return !s.at_rest(epsilon);
  }
  s.step_exact(channel.k);
  return s.settle(epsilon);
}

MM_UI_INLINE bool context::_declared_now(id_type id) const {
  auto const* state = _states.find(id);
  return state != nullptr && state->seen == _frame;
}

MM_UI_INLINE float context::_shadow_reach(shadow_style const& shadow) noexcept {
  return shadow.blur * 1.2F + std::max(std::abs(shadow.offset.x), std::abs(shadow.offset.y)) + 1.0F;
}

MM_UI_INLINE void context::_size_state_hints() {
  if (_state_hints.size() < _nodes.size()) {
    _state_hints.resize(_nodes.size(), ~std::uint32_t{0});
  }
}

MM_UI_INLINE void context::_finish() {
  _size_state_hints();
  _moving = _scroll_moving || _control_moving;
  _scroll_moving = false;
  _control_moving = false;
  _blink_at = _blink_next;
  _text_input_area_last = _text_input_area;
  _text_input_area.reset();
  _blink_next = -1.0;
  _timer_at = _timer_next;
  _timer_next = -1.0;
  _dry_next = _layout_read;
  _draw.clear();
  _hits.clear();
  auto const rect_epsilon = 0.05F / _scale;
  constexpr auto small_epsilon = 0.003F;
  auto const& response = _t().response;
  auto const layout_channel = _make_channel(response.layout);
  auto const lively_channel = _make_channel(response.layout, character::lively);
  auto const hover_channel = _make_channel(response.hover);
  auto const press_channel = _make_channel(response.press);
  auto const appear_channel = _make_channel(response.appear);

  // Motion is local to the parent. A node animates its offset inside its
  // parent, and its size. The parent carries it: when a parent moves as a
  // whole (a pane being dragged) its children move with it, with no delay.
  _presented_rects.assign(_nodes.size(), rect{});
  _presented_rects[0] = {0.0F, 0.0F, _size.x, _size.y};

  // Pinned nodes: the anchor of a pinned node is its nearest ancestor that
  // is not pinned. The anchor animates, and the layout inside it follows.
  _anchors.assign(_nodes.size(), -1);
  for (std::size_t i = 1; i < _nodes.size(); ++i) {
    auto const parent = static_cast<std::size_t>(_nodes[i].parent);
    auto const parent_pinned = parent > 0U && _anchors[parent] >= 0;
    if (_info[i].style.layout_motion == motion::pinned || parent_pinned) {
      _anchors[i] = parent_pinned ? _anchors[parent] : static_cast<std::int32_t>(parent);
    }
  }
  _solved_anchor = _nodes.size();
  // A node that the pointer is setting a size with: its parent's layout does
  // not animate while it is held.
  auto snap_begin = _nodes.size();
  auto snap_end = _nodes.size();
  if (_active != 0U) {
    for (std::size_t i = 1; i < _nodes.size(); ++i) {
      if (_info[i].id == _active && _info[i].style.drives_layout) {
        auto const parent = static_cast<std::size_t>(_nodes[i].parent);
        snap_begin = parent;
        snap_end = static_cast<std::size_t>(_info[parent].subtree_end);
        break;
      }
    }
  }

  auto const window_area = rect{0.0F, 0.0F, _size.x, _size.y};
  _emit_items.assign(_nodes.size(), _emit_item{});
  auto const any_virtual = _virtual_nodes > 0U;
  if (any_virtual) {
    _virtual_mode.assign(_nodes.size(), 0);
  }
  std::size_t signature_count = 0;
  std::uint64_t signature_sum = 0;
  std::uint64_t signature_xor = 0;
  for (std::size_t i = 1; i < _nodes.size(); ++i) {
    auto const& info = _info[i];
    auto const& o = info.style;
    auto const t = _nodes[i].target;
    auto const parent = static_cast<std::size_t>(_nodes[i].parent);
    auto const parent_target = _nodes[parent].target;
    auto const parent_presented = _presented_rects[parent];
    auto const relative_x = t.x - parent_target.x;
    auto const relative_y = t.y - parent_target.y;
    auto& s = _states.obtain(info.id, _state_hints[i]);
    auto const fresh = !s.initialized;
    auto in_row = false;       // a row of a list, or inside one
    auto fade_in = false;      // ... in the first frame of the list
    if (any_virtual) {
      // Everything in a row of a list. In the first frame of the list (its
      // content node is new) the rows fade in as the theme says.
      auto const inherited = _virtual_mode[parent];
      in_row = (inherited & 1U) != 0U || o.virtual_item;
      fade_in = (inherited & 1U) != 0U ? (inherited & 2U) != 0U
                                       : ((_virtual_mode[parent] & 4U) != 0U);
      _virtual_mode[i] = static_cast<std::uint8_t>((in_row ? 1U : 0U) | (fade_in ? 2U : 0U) | (fresh ? 4U : 0U));
    }
    if (!s.initialized) {
      s.x.snap(relative_x);
      s.y.snap(relative_y);
      s.w.snap(t.w);
      s.h.snap(t.h);
      s.hover.snap(0.0F);
      s.press.snap(0.0F);
      s.appear.snap((_first_pass && !_t().fade_first_frame) || (in_row && !fade_in) ? 1.0F : 0.0F);
      s.initialized = true;
    }
    s.x.target = relative_x;
    s.y.target = relative_y;
    s.w.target = t.w;
    s.h.target = t.h;
    s.hover.target = _hot == info.id ? 1.0F : 0.0F;
    s.press.target = _active == info.id ? 1.0F : 0.0F;
    s.appear.target = o.visible ? 1.0F : 0.0F;
    auto const manipulated = i >= snap_begin && i < snap_end;
    auto const snap_rect = _snap || manipulated || o.layout_motion == motion::none;
    auto moving = false;
    if (_anchors[i] < 0) {
      auto const& lc = o.layout_character == character::lively ? lively_channel : layout_channel;
      moving = _step(s.x, lc, rect_epsilon, snap_rect);
      moving = _step(s.y, lc, rect_epsilon, snap_rect) || moving;
      moving = _step(s.w, lc, rect_epsilon, snap_rect) || moving;
      moving = _step(s.h, lc, rect_epsilon, snap_rect) || moving;
    }
    moving = _step(s.hover, hover_channel, small_epsilon, false) || moving;
    moving = _step(s.press, press_channel, small_epsilon, false) || moving;
    moving = _step(s.appear, appear_channel, small_epsilon, false) || moving;
    _moving = _moving || moving;
    s.target = t;
    s.has_target = true;
    s.seen = _frame;
    ++signature_count;
    signature_sum += info.id;
    signature_xor ^= info.id;

    rect area{parent_presented.x + s.x.value, parent_presented.y + s.y.value,
              std::max(0.0F, s.w.value), std::max(0.0F, s.h.value)};
    if (_anchors[i] >= 0) {
      // The layout of the anchor, in its animated size. At rest that is the
      // layout we already have.
      auto const a = static_cast<std::size_t>(_anchors[i]);
      auto const at_rest = _presented_rects[a].w - _nodes[a].target.w;
      auto const at_rest_h = _presented_rects[a].h - _nodes[a].target.h;
      rect inside{t.x - _nodes[a].target.x, t.y - _nodes[a].target.y, t.w, t.h};
      if (std::abs(at_rest) > 1.0e-4F || std::abs(at_rest_h) > 1.0e-4F) {
        if (_solved_anchor != a) {
          _solve_anchor(a);
        }
        inside = _anchor_rects[i - a];
      }
      area = {_presented_rects[a].x + inside.x, _presented_rects[a].y + inside.y,
              std::max(0.0F, inside.w), std::max(0.0F, inside.h)};
      // Keep the springs where the node is, in case it is not pinned later.
      s.x.snap(area.x - parent_presented.x);
      s.y.snap(area.y - parent_presented.y);
      s.w.snap(area.w);
      s.h.snap(area.h);
    }
    s.presented = area;
    _presented_rects[i] = area;
    auto const visibility = std::clamp(s.appear.value, 0.0F, 1.0F);
    auto fill = o.fill;
    if (o.interactive) {
      fill = lerp(fill, o.fill_hot, std::clamp(s.hover.value, 0.0F, 1.0F));
      fill = lerp(fill, o.fill_active, std::clamp(s.press.value, 0.0F, 1.0F));
    }
    auto lift = 0.0F;
    if (o.gradient != 0U && o.interactive) {
      lift = lerp(0.10F * std::clamp(s.hover.value, 0.0F, 1.0F), 0.20F, std::clamp(s.press.value, 0.0F, 1.0F));
    }
    _emit_items[i] = {area, with_alpha_scaled(fill, visibility),
                      with_alpha_scaled(o.border_color, visibility), visibility, lift};
  }

  // Exit: a node that was drawn in the last frame and is not declared now
  // fades out where it was (a ghost). Looking for them costs something only
  // in a frame where the set of nodes changed.
  if (signature_count != _signature_count || signature_sum != _signature_sum ||
      signature_xor != _signature_xor) {
    for (auto const& gone : _snapshot) {
      if (_declared_now(gone.id) || gone.virtual_item) {
        continue;
      }
      if (_ghosts.size() >= 256U || !(_t().motion_scale > 0.0F) ||
          std::any_of(_ghosts.begin(), _ghosts.end(), [&gone](_ghost const& g) { return g.item.id == gone.id; })) {
        continue;
      }
      _ghost ghost;
      ghost.item = gone;
      ghost.fade.snap(1.0F);
      ghost.fade.target = 0.0F;
      if (_declared_now(gone.parent)) {
        ghost.follows = true;
        ghost.offset = {gone.area.x - gone.parent_origin.x, gone.area.y - gone.parent_origin.y};
      }
      _ghosts.push_back(ghost);
    }
  }
  _signature_count = signature_count;
  _signature_sum = signature_sum;
  _signature_xor = signature_xor;
  // A node that is back is not a ghost any more.
  std::erase_if(_ghosts, [this](_ghost const& g) { return _declared_now(g.item.id); });

  _update_focus();

  // Draw, and make the list for hit-testing, in stacking order: the
  // children of a node in the order they were declared, then its floating
  // children by z (the same z: by declaration). A floating node is above
  // the flow of its parent, and a pane that was pressed is above the others.
  _hover_areas.clear();
  auto const any_hover = _hover_count != 0U;
  if (any_hover) {
    _hover_lookup.assign(_nodes.size(), -1);
    for (std::size_t k = 0; k < _hover_count; ++k) {
      _hover_lookup[static_cast<std::size_t>(_hover_specs[k].node)] = static_cast<std::int32_t>(k);
    }
  }
  _emit_stack.clear();
  _emit_stack.push_back({0, false, false});
  _emit_late.clear();
  // Overlays (popups, menus, tips: z of 2^18 and more) are drawn and hit
  // after everything else, not inside the order of the node that declared
  // them: a menu of a bar is above the controls that come after the bar.
  constexpr auto overlay_z = 1 << 18;
  while (true) {
    if (_emit_stack.empty()) {
      if (_emit_late.empty()) {
        break;
      }
      for (auto k = _emit_late.size(); k-- > 0;) {
        _emit_stack.push_back({_emit_late[k], false, false});
      }
      _emit_late.clear();
    }
    auto const step = _emit_stack.back();
    _emit_stack.pop_back();
    if (step.post) {
      if (step.blur) {
        _draw.end_blur();
      } else {
        _draw.pop_clip();
      }
      continue;
    }
    auto const i = static_cast<std::size_t>(step.index);
    auto subtree_out = false;
    auto own_out = false;
    // The shadow of a floating node is cut by the clips outside its parent,
    // not by the clip of its parent, while the node itself shows in that
    // clip. Overlays are drawn outside every clip anyway.
    auto escapes = false;
    if (i != 0U && _info[i].style.shadow && _nodes[i].floating && _info[i].style.z < overlay_z) {
      auto const parent = static_cast<std::size_t>(_nodes[i].parent);
      escapes = parent != 0U && _info[parent].style.clip && !intersect(_emit_items[i].area, _draw.clip()).empty();
    }
    if (i != 0U && _t().cull) {
      auto const& a = _emit_items[i].area;
      auto const& so = _info[i].style;
      auto const seen = intersect(_draw.clip(), window_area);
      // The reach of the node: shadow (spread and offset), the focus ring
      // and the anti-aliasing margin.
      auto reach = std::max(3.0F, so.overhang + 1.0F);
      if (so.border > 0.0F) {
        reach = std::max(reach, so.border + 1.0F);
      }
      if (so.shadow) {
        auto const shadow_reach = std::max(reach, _shadow_reach(*so.shadow));
        auto const shadow_seen = escapes ? intersect(_draw.clip_below(), window_area) : seen;
        own_out = intersect(inset(a, -shadow_reach), shadow_seen).empty() && intersect(inset(a, -reach), seen).empty();
      } else {
        own_out = intersect(inset(a, -reach), seen).empty();
      }
      subtree_out = so.clip && intersect(a, seen).empty();
      // A floating child casts its shadow outside the clip of this node:
      // the shadow can be seen although the node cannot.
      for (auto c = _nodes[i].first_child; subtree_out && c != no_node; c = _nodes[static_cast<std::size_t>(c)].next_sibling) {
        auto const k = static_cast<std::size_t>(c);
        if (_nodes[k].floating && _info[k].style.shadow && _info[k].style.z < overlay_z &&
            !intersect(_emit_items[k].area, intersect(a, _draw.clip())).empty() &&
            !intersect(inset(_emit_items[k].area, -_shadow_reach(*_info[k].style.shadow)), seen).empty()) {
          subtree_out = false;
        }
      }
    }
    if (i != 0U && !own_out) {
      auto const& item = _emit_items[i];
      auto const& o = _info[i].style;
      auto const shown = item.visibility > 0.002F;
      if (shown && o.shadow) {
        auto const outer = static_cast<std::size_t>(_nodes[i].parent);
        if (escapes) {
          _draw.pop_clip();
        }
        _draw.add_shadow(item.area, o.shadow->offset, o.shadow->blur,
                         with_alpha_scaled(o.shadow->tint, item.visibility), o.radius);
        if (escapes) {
          _draw.push_clip(_emit_items[outer].area, _info[outer].style.radius);
        }
      }
      if (shown && o.blur) {
        auto faded = *o.blur;
        faded.strength *= item.visibility;
        faded.tint = with_alpha_scaled(faded.tint, item.visibility);
        if (_draw.add_blur(item.area, o.radius, faded)) {
          _emit_stack.push_back({step.index, true, true});
        }
      }
      auto const shape = item.fill.a > 0.0F || o.gradient != 0U || (o.border > 0.0F && item.border.a > 0.0F);
      if (shown && o.gradient != 0U && o.gradient <= _gradients.size()) {
        auto g = _gradients[o.gradient - 1U];
        auto const tune = [&](color c) { return with_alpha_scaled(_lift(c, item.lift), item.visibility); };
        g.from = tune(g.from);
        g.to = tune(g.to);
        if (g.mid) {
          g.mid = tune(*g.mid);
        }
        _draw.add_gradient_shape(rect{item.area.x, item.area.y, item.area.w + o.overhang, item.area.h}, g,
                                 item.border, o.border, o.radius);
      } else if (shown && shape) {
        _draw.add_shape(rect{item.area.x, item.area.y, item.area.w + o.overhang, item.area.h}, item.fill, item.border,
                        o.border, o.radius);
      }
      if (shown && (shape || o.text)) {
        auto const parent_index = static_cast<std::size_t>(_nodes[i].parent);
        _snapshot_next.push_back({_info[i].id, _info[parent_index].id,
                                  {_emit_items[parent_index].area.x, _emit_items[parent_index].area.y},
                                  item.area, _draw.clip(), item.fill, item.border, o.border, o.radius,
                                  o.shadow, o.text, any_virtual && (_virtual_mode[i] & 1U) != 0U});
      }
      if (o.text && shown) {
        _emit_text(*o.text, item.area, item.visibility);
      }
      if (o.image && shown) {
        _emit_image(*o.image, item.area, item.visibility);
      }
      if (o.paint != 0U && shown && o.paint <= _paints.size()) {
        _paints[o.paint - 1U](_draw, item.area, item.visibility);
      }
      if (_focus_visible && _window_focused && o.focusable && _info[i].id == _focus && shown) {
        // The ring of the focus: an outline outside the node.
        _draw.add_shape(inset(item.area, -2.0F), {0.0F, 0.0F, 0.0F, 0.0F},
                        with_alpha_scaled(_theme_of(_info[i].style_ref).accent, item.visibility), 2.0F, o.radius + 2.0F);
      }
      // A node outside the window or its clip cannot be hit (with culling on
      // or off: the pointer outside the window holds nothing).
      if (any_hover && _hover_lookup[i] >= 0 && o.visible && item.visibility > 0.5F &&
          !intersect(item.area, intersect(_draw.clip(), window_area)).empty()) {
        _hover_areas.push_back({static_cast<std::int32_t>(i), _info[i].id, item.area, _draw.clip(),
                                static_cast<std::size_t>(_hover_lookup[i])});
      }
      if (o.visible && (o.interactive || o.blocker) &&
          !intersect(item.area, intersect(_draw.clip(), window_area)).empty()) {
        _hits.push_back({_info[i].id, item.area, _draw.clip(), o.interactive, o.raisable, o.focusable,
                         o.scrollable, o.keeps_focus});
      }
    }
    if (subtree_out) {
      // An overlay is not clipped by the node that declared it: it is drawn
      // although the node that clips it is out.
      auto const end = std::min(static_cast<std::size_t>(_info[i].subtree_end), _nodes.size());
      for (auto j = i + 1U; j < end;) {
        if (_nodes[j].floating && _info[j].style.z >= overlay_z) {
          _emit_late.push_back(static_cast<std::int32_t>(j));
          j = std::max(j + 1U, static_cast<std::size_t>(_info[j].subtree_end));
        } else {
          ++j;
        }
      }
      continue;
    }
    if (i != 0U && _info[i].style.clip) {
      _draw.push_clip(_emit_items[i].area, _info[i].style.radius);
      _emit_stack.push_back({step.index, true, false});
    }
    _emit_kids.clear();
    for (auto c = _nodes[i].first_child; c != no_node; c = _nodes[static_cast<std::size_t>(c)].next_sibling) {
      if (!_nodes[static_cast<std::size_t>(c)].floating) {
        _emit_kids.push_back(c);
      }
    }
    auto const flow = static_cast<std::ptrdiff_t>(_emit_kids.size());
    for (auto c = _nodes[i].first_child; c != no_node; c = _nodes[static_cast<std::size_t>(c)].next_sibling) {
      if (_nodes[static_cast<std::size_t>(c)].floating) {
        _emit_kids.push_back(c);
      }
    }
    std::stable_sort(_emit_kids.begin() + flow, _emit_kids.end(), [this](std::int32_t a, std::int32_t b) {
      return _info[static_cast<std::size_t>(a)].style.z < _info[static_cast<std::size_t>(b)].style.z;
    });
    auto const is_overlay = [&](std::int32_t c) {
      return _nodes[static_cast<std::size_t>(c)].floating && _info[static_cast<std::size_t>(c)].style.z >= overlay_z;
    };
    for (auto const c : _emit_kids) {
      if (is_overlay(c)) {
        _emit_late.push_back(c);
      }
    }
    for (auto k = _emit_kids.size(); k-- > 0;) {
      if (!is_overlay(_emit_kids[k])) {
        _emit_stack.push_back({_emit_kids[k], false, false});
      }
    }
  }
  _raise_request = 0;

  // The ghosts, on top of everything: they fade with the spring of
  // appearing, and they take no pointer.
  for (auto& ghost : _ghosts) {
    if (_step(ghost.fade, appear_channel, small_epsilon, false)) {
      _moving = true;
    }
    auto area = ghost.item.area;
    if (ghost.follows) {
      if (auto const* parent = _states.find(ghost.item.parent)) {
        area.x = parent->presented.x + ghost.offset.x;
        area.y = parent->presented.y + ghost.offset.y;
      }
    }
    auto const scale = std::clamp(ghost.fade.value, 0.0F, 1.0F);
    auto ghost_out = false;
    if (_t().cull) {
      auto reach = 3.0F + ghost.item.border_width;
      if (ghost.item.shadow) {
        reach = std::max(reach, _shadow_reach(*ghost.item.shadow));
      }
      ghost_out = intersect(inset(area, -reach), intersect(ghost.item.clip, window_area)).empty();
    }
    if (scale > 0.002F && !ghost_out) {
      _draw.push_clip(ghost.item.clip);
      if (ghost.item.shadow) {
        _draw.add_shadow(area, ghost.item.shadow->offset, ghost.item.shadow->blur,
                         with_alpha_scaled(ghost.item.shadow->tint, scale), ghost.item.radius);
      }
      if (ghost.item.fill.a > 0.0F || (ghost.item.border_width > 0.0F && ghost.item.border.a > 0.0F)) {
        _draw.add_shape(area, with_alpha_scaled(ghost.item.fill, scale),
                        with_alpha_scaled(ghost.item.border, scale), ghost.item.border_width, ghost.item.radius);
      }
      if (ghost.item.text) {
        _emit_text(*ghost.item.text, area, scale);
      }
      _draw.pop_clip();
    }
  }
  std::erase_if(_ghosts, [](_ghost const& g) { return g.fade.value <= 0.002F; });
  _snapshot.swap(_snapshot_next);
  _snapshot_next.clear();
  // The pointer: the node that holds it, else the node under it.
  _cursor = cursor_shape::arrow;
  if (auto const wanted = _active != 0U ? _active : _hot; wanted != 0U) {
    for (std::size_t i = _info.size(); i-- > 1;) {
      if (_info[i].id == wanted) {
        _cursor = _info[i].style.cursor;
        break;
      }
    }
  }
  if (_debug.active) [[unlikely]] {
    _debug_finish();
  }
  if (_frame % 64U == 0U && _frame > 128U) {
    _states.collect(_frame - 128U);
    std::erase_if(_menu_levels, [this](auto const& entry) { return entry.second.seen + 256U < _frame; });
    std::erase_if(_menu_bars, [this](auto const& entry) { return entry.second.seen + 256U < _frame; });
    std::erase_if(_text_caches, [this](auto const& entry) { return entry.second.seen < _frame - 128U; });
    std::erase_if(_plots, [this](auto const& entry) { return entry.second.used + 256U < _frame; });
    std::erase_if(_plot_links, [this](auto const& entry) { return entry.second.used + 256U < _frame; });
  }
}

MM_UI_INLINE void context::_note_hover(std::int32_t node, id_type id, hover_text_style const& style) {
  if (_hover_count == _hover_specs.size()) {
    _hover_specs.emplace_back();
  }
  auto& spec = _hover_specs[_hover_count++];
  spec.node = node;
  spec.id = id;
  spec.text.assign(style.text);
  spec.delay = style.delay;
  spec.side = style.side;
  spec.on_focus = style.on_focus;
}

MM_UI_INLINE void context::_wake_at(double at) noexcept {
  if (_timer_next < 0.0 || at < _timer_next) {
    _timer_next = at;
  }
}

MM_UI_INLINE bool context::_reaches(std::int32_t c, id_type under) const noexcept {
  if (under == 0U) {
    return true;
  }
  for (std::size_t u = 1; u < _info.size(); ++u) {
    if (_info[u].id != under) {
      continue;
    }
    auto const ci = static_cast<std::size_t>(c);
    return (ci <= u && u < static_cast<std::size_t>(_info[ci].subtree_end)) ||
           (u <= ci && ci < static_cast<std::size_t>(_info[u].subtree_end));
  }
  return false;
}

MM_UI_INLINE void context::_update_tip() {
  auto const pressed = _tip_press;
  auto const wheeled = _tip_wheel;
  _tip_press = false;
  _tip_wheel = false;
  std::size_t found = _hover_areas.size();
  if (_window_focused && _pointer_valid && !_hover_areas.empty()) {
    auto const under = _hit_test(_pointer);
    for (auto k = _hover_areas.size(); k-- > 0;) {
      auto const& a = _hover_areas[k];
      if (a.clip.contains(_pointer) && a.area.contains(_pointer) && _reaches(a.node, under.found ? under.id : 0U)) {
        found = k;
        break;
      }
    }
  }
  if (found == _hover_areas.size() && _window_focused && _focus != 0U && _focus_visible) {
    for (std::size_t k = 0; k < _hover_areas.size(); ++k) {
      if (_hover_areas[k].id == _focus && _hover_specs[_hover_areas[k].spec].on_focus) {
        found = k;
        break;
      }
    }
  }
  auto const id = found < _hover_areas.size() ? _hover_areas[found].id : 0U;
  if (id != _tip.node) {
    _tip.node = id;
    _tip.since = _time;
    _tip.suppressed = false;
    _tip.shown = false;
  }
  if (id == 0U) {
    _tip.shown = false;
    return;
  }
  auto const& spec = _hover_specs[_hover_areas[found].spec];
  if (_tip.text != spec.text) {
    _tip.text = spec.text;
  }
  _tip.delay = spec.delay;
  _tip.side = spec.side;
  if (pressed) {
    _tip.suppressed = true;
  }
  if (wheeled) {
    _tip.since = _time;
  }
  if (_tip.suppressed) {
    _tip.shown = false;
    return;
  }
  auto const wait = _t().motion_scale > 0.0F ? static_cast<double>(std::max(0.0F, spec.delay)) : 0.0;
  _tip.shown = _time - _tip.since >= wait;
  if (!_tip.shown) {
    _wake_at(_tip.since + wait);
  }
}

MM_UI_INLINE void context::_declare_tip() {
  if (!_tip.shown || _tip.node == 0U || _tip.text.empty()) {
    return;
  }
  auto declared = false;
  auto owner = std::uint32_t{0};
  for (std::size_t k = 0; k < _hover_count && !declared; ++k) {
    declared = _hover_specs[k].id == _tip.node;
    if (declared) {
      owner = _info[static_cast<std::size_t>(_hover_specs[k].node)].style_ref;
    }
  }
  if (!declared) {
    _tip.shown = false;
    return;
  }
  // The tip has the style of the node it belongs to.
  _cur = owner <= _styles_used ? owner : 0U;
  struct restore {
    std::uint32_t& cur;
    ~restore() { cur = 0U; }
  } const restore_cur{_cur};
  node_options o{.id = "mm_tip",
                 .padding = edges{_t().spacing, _t().spacing * 0.5F},
                 .shadow = _t().shadow,
                 .z = (1 << 20) + 1,
                 .text = text_style{.content = _tip.text, .align = alignment::start},
                 .passes_pointer = true,
                 .anchor = anchor_style{.target = _tip.node, .side = _tip.side, .align = alignment::center, .gap = 6.0F}};
  if (_popup_hook) {
    std::string_view const text = _tip.text;
    std::function<void(context&)> const run = [&](context& other) {
      node_options root{.padding = o.padding, .text = text_style{.content = text, .align = alignment::start},
                        .passes_pointer = true};
      other._panel_defaults(root);
      other.box(root);
    };
    if (_host_os(_peek_id(o), *o.anchor, nullptr, true, run)) {
      return;
    }
  }
  _panel_defaults(o);
  box(o);
}

MM_UI_INLINE auto context::_fold_letter(char32_t c) noexcept -> char32_t {
  return c >= U'A' && c <= U'Z' ? c + (U'a' - U'A') : c;
}

MM_UI_INLINE void context::_menu_close_chain() {
  _chain_closed = true;
  for (auto& decl : _menu_stack) {
    if (decl.open != nullptr) {
      *decl.open = false;
    }
    decl.level->open_sub = 0;
    if (decl.bar != nullptr) {
      decl.bar->open = 0;
    }
  }
  _delivered = true;
}

MM_UI_INLINE auto context::_menu_row(
    std::string_view name,
    menu_item_options const& item,
    bool sub) -> interaction {
  auto const id = id_of(name);
  auto const result = item.enabled ? _interaction(id) : interaction{};
  auto const lit = item.enabled && _focus == id && _focus_visible && _window_focused;
  auto const label = item.label.empty() ? name : item.label;
  auto const tint = with_alpha_scaled(_t().text, item.enabled ? 1.0F : 0.4F);
  auto const dim = with_alpha_scaled(_t().text, item.enabled ? 0.55F : 0.3F);
  auto const slot = std::round(_t().control_height * 0.7F);
  node_options o;
  o.id = name;
  o.width = grow();
  o.height = px(_t().control_height);
  o.padding = edges{_t().spacing, 0.0F};
  o.gap = _t().spacing;
  o.align_items = alignment::center;
  o.fill = with_alpha_scaled(_t().widget, lit ? 0.7F : 0.0F);
  o.fill_hot = with_alpha_scaled(_t().widget, 0.7F);
  o.fill_active = with_alpha_scaled(_t().widget, 0.9F);
  o.radius = _t().radius;
  o.interactive = item.enabled;
  o.layout_motion = motion::none;
  o.focusable = item.enabled;
  o.uses_keys = item.enabled ? key_use::arrows : key_use::none;
  if (item.enabled) {
    auto first = std::size_t{0};
    auto const letter = label.empty() ? char32_t{0} : utf8::decode(label, first);
    _menu_stack.back().items.push_back({id, sub, _fold_letter(letter)});
  }
  auto const row = _scope(o, axis::row);
  {
    auto const left = _scope({.id = "slot", .width = px(slot), .height = grow(), .justify = alignment::center,
                              .align_items = alignment::center, .layout_motion = motion::pinned},
                             axis::stack);
    if (!item.icon.empty()) {
      box({.id = "icon", .layout_motion = motion::pinned,
           .text = text_style{.content = item.icon, .tint = tint, .align = alignment::center}});
    } else if (item.checked) {
      box({.id = "mark", .width = px(10.0F), .height = px(10.0F), .fill = item.enabled ? _t().accent : dim,
           .radius = 2.0F, .visible = *item.checked, .layout_motion = motion::pinned});
    }
  }
  box({.id = "label", .width = grow(), .layout_motion = motion::pinned,
       .text = text_style{.content = label, .tint = tint, .align = alignment::start}});
  auto const accelerator_text = item.shortcut.empty() && item.accelerator ? chord_text(*item.accelerator) : std::string{};
  auto const hint = item.shortcut.empty() ? std::string_view{accelerator_text} : item.shortcut;
  if (!hint.empty()) {
    box({.id = "shortcut", .layout_motion = motion::pinned,
         .text = text_style{.content = hint, .tint = dim, .align = alignment::end}});
  }
  if (sub) {
    box({.id = "arrow", .layout_motion = motion::pinned,
         .text = text_style{.content = ">", .tint = dim, .align = alignment::end}});
  }
  return result;
}

MM_UI_INLINE void context::_menu_finish() {
  if (!_live) {
    return;
  }
  auto const& decl = _menu_stack.back();
  auto& level = *decl.level;
  auto const& items = decl.items;
  auto constexpr none = ~std::size_t{0};
  auto const index_of = [&](id_type id) {
    for (std::size_t i = 0; i < items.size(); ++i) {
      if (items[i].id == id) {
        return i;
      }
    }
    return none;
  };
  auto current = none;
  auto moved = false;
  for (auto const& entry : _edit_events) {
    auto const at = index_of(entry.target);
    if (at == none) {
      continue;
    }
    if (current == none) {
      current = at;
    }
    if (entry.is_text) {
      auto const letter = _fold_letter(entry.codepoint);
      for (std::size_t k = 1; k <= items.size(); ++k) {
        auto const j = (current + k) % items.size();
        if (items[j].letter == letter && letter != 0U) {
          current = j;
          moved = true;
          break;
        }
      }
      continue;
    }
    switch (entry.code) {
      case key::down:
        current = menu_neighbor(items.size(), current, 1);
        moved = true;
        break;
      case key::up:
        current = menu_neighbor(items.size(), current, -1);
        moved = true;
        break;
      case key::home:
        current = 0;
        moved = true;
        break;
      case key::end:
        current = items.size() - 1U;
        moved = true;
        break;
      case key::right:
        if (items[current].sub) {
          level.open_sub = items[current].id;
          level.sub_flag = true;
          _delivered = true;
        } else if (decl.bar != nullptr) {
          decl.bar->move = 1;
          _delivered = true;
        }
        break;
      case key::left:
        if (decl.is_sub) {
          *decl.open = false;
          _delivered = true;
        } else if (decl.bar != nullptr) {
          decl.bar->move = -1;
          _delivered = true;
        }
        break;
      default:
        break;
    }
  }
  if (moved && current != none) {
    _focus = items[current].id;
    _focus_visible = true;
    _delivered = true;
  }
  // The pointer: an item under it takes the focus; a submenu item opens
  // after a delay; a submenu closes after a delay when the pointer is on
  // another item, unless it goes toward the submenu.
  auto const hot = index_of(_hot);
  if (hot != none && _hot != level.last_hot) {
    level.last_hot = _hot;
    _focus = _hot;
    _focus_visible = false;
  }
  if (hot == none && _hot == 0U) {
    level.last_hot = 0;
  }
  if (hot != none && items[hot].sub) {
    if (level.hover_sub != _hot) {
      level.hover_sub = _hot;
      level.hover_since = _time;
    }
    if (level.open_sub != _hot) {
      auto const wait = _t().motion_scale > 0.0F ? static_cast<double>(std::max(0.0F, decl.options.submenu_delay)) : 0.0;
      if (_time - level.hover_since >= wait) {
        level.open_sub = _hot;
        level.sub_flag = true;
        level.close_at = -1.0;
        _delivered = true;
      } else {
        _wake_at(level.hover_since + wait);
      }
    }
  } else {
    level.hover_sub = 0;
  }
  if (level.open_sub != 0U) {
    auto const sub_rect = _presented(level.sub_popup);
    if (_hot == level.open_sub) {
      level.aim = _pointer;
      level.close_at = -1.0;
    } else if (!_pointer_valid || sub_rect.contains(_pointer) || hot == none) {
      level.close_at = -1.0;
    } else {
      auto const near_x = sub_rect.x >= level.aim.x ? sub_rect.x : sub_rect.right();
      if (in_triangle(_pointer, level.aim, {near_x, sub_rect.y}, {near_x, sub_rect.bottom()})) {
        level.close_at = -1.0;
      } else if (level.close_at < 0.0) {
        level.close_at = _time + static_cast<double>(std::max(0.0F, decl.options.submenu_grace));
      }
      if (level.close_at >= 0.0) {
        if (_time >= level.close_at || _t().motion_scale <= 0.0F) {
          level.open_sub = 0;
          level.sub_flag = false;
          level.close_at = -1.0;
          _delivered = true;
        } else {
          _wake_at(level.close_at);
        }
      }
    }
  }
}

MM_UI_INLINE void context::_emit_text(_text_draw const& text, rect area, float visibility) {
  if (_fonts == nullptr || !text.layout || text.layout->glyphs.empty()) {
    return;
  }
  auto& atlas = _fonts->atlas();
  auto const scale = _scale;
  auto const pixel_size = text.size * scale;
  auto const free_x = area.w - text.layout->size.x;
  auto const free_y = area.h - text.layout->size.y;
  auto const origin = vec2{area.x + (text.align == alignment::start   ? 0.0F
                                     : text.align == alignment::end ? free_x
                                                                       : free_x * 0.5F),
                           area.y + free_y * 0.5F};
  auto const width = static_cast<float>(atlas.width());
  auto const height = static_cast<float>(atlas.height());
  auto const run = [&](rect clip, color tint) {
    if (!(clip.w > 0.0F) || !(clip.h > 0.0F)) {
      return;
    }
    _draw.push_clip(clip);
    for (auto const& placed : text.layout->glyphs) {
      auto const& e = atlas.get(_fonts->font(placed.ref.font), placed.ref, pixel_size);
      if (!e.valid) {
        continue;
      }
      auto const pen_x = std::round((origin.x + placed.pen.x) * scale);
      auto const pen_y = std::round((origin.y + placed.pen.y) * scale);
      auto const quad = rect{(pen_x + static_cast<float>(e.bearing_x)) / scale,
                             (pen_y + static_cast<float>(e.bearing_y)) / scale,
                             static_cast<float>(e.w) / scale, static_cast<float>(e.h) / scale};
      _draw.add_quad(quad,
                     {static_cast<float>(e.x) / width, static_cast<float>(e.y) / height,
                      static_cast<float>(e.w) / width, static_cast<float>(e.h) / height},
                     e.color ? color{1.0F, 1.0F, 1.0F, tint.a} : tint, glyph_texture);
    }
    _draw.pop_clip();
  };
  auto const tint = with_alpha_scaled(text.tint, visibility);
  if (!text.split) {
    run(area, tint);
  } else {
    auto const& split = *text.split;
    auto const extent = split.vertical ? area.h : area.w;
    auto const held = std::min(std::max(0.0F, split.floor), extent * 0.5F);
    auto const centre = [&](float share) { return std::clamp(share * extent, held, extent - held); };
    auto const lo = split.lo_open ? 0.0F : centre(split.lo);
    auto const hi = std::max(lo, split.hi_open ? extent : centre(split.hi));
    auto const part = [&](float from, float to) {
      return split.vertical ? rect{area.x, area.y + from, area.w, to - from}
                            : rect{area.x + from, area.y, to - from, area.h};
    };
    run(part(0.0F, lo), tint);
    run(part(lo, hi), with_alpha_scaled(split.inside, visibility));
    run(part(hi, extent), tint);
  }
  _text_retry = _text_retry || atlas.full();
}

MM_UI_INLINE void context::_emit_image(image_style const& style, rect area, float visibility) {
  if (_images == nullptr || !(area.w > 0.0F) || !(area.h > 0.0F)) {
    return;
  }
  auto const e = _images->get(style.id);
  if (e.w <= 0) {
    return;
  }
  auto const per = style.scale > 0.0F && std::isfinite(style.scale) ? style.scale : 1.0F;
  auto const tint = with_alpha_scaled(style.tint.value_or(color{1.0F, 1.0F, 1.0F, 1.0F}), visibility);
  auto const aw = static_cast<float>(_images->width());
  auto const ah = static_cast<float>(_images->height());
  auto const pw = static_cast<float>(e.w);
  auto const ph = static_cast<float>(e.h);
  // uv of the pixel range [px, px + w) x [py, py + h) of the image
  auto const uv_of = [&](float px, float py, float w, float h) {
    return rect{(static_cast<float>(e.x) + px) / aw, (static_cast<float>(e.y) + py) / ah, w / aw, h / ah};
  };
  _draw.push_clip(area);
  auto const sl = std::clamp(style.slice.left, 0.0F, pw);
  auto const sr = std::clamp(style.slice.right, 0.0F, pw - sl);
  auto const st = std::clamp(style.slice.top, 0.0F, ph);
  auto const sb = std::clamp(style.slice.bottom, 0.0F, ph - st);
  if (sl + sr + st + sb > 0.0F) {
    auto const dl = std::min(sl / per, area.w * 0.5F);
    auto const dr = std::min(sr / per, area.w - dl);
    auto const dt = std::min(st / per, area.h * 0.5F);
    auto const db = std::min(sb / per, area.h - dt);
    float const xs[4] = {area.x, area.x + dl, area.x + area.w - dr, area.x + area.w};
    float const ys[4] = {area.y, area.y + dt, area.y + area.h - db, area.y + area.h};
    float const us[4] = {0.0F, sl, pw - sr, pw};
    float const vs[4] = {0.0F, st, ph - sb, ph};
    for (auto r = 0; r < 3; ++r) {
      for (auto c = 0; c < 3; ++c) {
        auto const w = xs[c + 1] - xs[c];
        auto const h = ys[r + 1] - ys[r];
        auto const uw = us[c + 1] - us[c];
        auto const uh = vs[r + 1] - vs[r];
        if (w > 0.0F && h > 0.0F && uw > 0.0F && uh > 0.0F) {
          _draw.add_quad({xs[c], ys[r], w, h}, uv_of(us[c], vs[r], uw, uh), tint, image_texture);
        }
      }
    }
    _draw.pop_clip();
    return;
  }
  auto dest = area;
  auto src = rect{0.0F, 0.0F, pw, ph};
  switch (style.fit) {
  case image_fit::stretch:
    break;
  case image_fit::contain: {
    auto const k = std::min(area.w / pw, area.h / ph);
    dest = {area.x + (area.w - pw * k) * 0.5F, area.y + (area.h - ph * k) * 0.5F, pw * k, ph * k};
    break;
  }
  case image_fit::cover: {
    auto const k = std::max(area.w / pw, area.h / ph);
    auto const vw = area.w / k;
    auto const vh = area.h / k;
    src = {(pw - vw) * 0.5F, (ph - vh) * 0.5F, vw, vh};
    break;
  }
  case image_fit::none: {
    auto const w = pw / per;
    auto const h = ph / per;
    dest = {area.x + (area.w - w) * 0.5F, area.y + (area.h - h) * 0.5F, w, h};
    break;
  }
  }
  _draw.add_quad(dest, uv_of(src.x, src.y, src.w, src.h), tint, image_texture);
  _draw.pop_clip();
}

MM_UI_INLINE bool context::_keys_open() const noexcept {
  return !_keys.empty() && _keys.back().owner == _open.back();
}

MM_UI_INLINE auto context::_seed() const noexcept -> id_type {
  if (_open.empty()) {
    return root_id;
  }
  return _keys_open() ? _keys.back().seed : _info[_open.back()].id;
}

MM_UI_INLINE void context::_push_key(id_type seed) {
  if (_open.empty()) {
    _misuse = true;  // not inside a frame
    return;
  }
  _keys.push_back({seed, 0U, _open.back()});
}

MM_UI_INLINE auto context::_mix(id_type seed, std::uint64_t key) noexcept -> id_type {
  auto h = seed ^ 0x9e3779b97f4a7c15ULL;
  for (auto i = 0U; i < 8U; ++i) {
    h ^= (key >> (8U * i)) & 0xffU;
    h *= 1099511628211ULL;
  }
  return h == 0U ? 1U : h;
}

MM_UI_INLINE auto context::_text_cache_of(id_type id, std::string_view content, float size) -> _text_cache& {
  auto& cache = _text_caches[id];
  cache.seen = _frame;
  if (!cache.plain || cache.content != content || !detail::same_bits(cache.size, size) ||
      cache.version != _fonts->version()) {
    cache.content.assign(content);
    cache.size = size;
    cache.version = _fonts->version();
    cache.plain = std::make_shared<text_layout const>(_fonts->layout(cache.content, size));
    cache.wrapped.reset();
    cache.trimmed.reset();
  }
  return cache;
}

MM_UI_INLINE float context::_fit_text(std::int32_t index, float width) {
  auto& info = _info[static_cast<std::size_t>(index)];
  auto& fit = *info.style.text_fit;
  auto& draw = *info.style.text;
  auto& node = _nodes[static_cast<std::size_t>(index)];
  auto& cache = *fit.cache;
  if (cache.plain != fit.plain) {
    return node.content.y;  // another node with the same id wrote the cache
  }
  // Room for rounding: the two edges of a node are snapped to the pixel grid.
  auto const slack = 1.5F / _scale;
  auto const room = width + slack;
  if (fit.wrap) {
    auto const at = fit.wrap->max_width > 0.0F ? std::min(room, fit.wrap->max_width + slack) : room;
    if (!cache.wrapped || !detail::same_bits(cache.wrap_width, at)) {
      cache.wrap_width = at;
      cache.wrapped = std::make_shared<text_layout const>(_fonts->layout(cache.content, cache.size, std::max(at, 0.01F)));
    }
    draw.layout = cache.wrapped;
    return fit.sizes_node ? std::ceil(cache.wrapped->size.y) : node.content.y;
  }
  if (cache.plain->size.x <= room) {
    draw.layout = cache.plain;
    return node.content.y;
  }
  if (!cache.trimmed || !detail::same_bits(cache.trim_width, room) || cache.trim_mark != fit.ellipsis->mark) {
    cache.trim_width = room;
    cache.trim_mark = fit.ellipsis->mark;
    cache.trimmed = std::make_shared<text_layout const>(_fonts->ellipsize(*cache.plain, cache.size, room, cache.trim_mark));
  }
  draw.layout = cache.trimmed;
  return node.content.y;
}

MM_UI_INLINE auto context::_peek_id(node_options const& options) const -> id_type {
  auto const parent = _open.back();
  auto const& parent_info = _info[parent];
  auto seed = parent_info.id;
  auto unnamed = parent_info.unnamed;
  if (!_keys.empty() && _keys.back().owner == parent) {
    seed = _keys.back().seed;
    unnamed = _keys.back().unnamed;
  }
  return options.id.empty() ? hash_combine(seed, unnamed) : hash_id(options.id, seed);
}

MM_UI_INLINE void context::_resolve_anchor(node_options& o, id_type id) const {
  auto const style = *o.anchor;
  o.anchor.reset();
  o.floating = true;
  o.keep_inside = false;
  o.layout_motion = motion::none;
  o.offset = {};
  auto const parent = _open.back();
  rect parent_rect{0.0F, 0.0F, _size.x, _size.y};
  auto known = true;
  if (parent != 0U) {
    auto const* state = _states.find(_info[parent].id);
    known = state != nullptr && state->has_target;
    if (known) {
      parent_rect = state->presented;
    }
  }
  auto const target = _anchor_target(style);
  auto const* own = _target_rect(id);
  if (own == nullptr && target) {
    _anchor_retry = true;
  }
  auto const finite = [](rect r) {
    return std::isfinite(r.x) && std::isfinite(r.y) && std::isfinite(r.w) && std::isfinite(r.h);
  };
  if (!known || !target || own == nullptr || !finite(*target) || !finite(parent_rect) ||
      !std::isfinite(style.gap) || !finite(*own)) {
    // Hidden, and far outside the window: what is inside it (its children
    // are laid out at its place) must not take the pointer or be drawn.
    o.visible = false;
    o.offset = {-1.0e6F, -1.0e6F};
    return;
  }
  auto const placed = place_anchored(*target, {own->w, own->h}, {0.0F, 0.0F, _size.x, _size.y}, style);
  auto const& pad = _nodes[parent].spec.padding;
  o.offset = {placed.position.x - (parent_rect.x + pad.left), placed.position.y - (parent_rect.y + pad.top)};
}

MM_UI_INLINE auto context::_window_origin() const -> std::optional<vec2> {
  auto const parent = _open.back();
  if (parent == 0U) {
    return vec2{};
  }
  auto const* state = _states.find(_info[parent].id);
  if (state == nullptr || !state->has_target) {
    return std::nullopt;
  }
  auto const& pad = _nodes[parent].spec.padding;
  return vec2{-(state->presented.x + pad.left), -(state->presented.y + pad.top)};
}

MM_UI_INLINE auto context::_anchor_target(anchor_style const& style) const -> std::optional<rect> {
  if (style.target != 0U) {
    auto const* state = _states.find(style.target);
    if (state != nullptr && state->has_target) {
      return state->presented;
    }
  }
  return style.area;
}

MM_UI_INLINE bool context::_host_os(
    id_type node_id,
    anchor_style const& style,
    bool* open,
    bool tooltip,
    std::function<void(context&)> const& run) {
  auto const finite = [](rect r) {
    return std::isfinite(r.x) && std::isfinite(r.y) && std::isfinite(r.w) && std::isfinite(r.h);
  };
  if (!_popup_hook || !style.flip || !std::isfinite(style.gap)) {
    return false;
  }
  auto const target = _anchor_target(style);
  if (!target || !finite(*target)) {
    return false;
  }
  auto const known = _os_popups.find(node_id);
  vec2 size;
  if (known != _os_popups.end() && known->second.seen + 1U >= _frame) {
    size = known->second.size;
  } else {
    auto const* own = _target_rect(node_id);
    if (own == nullptr || !finite(*own)) {
      return false;
    }
    size = {own->w, own->h};
    if (place_anchored(*target, size, {0.0F, 0.0F, _size.x, _size.y}, style).exact) {
      return false;
    }
  }
  auto const answer = _popup_hook(
    os_popup_request{node_id, size, popup_corner(*target, size, style), open, tooltip, &run, &_t()});
  if (!answer) {
    return false;
  }
  _os_popups[node_id] = {_frame, answer->size};
  if (!tooltip) {
    _popup_ids.push_back(node_id);  // a press in this window is outside it
  }
  if (answer->chain_closed) {
    _menu_close_chain();
  }
  if (open != nullptr && !*open) {
    _delivered = true;
  }
  return true;
}

MM_UI_INLINE bool context::_popup_dismissed(id_type id) const {
  return std::find(_popup_outside.begin(), _popup_outside.end(), id) != _popup_outside.end() ||
         std::find(_popup_escaped.begin(), _popup_escaped.end(), id) != _popup_escaped.end();
}

MM_UI_INLINE double context::_plot_tx(bool log, double v) noexcept { return log ? std::log10(v) : v; }

MM_UI_INLINE auto context::_plot_fit(_plot_state const& state, plot_options const& o) const -> plot_view {
  plot_view v{std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity(),
              std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity()};
  auto any = false;
  auto const hidden = [&](std::size_t k) { return k < state.hidden.size() && state.hidden[k] != 0; };
  auto const point_ok = [&](double x, double y) {
    return std::isfinite(x) && std::isfinite(y) && (!o.log_x || x > 0.0) && (!o.log_y || y > 0.0);
  };
  auto const add = [&](double x, double y) {
    auto const tx = _plot_tx(o.log_x, x);
    auto const ty = _plot_tx(o.log_y, y);
    v.x0 = std::min(v.x0, tx);
    v.x1 = std::max(v.x1, tx);
    v.y0 = std::min(v.y0, ty);
    v.y1 = std::max(v.y1, ty);
    any = true;
  };
  // a realtime window: the newest x, and only the samples inside the window count for y
  auto x_floor = -std::numeric_limits<double>::infinity();
  if (o.window && *o.window > 0.0 && std::isfinite(*o.window)) {
    auto newest = -std::numeric_limits<double>::infinity();
    for (std::size_t k = 0; k < state.series.size(); ++k) {
      auto const& se = state.series[k];
      if (hidden(k) || se.kind == plot_kind::heatmap) {
        continue;
      }
      for (auto const x : se.xs) {
        if (std::isfinite(x) && (!o.log_x || x > 0.0)) {
          newest = std::max(newest, x);
        }
      }
    }
    if (std::isfinite(newest)) {
      x_floor = newest - *o.window;
    }
  }
  auto spaced = false;
  auto has_bars = false;
  for (std::size_t k = 0; k < state.series.size(); ++k) {
    auto const& se = state.series[k];
    if (hidden(k)) {
      continue;
    }
    if (se.kind == plot_kind::heatmap) {
      if (se.cols > 0U && se.rows > 0U && std::isfinite(se.x0) && std::isfinite(se.x1) && std::isfinite(se.y0) && std::isfinite(se.y1) &&
          se.x0 < se.x1 && se.y0 < se.y1 && point_ok(se.x0, se.y0) && point_ok(se.x1, se.y1)) {
        add(se.x0, se.y0);
        add(se.x1, se.y1);
      }
      continue;
    }
    auto const n = std::min(se.xs.size(), se.ys.size());
    for (std::size_t i = 0; i < n; ++i) {
      auto const x = se.xs[i];
      if (se.kind == plot_kind::candles) {
        auto const lo = i < se.low.size() ? se.low[i] : std::numeric_limits<double>::quiet_NaN();
        auto const hi = i < se.high.size() ? se.high[i] : std::numeric_limits<double>::quiet_NaN();
        if (std::isfinite(x) && x >= x_floor && point_ok(x, lo) && point_ok(x, hi)) {
          add(x, lo);
          add(x, hi);
        }
        continue;
      }
      auto const y = se.ys[i];
      if (!point_ok(x, y) || x < x_floor) {
        continue;
      }
      add(x, y);
    }
    if (se.kind == plot_kind::bars || se.kind == plot_kind::area) {
      if (!o.log_y) {
        v.y0 = std::min(v.y0, 0.0);
        v.y1 = std::max(v.y1, 0.0);
      }
    }
    spaced = spaced || ((se.kind == plot_kind::bars || se.kind == plot_kind::candles) && se.xs.size() > 1U);
    has_bars = has_bars || se.kind == plot_kind::bars;
  }
  if (!any) {
    return {0.0, 1.0, 0.0, 1.0};
  }
  v = fix_view(v);
  if (std::isfinite(x_floor)) {
    auto const my = (v.y1 - v.y0) * 0.06;
    return {x_floor, v.x1, v.y0 - my, v.y1 + my};
  }
  auto const mx = (v.x1 - v.x0) * 0.04;
  auto const my = (v.y1 - v.y0) * 0.06;
  if (spaced) {
    std::size_t count = 2U;
    for (auto const& se : state.series) {
      if (se.kind == plot_kind::bars || se.kind == plot_kind::candles) {
        count = std::max(count, se.xs.size());
      }
    }
    auto const d = (v.x1 - v.x0) / static_cast<double>(count);
    return {v.x0 - mx - d * 0.5, v.x1 + mx + d * 0.5, has_bars ? v.y0 : v.y0 - my, v.y1 + my};
  }
  return {v.x0 - mx, v.x1 + mx, v.y0 - my, v.y1 + my};
}

MM_UI_INLINE auto context::_plot_colour(std::size_t index) const -> color {
  auto const& p = rose_pine::main;
  color const palette[6] = {_t().accent, p.love, p.pine, p.gold, p.foam, p.rose};
  return palette[index % 6U];
}

MM_UI_INLINE bool context::_plot_light() const noexcept {
  auto const& b = _t().background;
  return 0.2126F * b.r + 0.7152F * b.g + 0.0722F * b.b > 0.5F;
}

MM_UI_INLINE auto context::_plot_up_down() const noexcept -> std::pair<color, color> {
  auto const& p = _plot_light() ? rose_pine::dawn : rose_pine::main;
  return {p.pine, p.love};
}

MM_UI_INLINE auto context::_plot_ramp() const noexcept -> std::array<color, 4> {
  auto const& p = _plot_light() ? rose_pine::dawn : rose_pine::main;
  return {lerp(_t().panel, p.pine, 0.25F), p.pine, p.gold, p.love};
}

MM_UI_INLINE float context::_plot_text_width(std::string_view text, float size) const {
  if (_fonts != nullptr && !text.empty()) {
    auto const w = _fonts->measure(text, size).x;
    if (std::isfinite(w) && w > 0.0F) {
      return w;
    }
  }
  return static_cast<float>(text.size()) * size * 0.55F;
}

MM_UI_INLINE auto context::_plot_corner_at(plot_place place, rect inner, float w, float h) noexcept -> vec2 {
  auto const right = place == plot_place::top_right || place == plot_place::bottom_right;
  auto const bottom = place == plot_place::bottom_right || place == plot_place::bottom_left;
  return {right ? inner.x + inner.w - w - 4.0F : inner.x + 6.0F, bottom ? inner.y + inner.h - h - 4.0F : inner.y + 4.0F};
}

MM_UI_INLINE auto context::_plot_place_of(plot_corner c) noexcept -> plot_place {
  switch (c) {
    case plot_corner::top_right: return plot_place::top_right;
    case plot_corner::top_left: return plot_place::top_left;
    case plot_corner::bottom_right: return plot_place::bottom_right;
    case plot_corner::bottom_left: return plot_place::bottom_left;
  }
  return plot_place::top_right;
}

MM_UI_INLINE unsigned context::_plot_corner_index(plot_place p) noexcept {
  return p == plot_place::top_right ? 0U : (p == plot_place::top_left ? 1U : (p == plot_place::bottom_right ? 2U : 3U));
}

MM_UI_INLINE bool context::_plot_is_corner(plot_place p) noexcept {
  return p == plot_place::top_right || p == plot_place::top_left || p == plot_place::bottom_right || p == plot_place::bottom_left;
}

MM_UI_INLINE bool context::_plot_node(
    std::string_view name,
    id_type id,
    _plot_state& state,
    plot_options const& o_in,
    node_options box_options) {
  _region_floor(box_options);
  auto o = o_in;
  o.log_x = o.log_x && !o.time_x;
  auto const disabled = box_options.disabled || _disabled_depth > 0;
  state.hidden.resize(state.series.size(), 0);
  state.ranges.assign(state.series.size(), {0.0, 1.0});
  auto const hidden = [&](std::size_t k) { return k < state.hidden.size() && state.hidden[k] != 0; };
  // the margins: room for the tick text, and for the colour bar of a heatmap
  auto const font = _t().font_size;
  auto const small = std::round(font * 0.85F);
  auto bar_scale = std::optional<std::size_t>{};
  for (std::size_t k = 0; k < state.series.size(); ++k) {
    auto const& se = state.series[k];
    if (se.kind != plot_kind::heatmap || hidden(k)) {
      continue;
    }
    auto lo = se.style.low.value_or(std::numeric_limits<double>::quiet_NaN());
    auto hi = se.style.high.value_or(std::numeric_limits<double>::quiet_NaN());
    if (!std::isfinite(lo) || !std::isfinite(hi)) {
      auto const range = value_range(se.cells.first(std::min(se.cells.size(), se.cols * se.rows)));
      lo = std::isfinite(lo) ? lo : range.first;
      hi = std::isfinite(hi) ? hi : range.second;
    }
    if (!std::isfinite(lo) || !std::isfinite(hi)) {
      lo = 0.0;
      hi = 1.0;
    }
    if (hi < lo) {
      std::swap(lo, hi);
    }
    if (se.style.log_scale && hi > 0.0 && !(lo > 0.0)) {
      lo = hi * 1.0e-9;
    }
    state.ranges[k] = {lo, hi};
    if (se.style.colour_bar && !bar_scale) {
      bar_scale = k;
    }
  }
  auto const bar_w = 10.0F;
  auto const bar_label_w = std::ceil(font * 3.4F);
  auto const margin_right = bar_scale ? 10.0F + bar_w + 4.0F + bar_label_w : 10.0F;
  auto const margin_left = std::ceil(font * 3.6F);
  auto const margin_bottom = std::ceil(font * 1.7F);
  auto const margin_top = o.title.empty() ? 8.0F : std::ceil(font * 1.8F);
  if (box_options.width.kind == size_kind::fit && !(box_options.content.x > 0.0F)) {
    box_options.width = grow();
  }
  if (box_options.height.kind == size_kind::fit && !(box_options.content.y > 0.0F)) {
    box_options.height = px(240.0F);
  }
  box_options.id = name;
  box_options.clip = true;
  box_options.interactive = !disabled;
  box_options.focusable = !disabled;
  box_options.uses_keys = key_use::arrows;
  box_options.cursor = cursor_shape::arrow;
  if (!(box_options.fill.a > 0.0F)) {
    box_options.fill = with_alpha_scaled(_t().panel, _t().panel_opacity);
  }
  // The plot is interactive (wheel, drag) but not a button: its background keeps its colour
  // under the pointer unless the caller asks for a hot or active colour.
  if (!box_options.fill_hot) {
    box_options.fill_hot = box_options.fill;
  }
  if (!box_options.fill_active) {
    box_options.fill_active = box_options.fill;
  }
  if (box_options.radius <= 0.0F) {
    box_options.radius = _t().radius;
  }
  if (!box_options.border) {
    box_options.border = border_style{_t().border, _t().border_width};
  }
  auto const* target = _target_rect(id);
  auto const area = target != nullptr ? *target : rect{};
  auto const inner = rect{margin_left, margin_top, std::max(1.0F, area.w - margin_left - margin_right),
                          std::max(1.0F, area.h - margin_top - margin_bottom)};
  auto const result = _interaction(id, disabled);
  // the target view
  auto const data_view = o.view ? fix_view(*o.view) : _plot_fit(state, o);
  if (!state.known) {
    state.known = true;
    state.from = state.to = state.shown = data_view;
    state.blend.snap(1.0F);
  }
  state.zoom_enabled = o.zoom && !disabled;
  auto next = state.to;
  auto const follows = o.fit && !o.view && !state.user_view;
  if (o.view || follows) {
    next = data_view;
  }
  auto const hovering = result.hovered || result.held;
  auto const pointer_fx = inner.w > 0.0F ? std::clamp(static_cast<double>(_pointer.x - area.x - inner.x) / static_cast<double>(inner.w), 0.0, 1.0) : 0.5;
  auto const pointer_fy = inner.h > 0.0F ? std::clamp(1.0 - static_cast<double>(_pointer.y - area.y - inner.y) / static_cast<double>(inner.h), 0.0, 1.0) : 0.5;
  auto snapped = false;
  auto snap_to = [&](plot_view v) {
    state.from = state.to = state.shown = v;
    state.blend.snap(1.0F);
    next = v;
    snapped = true;
  };
  auto user_changed = false;
  if (_live && !disabled) {
    auto const strip_left = state.wheel_at.x - area.x < inner.x;
    auto const strip_bottom = state.wheel_at.y - area.y > inner.y + inner.h;
    auto const steps_x = state.wheel_x + (strip_left ? 0.0 : state.wheel);
    auto const steps_y = state.wheel_y + (strip_bottom ? 0.0 : state.wheel);
    if ((std::fpclassify(steps_x) != FP_ZERO || std::fpclassify(steps_y) != FP_ZERO) && state.zoom_enabled) {
      next = zoom_view_axes(state.shown, pointer_fx, pointer_fy, std::pow(0.88, steps_x), std::pow(0.88, steps_y));
      state.user_view = true;
      user_changed = true;
    }
    state.wheel = state.wheel_x = state.wheel_y = 0.0;
    if (result.held && inner.w > 0.0F && inner.h > 0.0F) {
      if (state.dragging) {
        auto const dx = state.drag_mode == 2 ? 0.0 : static_cast<double>(_pointer.x - state.last_pointer.x) / static_cast<double>(inner.w);
        auto const dy = state.drag_mode == 1 ? 0.0 : static_cast<double>(_pointer.y - state.last_pointer.y) / static_cast<double>(inner.h);
        if (std::abs(dx) > 0.0 || std::abs(dy) > 0.0) {
          snap_to(pan_view(state.shown, -dx, dy));
          state.user_view = true;
          user_changed = true;
        }
      } else {
        // an axis strip pans its axis only
        auto const px_ = _press_position.x - area.x;
        auto const py_ = _press_position.y - area.y;
        state.drag_mode = px_ < inner.x ? 2 : (py_ > inner.y + inner.h ? 1 : 0);
      }
      state.dragging = true;
      state.last_pointer = _pointer;
    } else {
      state.dragging = false;
    }
    if (result.step_x != 0 || result.step_y != 0) {
      next = pan_view(state.to, 0.1 * static_cast<double>(result.step_x), -0.1 * static_cast<double>(result.step_y));
      state.user_view = true;
      user_changed = true;
    }
    if (result.clicked) {
      if (_time - state.last_click < 0.35) {
        state.user_view = false;
        next = o.view ? fix_view(*o.view) : _plot_fit(state, o);
        state.last_click = -1.0e9;
        user_changed = true;
      } else {
        state.last_click = _time;
      }
    }
  }
  // linked axes: the plot the user moves publishes its range, the others take it
  if (!o.link.empty() && !o.view) {
    auto const base = hash_id(o.link, root_id);
    auto const share_x = o.link_axes != plot_link::y;
    auto const share_y = o.link_axes != plot_link::x;
    auto sync = [&](bool share, id_type key, std::uint64_t& seen, double& low, double& high) {
      if (!share) {
        return;
      }
      auto& link = _plot_links[key];
      link.used = _frame;
      if (user_changed && !disabled) {
        link.lo = low;
        link.hi = high;
        link.snap = snapped;
        seen = ++link.stamp;
      } else if (link.stamp != 0U && seen != link.stamp) {
        low = link.lo;
        high = link.hi;
        seen = link.stamp;
        state.user_view = true;
        snapped = snapped || link.snap;
      }
    };
    auto const before = next;
    sync(share_x, hash_id("x", base), state.seen_x, next.x0, next.x1);
    sync(share_y, hash_id("y", base), state.seen_y, next.y0, next.y1);
    next = fix_view(next);
    if (snapped && !(next == before) && !user_changed) {
      snap_to(next);
    }
  }
  if (!(next == state.to)) {
    state.from = state.shown;
    state.to = next;
    state.blend.value = 0.0F;
    state.blend.velocity = 0.0F;
    state.blend.target = 1.0F;
  }
  if (state.stepped != _frame) {
    state.stepped = _frame;
    auto const channel = _make_channel(_t().response.layout);
    // _control_moving: _finish() rebuilds _moving from it (a plain _moving = true here was overwritten)
    if (_step(state.blend, channel, 0.001F, _snap)) {
      _control_moving = true;
    }
  }
  auto const t = static_cast<double>(std::clamp(state.blend.value, 0.0F, 1.0F));
  auto mix = [&](double a, double b) { return a + (b - a) * t; };
  state.shown = {mix(state.from.x0, state.to.x0), mix(state.from.x1, state.to.x1), mix(state.from.y0, state.to.y0),
                 mix(state.from.y1, state.to.y1)};
  state.shown = fix_view(state.shown);
  // the nodes: the plot, tick labels, title, legend, readout
  auto const view = state.shown;
  // about one tick for each 56 units across (80 for times) and 34 units up, never more than asked for
  auto const target_x = std::clamp(static_cast<int>(inner.w / (o.time_x ? 80.0F : 56.0F)), 2, std::max(2, o.ticks));
  auto const target_y = std::clamp(static_cast<int>(inner.h / 34.0F), 2, std::max(2, o.ticks));
  std::vector<double> ticks_x;
  std::vector<char> major_x;
  auto step_x = 1.0;
  auto time_unit_used = time_unit::second;
  if (o.time_x) {
    time_step used;
    for (auto const& tick : time_ticks(view.x0, view.x1, target_x, 256U, &used)) {
      ticks_x.push_back(tick.value);
      major_x.push_back(tick.major ? 1 : 0);
    }
    time_unit_used = used.unit;
    step_x = static_cast<double>(used.count) * unit_seconds(used.unit);
  } else {
    ticks_x = o.log_x ? log_ticks(std::pow(10.0, view.x0), std::pow(10.0, view.x1), inner.w > 260.0F ? 3.0 : 1.5)
                      : nice_ticks(view.x0, view.x1, target_x);
    step_x = nice_step(view.x1 - view.x0, target_x);
  }
  auto const ticks_y = o.log_y ? log_ticks(std::pow(10.0, view.y0), std::pow(10.0, view.y1), inner.h > 160.0F ? 3.0 : 1.5)
                               : nice_ticks(view.y0, view.y1, target_y);
  auto const step_y = nice_step(view.y1 - view.y0, target_y);
  auto const text_colour = with_alpha_scaled(_t().text, disabled ? _t().disabled_alpha : 0.75F);
  auto const ramp_default = _plot_ramp();
  auto const up_down = _plot_up_down();
  // the painter
  auto const index = static_cast<std::uint32_t>(_paints.size() + 1U);
  auto const grid = o.grid;
  auto const log_x = o.log_x;
  auto const log_y = o.log_y;
  auto const border_colour = with_alpha_scaled(_t().border, 0.9F);
  auto const dim = disabled ? _t().disabled_alpha : 1.0F;
  // The probe: the nearest sample or marked point to the pointer, within the radius.
  state.probe = {};
  if (o.probe && hovering && !disabled && inner.w > 0.0F && inner.h > 0.0F) {
    auto const local = vec2{_pointer.x - area.x, _pointer.y - area.y};
    auto const inner_rect = rect{inner.x, inner.y, inner.w, inner.h};
    auto best = static_cast<double>(o.probe_radius) * static_cast<double>(o.probe_radius);
    auto consider = [&](double x, double y, std::size_t series, bool marked) {
      if (!std::isfinite(x) || !std::isfinite(y) || (log_x && !(x > 0.0)) || (log_y && !(y > 0.0))) {
        return;
      }
      auto const q = view_to_area(view, inner_rect, _plot_tx(log_x, x), _plot_tx(log_y, y));
      auto const dx = static_cast<double>(q.x - local.x);
      auto const dy = static_cast<double>(q.y - local.y);
      auto const d2 = dx * dx + dy * dy;
      if (d2 < best) {
        best = d2;
        state.probe = {true, q, x, y, series, marked};
      }
    };
    for (std::size_t k = 0; k < state.series.size(); ++k) {
      auto const& se = state.series[k];
      if ((k < state.hidden.size() && state.hidden[k] != 0) || se.kind == plot_kind::heatmap) {
        continue;
      }
      auto const n = std::min(se.xs.size(), se.ys.size());
      for (std::size_t i = 0; i < n; ++i) {
        // a sample far to the left or right of the pointer cannot win: skip it without the mapping
        consider(se.xs[i], se.ys[i], k, false);
      }
    }
    for (std::size_t i = 0; i < state.marks.size(); ++i) {
      consider(state.marks[i].x, state.marks[i].y, state.series.size() + i, true);
    }
  }
  auto const probe_hit = state.probe;
  auto const accent_colour = _t().accent;
  auto const hover_point = (hovering && _live) ? std::optional<vec2>{vec2{_pointer.x, _pointer.y}} : std::nullopt;
  auto const bar_series = bar_scale;
  _paints.push_back([=, this, &state](draw_list& d, rect node_area, float visibility) {
    auto const plot_area = rect{node_area.x + inner.x, node_area.y + inner.y, inner.w, inner.h};
    auto const fade = visibility * dim;
    // Far outside the window nothing is seen, and a float must not overflow: positions are held to +-1e5.
    auto const bound = [](float v) { return std::isnan(v) ? 0.0F : std::clamp(v, -1.0e5F, 1.0e5F); };
    auto const map = [&](double x, double y) {
      auto const q = view_to_area(view, plot_area, x, y);
      return vec2{bound(q.x), bound(q.y)};
    };
    auto const colour_at = [&](std::size_t k) {
      auto const& s = state.series[k];
      std::span<color const> ramp = s.style.ramp.empty() ? std::span<color const>{ramp_default} : s.style.ramp;
      return ramp;
    };
    d.push_clip(plot_area);
    // heatmaps first: the grid lies over them
    for (std::size_t k = 0; k < state.series.size(); ++k) {
      auto const& se = state.series[k];
      if (se.kind != plot_kind::heatmap || (k < state.hidden.size() && state.hidden[k] != 0) || se.cols == 0U || se.rows == 0U ||
          se.cells.size() / se.rows < se.cols || !(se.x0 < se.x1) || !(se.y0 < se.y1) || !std::isfinite(se.x0 + se.x1 + se.y0 + se.y1)) {
        continue;
      }
      if ((log_x && !(se.x0 > 0.0)) || (log_y && !(se.y0 > 0.0))) {
        continue;
      }
      auto const vx0 = log_x ? std::pow(10.0, view.x0) : view.x0;
      auto const vx1 = log_x ? std::pow(10.0, view.x1) : view.x1;
      auto const vy0 = log_y ? std::pow(10.0, view.y0) : view.y0;
      auto const vy1 = log_y ? std::pow(10.0, view.y1) : view.y1;
      auto const cw = (se.x1 - se.x0) / static_cast<double>(se.cols);
      auto const ch = (se.y1 - se.y0) / static_cast<double>(se.rows);
      auto const [c0, c1] = cell_range(se.x0, cw, se.cols, vx0, vx1);
      auto const [r0, r1] = cell_range(se.y0, ch, se.rows, vy0, vy1);
      heatmap_reduce(se.cells, se.cols, se.rows, c0, c1, r0, r1, static_cast<std::size_t>(std::max(1.0F, plot_area.w / 3.0F)),
                     static_cast<std::size_t>(std::max(1.0F, plot_area.h / 3.0F)), state.grid);
      auto const ramp = colour_at(k);
      auto const [lo, hi] = state.ranges[k];
      for (std::size_t j = 0; j < state.grid.rows; ++j) {
        auto const ya = se.y0 + ch * static_cast<double>(r0 + j * state.grid.step_r);
        auto const yb = se.y0 + ch * static_cast<double>(std::min(r1, r0 + (j + 1U) * state.grid.step_r));
        auto const pa = map(log_x ? std::log10(se.x0) : se.x0, _plot_tx(log_y, ya));
        auto const pb = map(log_x ? std::log10(se.x0) : se.x0, _plot_tx(log_y, yb));
        for (std::size_t i = 0; i < state.grid.cols; ++i) {
          auto const f = scale_fraction(state.grid.values[j * state.grid.cols + i], lo, hi, se.style.log_scale);
          if (std::isnan(f)) {
            continue;
          }
          auto const xa = se.x0 + cw * static_cast<double>(c0 + i * state.grid.step_c);
          auto const xb = se.x0 + cw * static_cast<double>(std::min(c1, c0 + (i + 1U) * state.grid.step_c));
          auto const qa = map(_plot_tx(log_x, xa), view.y0).x;
          auto const qb = map(_plot_tx(log_x, xb), view.y0).x;
          auto const top = std::min(pa.y, pb.y);
          auto const bottom = std::max(pa.y, pb.y);
          d.add_shape({std::min(qa, qb), top, std::abs(qb - qa) + 0.5F, bottom - top + 0.5F},
                      with_alpha_scaled(color_ramp(ramp, f), fade), {}, 0.0F, 0.0F);
        }
      }
    }
    if (grid) {
      auto const line = with_alpha_scaled(border_colour, 0.55F * fade);
      auto const major = with_alpha_scaled(border_colour, 0.95F * fade);
      for (std::size_t i = 0; i < ticks_x.size(); ++i) {
        auto const x = map(_plot_tx(log_x, ticks_x[i]), view.y0).x;
        d.add_segment({x, plot_area.y}, {x, plot_area.y + plot_area.h}, 1.0F, i < major_x.size() && major_x[i] != 0 ? major : line);
      }
      for (auto const ty : ticks_y) {
        auto const y = map(view.x0, _plot_tx(log_y, ty)).y;
        d.add_segment({plot_area.x, y}, {plot_area.x + plot_area.w, y}, 1.0F, line);
      }
    }
    auto colour_index = std::size_t{0};
    for (std::size_t series_at = 0; series_at < state.series.size(); ++series_at) {
      auto const& se = state.series[series_at];
      auto const colour = with_alpha_scaled(se.style.tint.value_or(_plot_colour(colour_index)), fade);
      ++colour_index;
      if (se.kind == plot_kind::heatmap || (series_at < state.hidden.size() && state.hidden[series_at] != 0)) {
        continue;
      }
      auto const n = std::min(se.xs.size(), se.ys.size());
      if (n == 0U) {
        continue;
      }
      auto const baseline = map(view.x0, std::clamp(log_y ? view.y0 : 0.0, view.y0, view.y1)).y;
      if (se.kind == plot_kind::scatter) {
        for (std::size_t i = 0; i < n; ++i) {
          if (!std::isfinite(se.xs[i]) || !std::isfinite(se.ys[i]) || (log_x && !(se.xs[i] > 0.0)) || (log_y && !(se.ys[i] > 0.0))) {
            continue;
          }
          auto const p = map(_plot_tx(log_x, se.xs[i]), _plot_tx(log_y, se.ys[i]));
          if (p.x < plot_area.x - 8.0F || p.x > plot_area.x + plot_area.w + 8.0F || p.y < plot_area.y - 8.0F ||
              p.y > plot_area.y + plot_area.h + 8.0F) {
            continue;
          }
          auto const r = se.style.size * 0.5F;
          d.add_shape({p.x - r, p.y - r, 2.0F * r, 2.0F * r}, colour, {}, 0.0F, r);
        }
        continue;
      }
      if (se.kind == plot_kind::bars || se.kind == plot_kind::candles) {
        auto spacing = std::numeric_limits<double>::infinity();
        for (std::size_t i = 1; i < n; ++i) {
          auto const gap = std::abs(_plot_tx(log_x, se.xs[i]) - _plot_tx(log_x, se.xs[i - 1U]));
          if (gap > 0.0 && std::isfinite(gap)) {
            spacing = std::min(spacing, gap);
          }
        }
        auto const half_px = std::clamp(std::isfinite(spacing) ? static_cast<float>(spacing / (view.x1 - view.x0)) * plot_area.w * se.style.width * 0.5F
                                                               : 6.0F,
                                        0.0F, 1.0e4F);
        if (se.kind == plot_kind::candles) {
          auto const up = with_alpha_scaled(se.style.tint.value_or(up_down.first), fade);
          auto const down = with_alpha_scaled(se.style.down.value_or(up_down.second), fade);
          auto const ok = [&](double x, double y) { return std::isfinite(x) && std::isfinite(y) && (!log_x || x > 0.0) && (!log_y || y > 0.0); };
          for (std::size_t i = 0; i < n && i < se.open.size() && i < se.high.size() && i < se.low.size(); ++i) {
            auto const x = se.xs[i];
            auto const o_ = se.open[i];
            auto const c_ = se.ys[i];
            auto const h_ = std::max({se.high[i], o_, c_});
            auto const l_ = std::min({se.low[i], o_, c_});
            if (!ok(x, o_) || !ok(x, c_) || !ok(x, se.high[i]) || !ok(x, se.low[i])) {
              continue;
            }
            auto const px_ = map(_plot_tx(log_x, x), view.y0).x;
            if (px_ + half_px < plot_area.x || px_ - half_px > plot_area.x + plot_area.w) {
              continue;
            }
            auto const tint = c_ >= o_ ? up : down;
            auto const wick_top = map(_plot_tx(log_x, x), _plot_tx(log_y, h_)).y;
            auto const wick_bottom = map(_plot_tx(log_x, x), _plot_tx(log_y, l_)).y;
            d.add_segment({px_, wick_top}, {px_, wick_bottom}, 1.2F, tint);
            auto const body_a = map(_plot_tx(log_x, x), _plot_tx(log_y, o_)).y;
            auto const body_b = map(_plot_tx(log_x, x), _plot_tx(log_y, c_)).y;
            auto const body_top = std::min(body_a, body_b);
            d.add_shape({px_ - half_px, body_top, 2.0F * half_px, std::max(1.0F, std::abs(body_b - body_a))}, tint, {}, 0.0F,
                        std::min(1.5F, half_px));
          }
          continue;
        }
        for (std::size_t i = 0; i < n; ++i) {
          if (!std::isfinite(se.xs[i]) || !std::isfinite(se.ys[i]) || (log_x && !(se.xs[i] > 0.0))) {
            continue;
          }
          auto const top = map(_plot_tx(log_x, se.xs[i]), _plot_tx(log_y, std::max(se.ys[i], log_y ? 1.0e-300 : se.ys[i])));
          if (top.x + half_px < plot_area.x || top.x - half_px > plot_area.x + plot_area.w) {
            continue;
          }
          auto const y0 = std::min(top.y, baseline);
          auto const y1 = std::max(top.y, baseline);
          d.add_shape({top.x - half_px, y0, 2.0F * half_px, std::max(1.0F, y1 - y0)}, colour, {}, 0.0F, std::min(2.0F, half_px));
        }
        continue;
      }
      // line, step, area: the visible part, decimated
      state.points.clear();
      if (!log_x && !log_y) {
        decimate(se.xs.first(n), se.ys.first(n), view.x0, view.x1, static_cast<std::size_t>(std::max(1.0F, plot_area.w)), state.points);
      } else {
        for (std::size_t i = 0; i < n; ++i) {
          auto const ok = std::isfinite(se.xs[i]) && std::isfinite(se.ys[i]) && (!log_x || se.xs[i] > 0.0) && (!log_y || se.ys[i] > 0.0);
          state.points.emplace_back(ok ? _plot_tx(log_x, se.xs[i]) : se.xs[i], ok ? _plot_tx(log_y, se.ys[i]) : std::numeric_limits<double>::quiet_NaN());
        }
      }
      auto previous = std::optional<vec2>{};
      for (auto const& q : state.points) {
        if (!std::isfinite(q.second) || !std::isfinite(q.first)) {
          previous.reset();
          continue;
        }
        auto const p = map(q.first, q.second);
        if (previous) {
          if (se.kind == plot_kind::step) {
            d.add_segment(*previous, {p.x, previous->y}, se.style.thickness, colour);
            d.add_segment({p.x, previous->y}, p, se.style.thickness, colour);
          } else {
            d.add_segment(*previous, p, se.style.thickness, colour);
          }
          if (se.kind == plot_kind::area) {
            auto const fill = with_alpha_scaled(colour, 0.25F);
            auto const x0 = std::min(previous->x, p.x);
            auto const x1 = std::max(previous->x, p.x);
            auto const mid = (previous->y + p.y) * 0.5F;
            d.add_shape({x0, mid, std::max(0.5F, x1 - x0), std::max(0.0F, baseline - mid)}, fill, {}, 0.0F, 0.0F);
          }
        }
        previous = p;
      }
    }
    // the marked points of the program
    for (auto const& mark : state.marks) {
      if (!std::isfinite(mark.x) || !std::isfinite(mark.y) || (log_x && !(mark.x > 0.0)) || (log_y && !(mark.y > 0.0))) {
        continue;
      }
      auto const p = map(_plot_tx(log_x, mark.x), _plot_tx(log_y, mark.y));
      if (p.x < plot_area.x - 12.0F || p.x > plot_area.x + plot_area.w + 12.0F || p.y < plot_area.y - 12.0F ||
          p.y > plot_area.y + plot_area.h + 12.0F) {
        continue;
      }
      auto const colour = with_alpha_scaled(mark.style.tint.value_or(accent_colour), fade);
      auto const r = std::clamp(mark.style.size, 2.0F, 60.0F) * 0.5F;
      if (mark.style.ring) {
        d.add_shape({p.x - r, p.y - r, 2.0F * r, 2.0F * r}, with_alpha_scaled(colour, 0.18F), colour, 2.0F, r);
      } else {
        d.add_shape({p.x - r, p.y - r, 2.0F * r, 2.0F * r}, colour, {}, 0.0F, r);
      }
    }
    if (probe_hit.found) {
      // the snapped point: guide lines through it and a ring around it
      auto const at = vec2{node_area.x + probe_hit.at.x, node_area.y + probe_hit.at.y};
      auto const cross = with_alpha_scaled(text_colour, 0.3F * fade);
      d.add_segment({at.x, plot_area.y}, {at.x, plot_area.y + plot_area.h}, 1.0F, cross);
      d.add_segment({plot_area.x, at.y}, {plot_area.x + plot_area.w, at.y}, 1.0F, cross);
      d.add_shape({at.x - 6.0F, at.y - 6.0F, 12.0F, 12.0F}, with_alpha_scaled(accent_colour, 0.15F * fade),
                  with_alpha_scaled(text_colour, fade), 1.5F, 6.0F);
    } else if (hover_point) {
      auto const cross = with_alpha_scaled(text_colour, 0.35F * fade);
      d.add_segment({hover_point->x, plot_area.y}, {hover_point->x, plot_area.y + plot_area.h}, 1.0F, cross);
      d.add_segment({plot_area.x, hover_point->y}, {plot_area.x + plot_area.w, hover_point->y}, 1.0F, cross);
    }
    d.pop_clip();
    auto const axis = with_alpha_scaled(border_colour, fade);
    d.add_segment({plot_area.x, plot_area.y}, {plot_area.x, plot_area.y + plot_area.h}, 1.0F, axis);
    d.add_segment({plot_area.x, plot_area.y + plot_area.h}, {plot_area.x + plot_area.w, plot_area.y + plot_area.h}, 1.0F, axis);
    if (bar_series) {
      // the colour bar: the scale from high (top) to low
      auto const ramp = colour_at(*bar_series);
      constexpr auto slices = 48;
      auto const x = plot_area.x + plot_area.w + 8.0F;
      for (auto s = 0; s < slices; ++s) {
        auto const f = 1.0 - (static_cast<double>(s) + 0.5) / slices;
        auto const top = plot_area.y + plot_area.h * static_cast<float>(s) / slices;
        d.add_shape({x, top, bar_w, plot_area.h / slices + 0.5F}, with_alpha_scaled(color_ramp(ramp, f), fade), {}, 0.0F, 0.0F);
      }
    }
  });
  // the node (the painter runs when it is emitted)
  auto const plot_scope = _scope(box_options, axis::stack);
  _info[_open.back()].style.paint = index;
  // tick labels and the title: floating text nodes placed by the shown view
  // The labels are declared as nodes with their text kept in a stable store.
  _plot_labels.clear();
  _plot_labels.reserve(ticks_x.size() + ticks_y.size() + 2U);
  auto tick_text = [](double v, bool log, double step) {
    if (!log) {
      return format_tick(v, step);
    }
    char buffer[32];
    std::snprintf(buffer, sizeof buffer, "%.3g", v);
    return std::string{buffer};
  };
  for (auto const tx : ticks_x) {
    _plot_labels.push_back(o.time_x ? format_time(tx, time_unit_used) : tick_text(tx, o.log_x, step_x));
  }
  for (auto const ty : ticks_y) {
    _plot_labels.push_back(tick_text(ty, o.log_y, step_y));
  }
  auto at = std::size_t{0};
  for (auto const tx : ticks_x) {
    auto const g = scoped_id(static_cast<std::int64_t>(at));
    auto const p = view_to_area(view, {inner.x, inner.y, inner.w, inner.h}, _plot_tx(o.log_x, tx), view.y0);
    auto const w = static_cast<float>(_plot_labels[at].size()) * small * 0.55F;
    box({.id = "xt",
         .width = fit(),
         .height = fit(),
         .floating = true,
         .offset = {p.x - w * 0.5F, inner.y + inner.h + 3.0F},
         .layout_motion = motion::none,
         .keep_inside = false,
         .text = text_style{.content = _plot_labels[at], .size = small, .tint = text_colour},
         .passes_pointer = true});
    ++at;
  }
  for (auto const ty : ticks_y) {
    auto const g = scoped_id(static_cast<std::int64_t>(at));
    auto const p = view_to_area(view, {inner.x, inner.y, inner.w, inner.h}, view.x0, _plot_tx(o.log_y, ty));
    auto const w = static_cast<float>(_plot_labels[at].size()) * small * 0.55F;
    box({.id = "yt",
         .width = fit(),
         .height = fit(),
         .floating = true,
         .offset = {inner.x - w - 5.0F, p.y - small * 0.6F},
         .layout_motion = motion::none,
         .keep_inside = false,
         .text = text_style{.content = _plot_labels[at], .size = small, .tint = text_colour},
         .passes_pointer = true});
    ++at;
  }
  if (bar_scale) {
    auto const [lo, hi] = state.ranges[*bar_scale];
    auto const log_bar = state.series[*bar_scale].style.log_scale;
    auto const mid = log_bar && lo > 0.0 && hi > lo ? std::sqrt(lo * hi) : (lo + hi) * 0.5;
    auto const bar_step = nice_step(hi - lo, 4);
    std::string const texts[3] = {format_tick(hi, bar_step), format_tick(mid, bar_step), format_tick(lo, bar_step)};
    for (auto k = 0; k < 3; ++k) {
      auto const g = scoped_id(static_cast<std::int64_t>(k));
      auto const y = inner.y + inner.h * static_cast<float>(k) * 0.5F - small * 0.6F;
      box({.id = "cb",
           .width = fit(),
           .height = fit(),
           .floating = true,
           .offset = {inner.x + inner.w + 8.0F + bar_w + 4.0F, k == 0 ? y + small * 0.5F : (k == 2 ? y - small * 0.5F : y)},
           .layout_motion = motion::none,
           .keep_inside = false,
           .text = text_style{.content = texts[k], .size = small, .tint = text_colour, .align = alignment::start},
           .passes_pointer = true});
    }
  }
  if (!o.title.empty()) {
    box({.id = "title",
         .width = fit(),
         .height = fit(),
         .floating = true,
         .offset = {inner.x, 4.0F},
         .layout_motion = motion::none,
         .keep_inside = false,
         .text = text_style{.content = o.title, .size = font, .tint = disabled ? text_colour : _t().text},
         .passes_pointer = true});
  }
  // the legend: a click on a row hides or shows its series; the corner is the one with the least data
  auto legend_rows = 0;
  auto legend_w = 0.0F;
  if (o.legend) {
    for (auto const& se : state.series) {
      if (!se.style.label.empty()) {
        ++legend_rows;
        legend_w = std::max(legend_w, _plot_text_width(se.style.label, small) + 22.0F);
      }
    }
  }
  auto const row_h = small + 6.0F;
  auto legend_place = o.legend_at;
  if (legend_rows > 0 && (legend_place == plot_place::automatic || !_plot_is_corner(legend_place))) {
    std::array<std::size_t, 4> counts{};
    if (!o.log_x && !o.log_y) {
      auto const fw = std::min(0.45, static_cast<double>(legend_w + 8.0F) / std::max(1.0, static_cast<double>(inner.w)));
      auto const fh = std::min(0.6, static_cast<double>(row_h * static_cast<float>(legend_rows) + 8.0F) / std::max(1.0, static_cast<double>(inner.h)));
      for (std::size_t k = 0; k < state.series.size(); ++k) {
        auto const& se = state.series[k];
        if (!hidden(k) && se.kind != plot_kind::heatmap) {
          count_in_corners(se.xs, se.ys, view, fw, fh, counts);
          if (se.kind == plot_kind::candles) {
            count_in_corners(se.xs, se.high, view, fw, fh, counts);
          }
        }
      }
    }
    auto const excluded = _plot_is_corner(o.readout_at) ? 1U << _plot_corner_index(o.readout_at) : 0U;
    auto const best = least_covered(counts, excluded);
    // the old corner stays unless it is clearly worse: the legend does not jump
    auto const current = static_cast<std::size_t>(state.legend_corner);
    if ((excluded >> current & 1U) != 0U || counts[current] > counts[static_cast<std::size_t>(best)] + 2U) {
      state.legend_corner = best;
    }
    legend_place = _plot_place_of(state.legend_corner);
  }
  if (legend_rows > 0 && _plot_is_corner(legend_place)) {
    auto const origin = _plot_corner_at(legend_place, {inner.x, inner.y, inner.w, inner.h}, legend_w, row_h * static_cast<float>(legend_rows));
    auto row = 0;
    auto colour_index = std::size_t{0};
    for (std::size_t k = 0; k < state.series.size(); ++k) {
      auto const& se = state.series[k];
      auto const tint = se.style.tint.value_or(_plot_colour(colour_index));
      ++colour_index;
      if (se.style.label.empty()) {
        continue;
      }
      auto const g = scoped_id(static_cast<std::int64_t>(row));
      auto const entry = id_of("lg");
      auto const pressed = _interaction(entry, disabled);
      if (pressed.clicked && !disabled) {
        state.hidden[k] = state.hidden[k] != 0 ? 0 : 1;
        _delivered = true;
      }
      auto const shown = state.hidden[k] == 0;
      auto const keep = (disabled ? _t().disabled_alpha : 1.0F) * (shown ? 1.0F : 0.35F);
      auto const y = origin.y + static_cast<float>(row) * row_h;
      auto const swatch_colour = with_alpha_scaled(tint, keep);
      auto const name_colour = with_alpha_scaled(text_colour, shown ? 1.0F : 0.55F);
      auto const label = se.style.label;
      stack({.id = "lg",
             .width = px(legend_w),
             .height = px(row_h),
             .floating = true,
             .offset = {origin.x, y},
             .interactive = !disabled,
             .layout_motion = motion::none,
             .keep_inside = false,
             .cursor = cursor_shape::hand,
             .keeps_focus = true},
            [&] {
              box({.id = "swatch",
                   .width = px(10.0F),
                   .height = px(10.0F),
                   .floating = true,
                   .offset = {0.0F, (row_h - 10.0F) * 0.5F},
                   .fill = swatch_colour,
                   .radius = 2.0F,
                   .layout_motion = motion::none,
                   .keep_inside = false,
                   .passes_pointer = true});
              box({.id = "name",
                   .width = fit(),
                   .height = fit(),
                   .floating = true,
                   .offset = {14.0F, (row_h - small) * 0.5F - 1.0F},
                   .layout_motion = motion::none,
                   .keep_inside = false,
                   .text = text_style{.content = label, .size = small, .tint = name_colour, .align = alignment::start},
                   .passes_pointer = true});
            });
      ++row;
    }
  }
  // text next to the marked points
  for (std::size_t i = 0; i < state.marks.size(); ++i) {
    auto const& mark = state.marks[i];
    if (mark.style.label.empty() || !std::isfinite(mark.x) || !std::isfinite(mark.y) || (log_x && !(mark.x > 0.0)) ||
        (log_y && !(mark.y > 0.0))) {
      continue;
    }
    auto const p = view_to_area(view, {inner.x, inner.y, inner.w, inner.h}, _plot_tx(log_x, mark.x), _plot_tx(log_y, mark.y));
    if (p.x < inner.x - 4.0F || p.x > inner.x + inner.w + 4.0F || p.y < inner.y - 4.0F || p.y > inner.y + inner.h + 4.0F) {
      continue;
    }
    auto const g = scoped_id(static_cast<std::int64_t>(i));
    box({.id = "mark",
         .width = fit(),
         .height = fit(),
         .floating = true,
         .offset = {p.x + mark.style.size * 0.5F + 4.0F, p.y - small * 0.6F},
         .layout_motion = motion::none,
         .keep_inside = false,
         .text = text_style{.content = mark.style.label, .size = small, .tint = text_colour},
         .passes_pointer = true});
  }
  if (hovering && !disabled && inner.w > 0.0F && o.readout_at != plot_place::off) {
    auto const [dx, dy] = probe_hit.found ? std::pair<double, double>{log_x ? _plot_tx(true, probe_hit.x) : probe_hit.x, log_y ? _plot_tx(true, probe_hit.y) : probe_hit.y}
                                          : area_to_view(view, {inner.x, inner.y, inner.w, inner.h},
                                                         {_pointer.x - area.x, _pointer.y - area.y});
    auto const value_x = o.log_x ? std::pow(10.0, dx) : dx;
    auto const value_y = o.log_y ? std::pow(10.0, dy) : dy;
    auto number = [](double v) {
      char buffer[40];
      std::snprintf(buffer, sizeof buffer, "%.6g", v);
      return std::string{buffer};
    };
    _plot_readout = probe_hit.found ? (o.time_x ? format_time_full(value_x) : number(value_x)) + ", " + number(value_y)
                                    : (o.time_x ? format_time_full(dx) : format_tick(value_x, step_x)) + ", " + format_tick(value_y, step_y);
    if (probe_hit.found) {
      std::string_view label;
      if (probe_hit.marked) {
        label = state.marks[probe_hit.series - state.series.size()].style.label;
      } else {
        label = state.series[probe_hit.series].style.label;
      }
      if (!label.empty()) {
        _plot_readout = std::string{label} + ": " + _plot_readout;
      }
    }
    auto const near = probe_hit.found ? probe_hit.at : vec2{_pointer.x - area.x, _pointer.y - area.y};
    auto offset = vec2{std::min(near.x + 12.0F, std::max(0.0F, area.w - 90.0F)), std::max(0.0F, near.y - 24.0F)};
    if (_plot_is_corner(o.readout_at)) {
      auto const w = _plot_text_width(_plot_readout, small);
      offset = _plot_corner_at(o.readout_at, {inner.x, inner.y, inner.w, inner.h}, w, small + 2.0F);
      if (legend_rows > 0 && _plot_is_corner(legend_place) && legend_place == o.readout_at) {
        auto const bottom = legend_place == plot_place::bottom_right || legend_place == plot_place::bottom_left;
        offset.y += (bottom ? -1.0F : 1.0F) * row_h * static_cast<float>(legend_rows);
      }
    }
    box({.id = "readout",
         .width = fit(),
         .height = fit(),
         .floating = true,
         .offset = offset,
         .layout_motion = motion::none,
         .keep_inside = false,
         .text = text_style{.content = _plot_readout, .size = small, .tint = _t().text},
         .passes_pointer = true});
  }
  return hovering;
}

MM_UI_INLINE auto context::_t() const noexcept -> ui::theme const& { return _cur == 0U ? theme : _styles[_cur - 1U].value; }

MM_UI_INLINE auto context::_theme_of(std::uint32_t ref) const noexcept -> ui::theme const& {
  return ref == 0U || ref > _styles_used ? theme : _styles[ref - 1U].value;
}

MM_UI_INLINE void context::_pop_style() noexcept {
  if (_cur != 0U) {
    _cur = _styles[_cur - 1U].prev;
  }
}

MM_UI_INLINE void context::_strip_style(node_options& o) noexcept {
#define MM_UI_STYLE_RESET(name, field, type) o.name.reset();
  MM_UI_STYLE_FIELDS(MM_UI_STYLE_RESET)
#undef MM_UI_STYLE_RESET
}

MM_UI_INLINE context::_style_guard::_style_guard(_style_guard&& other) noexcept : _owner{std::exchange(other._owner, nullptr)} {}

MM_UI_INLINE context::_style_guard::~_style_guard() {
  if (_owner != nullptr) {
    _owner->_pop_style();
  }
}

MM_UI_INLINE auto context::_own_style(node_options& o) -> _style_guard {
  if (!_has_style(o)) [[likely]] {
    return {};
  }
  _push_style(o);
  _strip_style(o);
  return _style_guard{this};
}

MM_UI_INLINE void context::_apply_disabled(node_options& o) const {
  o.interactive = false;
  o.focusable = false;
  o.uses_keys = key_use::none;
  o.keeps_focus = false;
  o.hover_text.reset();
  o.disabled = false;
  auto const k = std::clamp(_t().disabled_alpha, 0.0F, 1.0F);
  o.fill = with_alpha_scaled(o.fill, k);
  if (o.border) {
    o.border->tint = with_alpha_scaled(o.border->tint, k);
  }
  if (o.text) {
    o.text->tint = with_alpha_scaled(o.text->tint.value_or(_t().text), k);
  }
  if (o.image) {
    o.image->tint = with_alpha_scaled(o.image->tint.value_or(color{1.0F, 1.0F, 1.0F, 1.0F}), k);
  }
}

MM_UI_INLINE auto context::_scope(node_options const& options, axis direction) -> scope {
  if (_has_style(options) || ((options.disabled || _disabled_depth > 0) && !_disabled_applied)) [[unlikely]] {
    return _scope_special(options, direction);
  }
  return _scope_core(options, direction);
}

MM_UI_INLINE auto context::_scope_core(node_options const& options, axis direction) -> scope {
  if (options.anchor) {
    auto resolved = options;
    _resolve_anchor(resolved, _peek_id(options));
    return _scope_core(resolved, direction);
  }
  auto const parent = _open.back();
  auto const index = static_cast<std::int32_t>(_nodes.size());
  auto& parent_info = _info[parent];
  auto seed = parent_info.id;
  auto* unnamed = &parent_info.unnamed;
  if (!_keys.empty() && _keys.back().owner == parent) {
    seed = _keys.back().seed;
    unnamed = &_keys.back().unnamed;
  }
  auto const id = options.id.empty() ? hash_combine(seed, (*unnamed)++) : hash_id(options.id, seed);
#if !defined(NDEBUG) || defined(MM_UI_CHECK_IDS)
  if (!_seen_ids.insert(id).second) {
    _duplicate_ids = true;
  }
#endif
  auto& parent_node = _nodes[parent];
  if (parent_node.last_child == no_node) {
    parent_node.first_child = index;
  } else {
    _nodes[static_cast<std::size_t>(parent_node.last_child)].next_sibling = index;
  }
  parent_node.last_child = index;
  auto const parent_index = static_cast<std::int32_t>(parent);

  auto& node = _nodes.emplace_back();
  node.spec = {direction,       options.width,   options.height,
               options.padding, options.gap,     options.justify,
               options.align_items};
  node.content = options.content;
  _add_ext(node, options);
  std::optional<_text_draw> text;
  std::optional<_text_fit> text_fit;
  if (options.text && _fonts != nullptr && !options.text->content.empty()) {
    text.emplace();
    text->size = options.text->size > 0.0F ? options.text->size : _t().font_size;
    text->tint = options.text->tint.value_or(_t().text);
    text->align = options.text->align;
    auto& cache = _text_cache_of(id, options.text->content, text->size);
    text->layout = cache.plain;
    auto const sizes_node = !(options.content.x > 0.0F) && !(options.content.y > 0.0F);
    if (sizes_node) {
      node.content = {std::ceil(cache.plain->size.x), std::ceil(cache.plain->size.y)};
    }
    if (options.text->wrap || options.text->ellipsis) {
      text_fit.emplace(_text_fit{&cache, cache.plain, options.text->wrap, options.text->ellipsis, sizes_node});
      if (options.text->wrap && sizes_node) {
        if (options.text->wrap->max_width > 0.0F) {
          node.content.x = std::min(node.content.x, options.text->wrap->max_width);
        }
        if (options.width.kind != size_kind::fit) {
          node.content.x = 0.0F;
        }
      }
      _fitted.push_back(index);
    }
  }
  if (_images != nullptr && options.image && !text) {
    auto const e = _images->get(options.image->id);
    auto const per = options.image->scale > 0.0F && std::isfinite(options.image->scale) ? options.image->scale : 1.0F;
    if (e.w > 0 && !(options.content.x > 0.0F) && !(options.content.y > 0.0F)) {
      node.content = {static_cast<float>(e.w) / per, static_cast<float>(e.h) / per};
    }
  }
  node.floating = options.floating;
  node.keep_inside = options.keep_inside;
  node.offset = options.offset;
  node.parent = parent_index;
  if (options.limits_window) {
    _limiters.push_back({index, options.limits_window->padding});
  }
  if (options.hover_text) {
    _note_hover(index, id, *options.hover_text);
  }

  auto& info = _info.emplace_back();
  info.id = id;
  info.style_ref = _cur;
  auto& style = info.style;
  style.fill = options.fill;
  style.border_color = options.border ? options.border->tint : color{0.0F, 0.0F, 0.0F, 0.0F};
  style.border = options.border ? options.border->width : 0.0F;
  style.radius = options.radius;
  style.interactive = options.interactive;
  style.blocker = (options.floating && !options.passes_pointer) || options.blocks_pointer;
  style.visible = options.visible;
  style.clip = options.clip;
  style.layout_motion = options.layout_motion;
  style.layout_character = options.layout_character.value_or(_t().response.layout_character);
  style.drives_layout = options.drives_layout;
  style.cursor = options.cursor;
  style.z = options.z;
  style.raisable = options.raise_on_press;
  style.overhang = options.overhang;
  style.focusable = options.focusable;
  style.scrollable = options.scrollable;
  style.virtual_item = options.virtual_item;
  _virtual_nodes += options.virtual_item ? 1U : 0U;
  style.uses_keys = options.uses_keys;
  style.keeps_focus = options.keeps_focus;
  style.focus_scope = options.focus_scope;
  style.text = std::move(text);
  style.text_fit = std::move(text_fit);
  style.image = _images != nullptr && options.image ? options.image : std::nullopt;
  style.shadow = options.floating ? options.shadow : std::nullopt;
  style.blur = options.blur;
  if (options.fill_gradient) {
    _gradients.push_back(*options.fill_gradient);
    style.gradient = static_cast<std::uint32_t>(_gradients.size());
  }
  if (options.interactive) {
    style.fill_hot = options.fill_hot.value_or(_lift(options.fill, 0.10F));
    style.fill_active = options.fill_active.value_or(_lift(options.fill, 0.20F));
  }
  _open.push_back(static_cast<std::size_t>(index));
  return scope{*this};
}

MM_UI_INLINE void context::_add_ext(layout_node& node, node_options const& options) {
  auto const wrap = options.wrap && !options.grid;
  if (!options.margin && !options.aspect && !options.shrink && !wrap && !options.grid &&
      !options.cell) {
    return;
  }
  layout_ext ext;
  if (options.margin && !options.floating) {
    ext.margin = *options.margin;
  }
  if (options.aspect) {
    ext.aspect = options.aspect->ratio;
    ext.follow = options.aspect->follow;
  }
  if (options.shrink) {
    ext.shrink = options.shrink->weight;
    ext.clips = options.clip;
  }
  if (wrap) {
    ext.wrap = true;
    ext.line_gap = options.wrap->line_gap;
    ext.line_align = options.wrap->line_align;
  }
  if (options.grid) {
    auto const& g = *options.grid;
    ext.grid = true;
    ext.line_gap = g.row_gap;
    ext.auto_row = g.auto_row;
    ext.columns_first = static_cast<std::uint32_t>(_aux.tracks.size());
    ext.columns_count = static_cast<std::uint32_t>(g.columns.size());
    _aux.tracks.insert(_aux.tracks.end(), g.columns.begin(), g.columns.end());
    ext.rows_first = static_cast<std::uint32_t>(_aux.tracks.size());
    ext.rows_count = static_cast<std::uint32_t>(g.rows.size());
    _aux.tracks.insert(_aux.tracks.end(), g.rows.begin(), g.rows.end());
  }
  if (options.cell) {
    ext.column_span = options.cell->column_span;
    ext.row_span = options.cell->row_span;
  }
  node.ext = static_cast<std::int32_t>(_aux.ext.size());
  _aux.ext.push_back(ext);
}

MM_UI_INLINE void context::_close() {
  if (_open.size() <= 1U) {
    _misuse = true;
    return;
  }
  if (!_keys.empty()) {
    _drop_keys();
  }
  auto& closing = _info[_open.back()];
  closing.subtree_end = static_cast<std::int32_t>(_nodes.size());
  if (closing.owns_disabled) [[unlikely]] {
    --_disabled_depth;
  }
  if (closing.owns_style) [[unlikely]] {
    _pop_style();
  }
  _open.pop_back();
}

MM_UI_INLINE context::_panel_guard::~_panel_guard() {
  _owner._panel_ranges.push_back({_panel, _first, _owner._info.size()});
  _owner._panel_now = _previous;
}

MM_UI_INLINE context::_panel_guard::_panel_guard(context& owner, id_type panel) noexcept : _owner{owner}, _panel{panel}, _previous{std::exchange(owner._panel_now, panel)}, _first{owner._info.size()} {}

MM_UI_INLINE void context::_tag_panel(_text_state& state) const noexcept {
  if (_panel_now != 0U) {
    state.panel = _panel_now;
  }
}

MM_UI_INLINE void context::_tag_panel(_scroll_state& state) const noexcept {
  if (_panel_now != 0U) {
    state.panel = _panel_now;
  }
}

MM_UI_INLINE auto context::_enter_panel(id_type panel) -> _panel_guard {
  if (_shared != nullptr) {
    if (auto const found = _shared->_panels.find(panel); found != _shared->_panels.end() && found->second.declarer != this) {
      auto& entry = found->second;
      auto kept = entry.carried ? std::static_pointer_cast<_handoff>(entry.carried) : std::make_shared<_handoff>();
      if (entry.declarer != nullptr) {
        entry.declarer->_take_panel(panel, *kept);
      }
      _put_panel(*kept);
      entry.carried.reset();
      entry.declarer = this;
    }
  }
  return _panel_guard{*this, panel};
}

MM_UI_INLINE void context::_take_panel(id_type panel, _handoff& out) {
  for (auto it = _texts.begin(); it != _texts.end();) {
    if (it->second.panel == panel) {
      out.texts[it->first] = std::move(it->second);
      it = _texts.erase(it);
    } else {
      ++it;
    }
  }
  for (auto it = _scrolls.begin(); it != _scrolls.end();) {
    if (it->second.panel == panel) {
      out.scrolls[it->first] = it->second;
      it = _scrolls.erase(it);
    } else {
      ++it;
    }
  }
  for (auto it = _docks.begin(); it != _docks.end();) {
    if (it->second.owner_panel == panel) {
      out.docks[it->first] = std::move(it->second);
      it = _docks.erase(it);
    } else {
      ++it;
    }
  }
  if (_focus != 0U && _focus_panel == panel) {
    out.focus = _focus;
    out.ring = _focus_visible;
    _focus = 0;
    _focus_panel = 0;
    _focus_chain.clear();
  }
}

MM_UI_INLINE void context::_put_panel(_handoff& in) {
  for (auto& [id, state] : in.texts) {
    _texts[id] = std::move(state);
  }
  for (auto& [id, state] : in.scrolls) {
    _scrolls[id] = state;
  }
  for (auto& [id, state] : in.docks) {
    _docks[id] = std::move(state);
  }
  if (in.focus != 0U) {
    _focus = in.focus;
    _focus_visible = in.ring;
  }
  in = {};
}

MM_UI_INLINE std::size_t context::_text_room(
    text_rules const& rules,
    std::string_view value,
    _text_state const& state) noexcept {
  if (rules.max_length == 0U) {
    return std::numeric_limits<std::size_t>::max();
  }
  auto const low = std::min({state.caret, state.anchor, value.size()});
  auto const high = std::min(std::max(state.caret, state.anchor), value.size());
  auto const kept = text_code_points(value.substr(0, low)) + text_code_points(value.substr(high));
  return rules.max_length > kept ? rules.max_length - kept : 0U;
}

MM_UI_INLINE void context::_text_touch(_text_state& state) const noexcept {
  state.last = _edit_kind::none;
  state.activity = _time;
}

MM_UI_INLINE bool context::_text_insertable(char32_t cp) noexcept {
  return cp >= 0x20U && cp != 0x7FU && !(cp >= 0x80U && cp <= 0x9FU);
}

MM_UI_INLINE std::string context::_text_clean(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (std::size_t i = 0; i < text.size();) {
    auto cp = utf8::decode(text, i);
    if (cp == U'\n' || cp == U'\r' || cp == U'\t') {
      cp = U' ';
    }
    if (_text_insertable(cp)) {
      utf8::append(out, cp);
    }
  }
  return out;
}

MM_UI_INLINE std::size_t context::_count_points(std::string_view text) noexcept {
  std::size_t n = 0;
  for (std::size_t i = 0; i < text.size(); ++n) {
    static_cast<void>(utf8::decode(text, i));
  }
  return n;
}

MM_UI_INLINE std::string context::_text_prepare(
    std::string_view text,
    _edit_policy const& policy,
    std::string_view value,
    std::size_t low,
    std::size_t high) {
  auto room = std::numeric_limits<std::size_t>::max();
  if (policy.max_length > 0U) {
    low = std::min(low, value.size());
    high = std::clamp(high, low, value.size());
    auto const kept = _count_points(value.substr(0, low)) + _count_points(value.substr(high));
    room = kept >= policy.max_length ? 0U : policy.max_length - kept;
  }
  std::string out;
  std::size_t used = 0;
  auto const emit = [&](char32_t cp) {
    if (used >= room || !(_text_insertable(cp) || (cp == U'\n' && policy.multiline))) {
      return;
    }
    if (policy.filter != nullptr && *policy.filter && !(*policy.filter)(cp)) {
      return;
    }
    utf8::append(out, cp);
    ++used;
  };
  for (std::size_t i = 0; i < text.size();) {
    auto cp = utf8::decode(text, i);
    if (cp == U'\r') {
      if (i < text.size() && text[i] == '\n') {
        ++i;
      }
      cp = U'\n';
    }
    if (cp == U'\n' && !policy.multiline) {
      cp = U' ';
    }
    if (cp == U'\t') {
      for (auto k = 0; k < std::max(1, policy.tab_width); ++k) {
        emit(U' ');
      }
    } else {
      emit(cp);
    }
  }
  return out;
}

MM_UI_INLINE void context::_text_record(_text_state& state, std::string const& value, _edit_kind kind) const {
  if (value.size() > _undo_bytes) {
    state.undo.clear();
    state.redo.clear();
    state.last = _edit_kind::none;
    return;
  }
  if (kind != _edit_kind::other && kind == state.last) {
    return;
  }
  state.undo.push_back({value, state.caret, state.anchor});
  if (state.undo.size() > _undo_steps) {
    state.undo.erase(state.undo.begin());
  }
  state.redo.clear();
  state.last = kind;
}

MM_UI_INLINE bool context::_text_replace(
    _text_state& state,
    std::string& value,
    std::size_t low,
    std::size_t high,
    std::string_view with,
    _edit_kind kind) const {
  low = std::min(low, value.size());
  high = std::clamp(high, low, value.size());
  if (low == high && with.empty()) {
    return false;
  }
  _text_record(state, value, kind);
  value.replace(low, high - low, with);
  state.caret = state.anchor = low + with.size();
  state.activity = _time;
  return true;
}

MM_UI_INLINE bool context::_text_step(_text_state& state, std::string& value, bool redo) const {
  auto& from = redo ? state.redo : state.undo;
  auto& to = redo ? state.undo : state.redo;
  if (from.empty()) {
    return false;
  }
  if (value.size() <= _undo_bytes) {
    to.push_back({value, state.caret, state.anchor});
  }
  auto snapshot = std::move(from.back());
  from.pop_back();
  value = std::move(snapshot.value);
  state.caret = utf8::align_cluster_down(value, snapshot.caret);
  state.anchor = utf8::align_cluster_down(value, snapshot.anchor);
  state.last = _edit_kind::none;
  state.activity = _time;
  return true;
}

MM_UI_INLINE void context::_clipboard_write(std::string_view text) {
  if (_clipboard_set) {
    _clipboard_set(text);
  } else {
    _clipboard_text = text;
  }
}

MM_UI_INLINE void context::_text_key(
    _text_state& state,
    std::string& value,
    _edit_event const& input,
    bool& changed,
    bool& submitted,
    text_rules const& rules,
    _edit_policy const* policy) {
  auto const secret = rules.secret;
  auto const shift = input.mods.shift;
  auto const ctrl = input.mods.control;
  auto const low = std::min(state.caret, state.anchor);
  auto const high = std::max(state.caret, state.anchor);
  auto const selecting = low != high;
  auto const move = [&](std::size_t to) {
    state.caret = to;
    if (!shift) {
      state.anchor = to;
    }
    _text_touch(state);
  };
  auto const edit = [&](std::size_t from, std::size_t to, _edit_kind kind) {
    changed = _text_replace(state, value, from, to, {}, kind) || changed;
  };
  switch (input.code) {
    case key::left:
      move(selecting && !shift && !ctrl ? low
           : ctrl                       ? (secret ? 0U : utf8::word_left(value, state.caret))
                                        : utf8::prev_cluster(value, state.caret));
      break;
    case key::right:
      move(selecting && !shift && !ctrl ? high
           : ctrl                       ? (secret ? value.size() : utf8::word_right(value, state.caret))
                                        : utf8::next_cluster(value, state.caret));
      break;
    case key::home:
      move(0U);
      break;
    case key::end:
      move(value.size());
      break;
    case key::backspace:
      if (selecting) {
        edit(low, high, _edit_kind::other);
      } else if (ctrl) {
        edit(secret ? 0U : utf8::word_left(value, state.caret), state.caret, _edit_kind::other);
      } else {
        edit(utf8::prev_cluster(value, state.caret), state.caret, _edit_kind::backspace);
      }
      break;
    case key::delete_key:
      if (selecting) {
        edit(low, high, _edit_kind::other);
      } else if (ctrl) {
        edit(state.caret, secret ? value.size() : utf8::word_right(value, state.caret), _edit_kind::other);
      } else {
        edit(state.caret, utf8::next_cluster(value, state.caret), _edit_kind::erase);
      }
      break;
    case key::enter:
      submitted = submitted || !input.repeat;
      break;
    case key::a:
      if (ctrl) {
        state.anchor = 0;
        state.caret = value.size();
        _text_touch(state);
      }
      break;
    case key::c:
      if (ctrl && selecting && !secret) {
        _clipboard_write(std::string_view{value}.substr(low, high - low));
      }
      break;
    case key::x:
      if (ctrl && selecting && !secret) {
        _clipboard_write(std::string_view{value}.substr(low, high - low));
        edit(low, high, _edit_kind::other);
      }
      break;
    case key::v:
      if (ctrl) {
        std::string text;
        if (policy != nullptr) {
          text = _text_prepare(_clipboard_read(), *policy, value, low, high);
        } else {
          auto const cleaned = text_filtered(rules, _text_clean(_clipboard_read()));
          text = text_limited(cleaned, _text_room(rules, value, state));
        }
        if (policy == nullptr || !text.empty()) {
          changed = _text_replace(state, value, low, high, text, _edit_kind::other) || changed;
        }
      }
      break;
    case key::z:
    case key::y:
      if (ctrl) {
        changed = _text_step(state, value, input.code == key::y || shift) || changed;
      }
      break;
    default:
      break;
  }
}

MM_UI_INLINE void context::_update_focus() {
  _focus_order.clear();
  _scope_nodes.clear();
  for (std::size_t i = 1; i < _nodes.size(); ++i) {
    if (_info[i].style.focusable && _info[i].style.visible) {
      _focus_order.push_back({_info[i].id, i});
    }
    if (_info[i].style.focus_scope && _info[i].style.visible) {
      _scope_nodes.push_back(i);
    }
  }
  if (_focus != 0U && !_find_focusable(_focus)) {
    _focus = 0;
  }
  // The active scope is the last one declared.
  _scope_first = 0;
  _scope_last = 0;
  _scope_active = 0;
  if (!_scope_nodes.empty()) {
    _scope_first = _scope_nodes.back();
    _scope_last = static_cast<std::size_t>(_info[_scope_first].subtree_end);
    _scope_active = _info[_scope_first].id;
  }
  // Scopes that are gone: the focus goes back to where it was.
  auto back_to = id_type{0};
  for (auto k = _scope_stack.size(); k-- > 0;) {
    auto const id = _scope_stack[k].id;
    if (std::none_of(_scope_nodes.begin(), _scope_nodes.end(), [&](std::size_t n) { return _info[n].id == id; })) {
      if (_scope_stack[k].restore) {
        back_to = _scope_stack[k].restore_to;
      }
      _scope_stack.erase(_scope_stack.begin() + static_cast<std::ptrdiff_t>(k));
    }
  }
  if (_focus == 0U && back_to != 0U) {
    auto const* target = _find_focusable(back_to);
    if (target != nullptr && _in_active_scope(target->index)) {
      _focus = back_to;
    }
  }
  // Scopes that appeared: remember the focus, and take it inside.
  auto entered = false;
  for (auto const n : _scope_nodes) {
    auto const id = _info[n].id;
    if (std::none_of(_scope_stack.begin(), _scope_stack.end(), [id](_scope_entry const& e) { return e.id == id; })) {
      _scope_stack.push_back({id, _focus, _info[n].style.focus_scope->restore});
      entered = entered || id == _scope_active;
    }
  }
  if (entered && _info[_scope_first].style.focus_scope->autofocus) {
    auto const* inside = _find_focusable(_focus);
    if (inside == nullptr || !_in_active_scope(inside->index)) {
      for (auto const& entry : _focus_order) {
        if (_in_active_scope(entry.index)) {
          _focus = entry.id;
          break;
        }
      }
    }
  }
  _focus_chain.clear();
  if (auto const* at = _focus != 0U ? _find_focusable(_focus) : nullptr) {
    for (auto i = at->index; i > 0U; i = static_cast<std::size_t>(_nodes[i].parent)) {
      _focus_chain.push_back(_info[i].id);
    }
  }
  _focus_panel = 0;
  if (auto const* at = _focus != 0U && !_panel_ranges.empty() ? _find_focusable(_focus) : nullptr) {
    for (auto const& range : _panel_ranges) {
      if (at->index >= range.first && at->index < range.last) {
        _focus_panel = range.panel;
        break;
      }
    }
  }
}

MM_UI_INLINE auto context::_find_focusable(id_type id) const noexcept -> _focus_entry const* {
  for (auto const& entry : _focus_order) {
    if (entry.id == id) {
      return &entry;
    }
  }
  return nullptr;
}

MM_UI_INLINE bool context::_in_active_scope(std::size_t index) const noexcept {
  return _scope_active == 0U || (index >= _scope_first && index < _scope_last);
}

MM_UI_INLINE bool context::_focus_in(id_type ancestor) const noexcept {
  return _focus != 0U && !_focus_chain.empty() && _focus_chain.front() == _focus &&
         std::find(_focus_chain.begin(), _focus_chain.end(), ancestor) != _focus_chain.end();
}

MM_UI_INLINE auto context::_focus_uses() const noexcept -> key_use {
  auto const* at = _find_focusable(_focus);
  return at != nullptr ? _info[at->index].style.uses_keys : key_use::none;
}

MM_UI_INLINE void context::_navigate(key code) {
  auto const* from = _find_focusable(_focus);
  if (from == nullptr) {
    return;
  }
  auto const c = _presented_rects[from->index];
  auto const horizontal = code == key::left || code == key::right;
  auto const forward = code == key::right || code == key::down;
  auto best = id_type{0};
  auto best_cost = 0.0F;
  auto best_across = 0.0F;
  for (auto const& entry : _focus_order) {
    if (entry.id == _focus || !_in_active_scope(entry.index) || _emit_items[entry.index].visibility <= 0.002F) {
      continue;
    }
    auto const r = _presented_rects[entry.index];
    if (!(r.w > 0.0F) || !(r.h > 0.0F)) {
      continue;
    }
    auto const along_c = horizontal ? c.x + c.w * 0.5F : c.y + c.h * 0.5F;
    auto const along_r = horizontal ? r.x + r.w * 0.5F : r.y + r.h * 0.5F;
    if (forward ? !(along_r > along_c) : !(along_r < along_c)) {
      continue;
    }
    auto const gap = horizontal ? (forward ? r.x - c.right() : c.x - r.right())
                                : (forward ? r.y - c.bottom() : c.y - r.bottom());
    auto const off = horizontal ? std::max(0.0F, std::max(c.y, r.y) - std::min(c.bottom(), r.bottom()))
                                : std::max(0.0F, std::max(c.x, r.x) - std::min(c.right(), r.right()));
    auto const across = std::abs(horizontal ? (r.y + r.h * 0.5F) - (c.y + c.h * 0.5F)
                                            : (r.x + r.w * 0.5F) - (c.x + c.w * 0.5F));
    auto const cost = std::max(0.0F, gap) + 2.0F * off;
    // Entries are in declaration order, so an equal one never replaces.
    if (best == 0U || cost < best_cost || (!(best_cost < cost) && across < best_across)) {
      best = entry.id;
      best_cost = cost;
      best_across = across;
    }
  }
  if (best != 0U) {
    _focus = best;
  }
}

MM_UI_INLINE void context::_scroll_page(float direction, bool sideways) {
  auto const move = [&](id_type id) {
    auto const found = _scrolls.find(id);
    if (found == _scrolls.end()) {
      return false;
    }
    return sideways ? _scroll_by_x(found->second, direction * found->second.x_view * 0.9F)
                    : _scroll_by(found->second, direction * found->second.view * 0.9F);
  };
  if (auto const* at = _focus != 0U ? _find_focusable(_focus) : nullptr) {
    for (auto i = at->index; i > 0U; i = static_cast<std::size_t>(_nodes[i].parent)) {
      if (_info[i].style.scrollable && move(_info[i].id)) {
        return;
      }
    }
  }
  if (_pointer_valid) {
    for (auto it = _hits.rbegin(); it != _hits.rend(); ++it) {
      if (it->scrollable && it->clip.contains(_pointer) && it->area.contains(_pointer) && move(it->id)) {
        return;
      }
    }
  }
}

MM_UI_INLINE int context::_hold_factor(double held) const noexcept {
  if (!_t().key_acceleration) {
    return 1;
  }
  auto const& a = *_t().key_acceleration;
  if (a.max_factor <= 1 || !(held >= static_cast<double>(a.delay))) {
    return 1;
  }
  if (!(a.ramp > 0.0F)) {
    return a.max_factor;
  }
  auto const extra = std::floor((held - static_cast<double>(a.delay)) / static_cast<double>(a.ramp));
  return extra >= static_cast<double>(a.max_factor) ? a.max_factor : std::min(a.max_factor, 2 + static_cast<int>(extra));
}

MM_UI_INLINE bool context::_deliver(float& value, float next) noexcept {
  if (next < value || next > value) {
    value = next;
    _delivered = true;
    return true;
  }
  return false;
}

MM_UI_INLINE void context::_focusable_control(node_options& options, std::string_view name) noexcept {
  options.id = name;
  options.interactive = true;
  options.focusable = true;
}

MM_UI_INLINE auto context::_hit_test(vec2 p) const noexcept -> _hit {
  for (auto it = _hits.rbegin(); it != _hits.rend(); ++it) {
    if (it->clip.contains(p) && it->area.contains(p)) {
      return {it->id, it->interactive, it->focusable, it->keeps_focus, true};
    }
  }
  return {};
}

MM_UI_INLINE auto context::_presented(id_type id) const -> rect {
  auto const* s = _states.find(id);
  return s != nullptr ? s->presented : rect{};
}

MM_UI_INLINE void context::_process_events() {
  _results.clear();
  _edit_events.clear();
  _key_presses.clear();
  _shortcut_regs_prev = _shortcut_regs;
  _typed.clear();
  _wheel = {};
  for (auto const& item : _queue) {
    if (auto const* moved = std::get_if<pointer_moved>(&item.value)) {
      _pointer = moved->position;
      _pointer_valid = true;
    } else if (std::get_if<pointer_left>(&item.value) != nullptr) {
      _pointer_valid = false;
    } else if (auto const* wheel = std::get_if<wheel_scrolled>(&item.value)) {
      _wheel = _wheel + wheel->delta;
      _on_wheel(wheel->delta, wheel->mods, item.time);
    } else if (auto const* change = std::get_if<pointer_button_changed>(&item.value)) {
      _on_button(*change, item.time);
    } else if (auto const* pressed = std::get_if<key_changed>(&item.value)) {
      _on_key(*pressed, item.time);
    } else if (auto const* gained = std::get_if<window_focus_changed>(&item.value)) {
      _on_window_focus(gained->focused);
    } else if (auto const* editing = std::get_if<text_editing>(&item.value)) {
      if (_focus != 0U) {
        _edit_events.push_back({_focus, key::unknown, {}, false, 0U, false, true, std::string{editing->view()}, editing->start,
                                editing->length});
      }
    } else if (auto const* typed = std::get_if<text_entered>(&item.value)) {
      _typed.push_back(typed->codepoint);
      if (_focus != 0U) {
        _edit_events.push_back({_focus, key::unknown, {}, false, typed->codepoint, true});
      }
    }
  }
  _queue.clear();
  auto const under = _pointer_valid ? _hit_test(_pointer) : _hit{};
  _over_ui = under.found;
  _hot = _active != 0U ? _active : (under.interactive ? under.id : 0U);
  _update_tip();
}

MM_UI_INLINE void context::_on_wheel(vec2 delta, modifiers mods, double time) {
  auto const vertical = delta.y < 0.0F || delta.y > 0.0F;
  auto const sideways = delta.x < 0.0F || delta.x > 0.0F;
  if (!_pointer_valid || !(vertical || sideways)) {
    return;
  }
  _tip_wheel = true;
  if (_focus != 0U && vertical) {
    // A number field that has the focus takes the wheel as Up and Down.
    auto const field = _controls.find(_focus);
    if (field != _controls.end() && field->second.wheel_stamp != ~std::uint64_t{0} &&
        _frame - field->second.wheel_stamp <= 1U && _hit_test(_pointer).id == _focus) {
      _edit_events.push_back({_focus, delta.y > 0.0F ? key::up : key::down, {}, false, 0U, false});
      return;
    }
  }
  // Only a region that holds the node on top at the pointer (it, or a node
  // inside it) takes the wheel: a pane above a region keeps the wheel, also
  // when the pane has nothing to scroll.
  auto const top = _hit_test(_pointer);
  if (!top.found) {
    return;
  }
  if (top.interactive) {
    _results.push_back({top.id, _result_kind::scrolled, 0, delta, mods});
  }
  std::vector<id_type> chain;
  {
    auto at = std::int32_t{-1};
    for (std::size_t k = 0; k < _info.size(); ++k) {
      if (_info[k].id == top.id) {
        at = static_cast<std::int32_t>(k);
        break;
      }
    }
    for (auto depth = 0; at >= 0 && static_cast<std::size_t>(at) < _info.size() && depth < 100000; ++depth) {
      chain.push_back(_info[static_cast<std::size_t>(at)].id);
      at = _nodes[static_cast<std::size_t>(at)].parent;
    }
  }
  if (!_plots.empty()) {
    for (auto const chain_id : chain) {
      auto const plot_found = _plots.find(chain_id);
      if (plot_found != _plots.end() && plot_found->second.zoom_enabled) {
        auto const amount = static_cast<double>(std::fpclassify(delta.y) != FP_ZERO ? delta.y : (mods.shift ? delta.x : 0.0F));
        // Shift: x only, Ctrl: y only (both: x; none: both axes, or the axis of the strip under the pointer)
        if (mods.shift && !mods.control) {
          plot_found->second.wheel_x += amount;
        } else if (mods.control && !mods.shift) {
          plot_found->second.wheel_y += amount;
        } else {
          plot_found->second.wheel += amount;
        }
        plot_found->second.wheel_at = _pointer;
        return;
      }
    }
  }
  // Each axis goes up the chain on its own: a region that cannot move
  // that way hands it to the parent. Shift turns a vertical wheel into a
  // sideways one for the first region that can move sideways; if none can,
  // it stays vertical.
  auto rest = delta;
  if (mods.shift && !sideways && vertical) {
    auto turned = vec2{-delta.y, 0.0F};
    if (_wheel_chain(chain, turned, time)) {
      return;
    }
  }
  (void)_wheel_chain(chain, rest, time);
}

MM_UI_INLINE bool context::_wheel_chain(std::vector<id_type> const& chain, vec2& rest, double time) {
  auto const& inertia = _t().scroll_inertia;
  for (auto it = _hits.rbegin(); it != _hits.rend(); ++it) {
    if (!it->scrollable || !it->clip.contains(_pointer) || !it->area.contains(_pointer) ||
        std::find(chain.begin(), chain.end(), it->id) == chain.end()) {
      continue;
    }
    auto const found = _scrolls.find(it->id);
    if (found == _scrolls.end()) {
      continue;
    }
    auto& state = found->second;
    if ((rest.y < 0.0F || rest.y > 0.0F)) {
      auto const amount = -rest.y * _t().scroll_step;
      if (_scroll_by(state, amount)) {
        rest.y = 0.0F;
        if (inertia) {
          _fling_note(state.fling, state.wheel_time, time, amount, *inertia);
        }
      }
    }
    if ((rest.x < 0.0F || rest.x > 0.0F)) {
      auto const amount = rest.x * _t().scroll_step;
      if (_scroll_by_x(state, amount)) {
        rest.x = 0.0F;
        if (inertia) {
          _fling_note(state.x_fling, state.x_wheel_time, time, amount, *inertia);
        }
      }
    }
    if (!(rest.x < 0.0F || rest.x > 0.0F) && !(rest.y < 0.0F || rest.y > 0.0F)) {
      return true;
    }
  }
  return false;
}

MM_UI_INLINE bool context::_scroll_key(key_changed const& pressed) {
  auto const found = _scrolls.find(_focus);
  if (found == _scrolls.end() || !found->second.keyed) {
    return false;
  }
  auto& state = found->second;
  auto const step = _t().scroll_step * (pressed.mods.shift ? 5.0F : 1.0F);
  auto const along_x = pressed.mods.shift ? state.x_max > 0.0F : state.max <= 0.0F;
  switch (pressed.code) {
    case key::left:
      return _scroll_by_x(state, -step);
    case key::right:
      return _scroll_by_x(state, step);
    case key::up:
      return _scroll_by(state, -step);
    case key::down:
      return _scroll_by(state, step);
    case key::home:
      return along_x ? _scroll_by_x(state, -state.x_max) : _scroll_by(state, -state.max);
    case key::end:
      return along_x ? _scroll_by_x(state, state.x_max) : _scroll_by(state, state.max);
    default:
      return false;
  }
}

MM_UI_INLINE void context::_on_window_focus(bool focused) {
  if (focused == _window_focused) {
    return;
  }
  _window_focused = focused;
  if (!focused) {
    _hold_key = key::unknown;
    if (_active != 0U) {
      _results.push_back({_active, _result_kind::released, 0});
      _active = 0;
    }
  }
}

MM_UI_INLINE bool context::_focus_claims(chord const& what) const noexcept {
  if (_focus == 0U || what.mods.control || what.mods.alt || what.mods.super) {
    return false;
  }
  auto const uses = _focus_uses();
  auto const code = what.code;
  auto const function = static_cast<int>(code) >= static_cast<int>(key::f1) &&
                        static_cast<int>(code) <= static_cast<int>(key::f12);
  if (code == key::escape || function) {
    return false;
  }
  if (code == key::tab) {
    return !what.mods.shift && has(uses, key_use::tab);
  }
  if (has(uses, key_use::text)) {
    return true;
  }
  switch (code) {
    case key::enter:
    case key::space: return true;
    case key::left: return has(uses, key_use::left);
    case key::right: return has(uses, key_use::right);
    case key::up: return has(uses, key_use::up);
    case key::down: return has(uses, key_use::down);
    case key::page_up:
    case key::page_down: return has(uses, key_use::page);
    case key::home:
    case key::end: return uses != key_use::none;
    default: return false;
  }
}

MM_UI_INLINE bool context::_focus_chain_has(id_type focus, id_type ancestor) const noexcept {
  return focus != 0U && !_focus_chain.empty() && _focus_chain.front() == focus &&
         (ancestor == root_id || std::find(_focus_chain.begin(), _focus_chain.end(), ancestor) != _focus_chain.end());
}

MM_UI_INLINE bool context::_note_key_press(key_changed const& pressed) {
  auto const what = chord{pressed.code, pressed.mods};
  auto const claimed = _focus_claims(what);
  _key_presses.push_back({what, pressed.repeat, _focus, claimed, false});
  if (claimed || !what.valid()) {
    return false;
  }
  return std::any_of(_shortcut_regs.begin(), _shortcut_regs.end(), [&](_shortcut_reg const& reg) {
    return reg.code == what.packed() && (reg.scope != shortcut_scope::focus || _focus_chain_has(_focus, reg.node));
  });
}

MM_UI_INLINE double context::_debug_now() const {
  return _debug.clock ? _debug.clock()
                      : std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

MM_UI_INLINE void context::_debug_panel() {
  auto const& st = _debug.stats;
  auto const hex = [](id_type id) { return std::format("0x{:016x}", id); };
  std::string lines[9];
  lines[0] = std::format("frame {:.2f} ms  step {:.1f} ms", st.cpu_ms, st.interval_ms);
  lines[1] = std::format("passes {} (dry {}, live 1, settle {})", st.passes, st.dry ? 1 : 0, st.settled ? 1 : 0);
  lines[2] = std::format("nodes {}  ghosts {}  states {}", st.nodes, st.ghosts, st.states);
  lines[3] = std::format("draw {} inst  {} styles  {} cmds  {} blurs", st.instances, st.styles, st.commands, st.blurs);
  lines[4] = std::format("text {} layouts  {} glyphs", st.text_caches, st.glyphs);
  lines[5] = "hot " + hex(st.hot) + (st.active != 0U ? "  held" : "");
  lines[6] = "focus " + hex(st.focus);
  lines[7] = "hover " + hex(st.hover) + std::format("  depth {}", st.hover_depth);
  lines[8] = std::format("rect {:.1f} {:.1f}  {:.1f} x {:.1f}", st.hover_rect.x, st.hover_rect.y, st.hover_rect.w, st.hover_rect.h);
  auto const width = 310.0F;
  _debug.panel_first = _info.size();
  panel({.id = "mm_debug", .width = px(width), .floating = true,
         .offset = {std::max(0.0F, _size.x - width - 8.0F), 8.0F}, .z = 1 << 21, .passes_pointer = true},
        [&] {
          for (auto k = 0; k < 9; ++k) {
            label(lines[k], {.id = std::string{"l"} + std::to_string(k)});
          }
        });
  _debug.panel_last = _info.size();
}

MM_UI_INLINE void context::_debug_finish() {
  auto& st = _debug.stats;
  auto const& o = _debug.options;
  st.interval_ms = static_cast<double>(_dt) * 1000.0;
  st.passes = (_passes.dry ? 1 : 0) + 1 + (_passes.settled ? 1 : 0);
  st.dry = _passes.dry;
  st.settled = _passes.settled;
  st.nodes = _nodes.size();
  st.ghosts = _ghosts.size();
  st.states = _states.size();
  st.instances = _draw.instances().size();
  st.styles = _draw.styles().size();
  st.commands = _draw.commands().size();
  st.blurs = _draw.blurs().size();
  st.text_caches = _text_caches.size();
  st.glyphs = _fonts != nullptr ? _fonts->atlas().cached() : 0U;
  st.hot = _hot;
  st.active = _active;
  st.focus = _focus;
  auto const in_panel = [&](std::size_t i) { return i >= _debug.panel_first && i < _debug.panel_last; };
  st.hover = 0;
  st.hover_rect = {};
  st.hover_depth = 0;
  auto hovered = std::size_t{0};
  if (_pointer_valid) {
    for (auto i = _info.size(); i-- > 1;) {
      if (!in_panel(i) && _emit_items[i].visibility > 0.002F && _presented_rects[i].contains(_pointer)) {
        hovered = i;
        break;
      }
    }
  }
  if (hovered != 0U) {
    st.hover = _info[hovered].id;
    st.hover_rect = _presented_rects[hovered];
    for (auto at = static_cast<std::int32_t>(hovered); at > 0 && st.hover_depth < 100000;
         at = _nodes[static_cast<std::size_t>(at)].parent) {
      ++st.hover_depth;
    }
  }
  st.outlined = 0;
  if (!o.outlines) {
    return;
  }
  auto const window = rect{0.0F, 0.0F, _size.x, _size.y};
  _draw.push_clip(window);
  for (std::size_t i = 1; i < _info.size(); ++i) {
    auto const& r = _presented_rects[i];
    if (in_panel(i) || r.empty() || intersect(r, window).empty()) {
      continue;
    }
    auto const id = _info[i].id;
    auto const strong = id == _active ? o.active_color
                        : id == _focus ? o.focus_color
                        : id == _hot   ? o.hot_color
                        : i == hovered && o.hover ? o.hover_color
                                                  : o.outline_color;
    _draw.add_shape(r, {0.0F, 0.0F, 0.0F, 0.0F}, strong, 1.0F, 0.0F);
    ++st.outlined;
  }
  _draw.pop_clip();
}

MM_UI_INLINE bool context::_shortcut_fire(
    chord const& what,
    shortcut_scope where,
    bool enabled,
    bool repeat,
    bool from_menu) {
  if (!what.valid()) {
    _misuse = true;
    return false;
  }
  if (!_live || !enabled || _disabled_depth > 0U) {
    return false;
  }
  auto const node = where == shortcut_scope::focus && !_open.empty() ? _info[_open.back()].id : id_type{0};
  auto const code = what.packed();
  for (auto const& reg : _shortcut_regs) {
    if (reg.code == code && reg.scope == where && reg.node == node) {
      _misuse = _misuse || reg.from_menu == from_menu;
      return false;
    }
  }
  _shortcut_regs.push_back({code, where, node, from_menu});
  auto const global = where == shortcut_scope::global && _shared != nullptr;
  auto const outranked = [&](chord const& press) {
    if (where == shortcut_scope::focus) {
      return false;
    }
    return std::any_of(_shortcut_regs_prev.begin(), _shortcut_regs_prev.end(), [&](_shortcut_reg const& reg) {
      return reg.code == press.packed() && reg.scope == shortcut_scope::focus && _focus_chain_has(_focus, reg.node);
    });
  };
  auto const same_press = [](auto const& a, auto const& b) { return a.what == b.what && a.repeat == b.repeat; };
  auto const take = [&](auto& presses) {
    for (auto& press : presses) {
      if (press.consumed || press.claimed || !(press.what == what) || (press.repeat && !repeat)) {
        continue;
      }
      if constexpr (std::is_same_v<std::remove_reference_t<decltype(press)>, _key_press>) {
        if (where == shortcut_scope::focus && !_focus_chain_has(press.focus, node)) {
          continue;
        }
        if (outranked(press.what)) {
          continue;
        }
        press.consumed = true;
        if (_shared != nullptr) {
          for (auto& twin : _shared->_global_keys) {
            if (twin.origin == this && !twin.consumed && same_press(twin, press)) {
              twin.consumed = true;
              break;
            }
          }
        }
      } else {
        if (press.local_wins) {
          continue;
        }
        press.consumed = true;
        if (press.origin == this) {
          for (auto& twin : _key_presses) {
            if (!twin.consumed && same_press(twin, press)) {
              twin.consumed = true;
              break;
            }
          }
        }
      }
      return true;
    }
    return false;
  };
  auto const fired = global ? take(_shared->_global_keys) : take(_key_presses);
  if (fired) {
    _delivered = true;
  }
  return fired;
}

MM_UI_INLINE void context::_on_key(key_changed const& pressed, double time) {
  if (!pressed.down) {
    if (pressed.code == _hold_key) {
      _hold_key = key::unknown;
    }
    return;
  }
  if (_note_key_press(pressed)) {
    return;  // a shortcut of the last frame takes it
  }
  if (_focus != 0U) {
    _edit_events.push_back({_focus, pressed.code, pressed.mods, pressed.repeat, 0U, false});
  }
  if (_focus != 0U && _scroll_key(pressed)) {
    _focus_visible = true;
    return;
  }
  switch (pressed.code) {
    case key::tab: {
      if (!pressed.mods.shift && has(_focus_uses(), key_use::tab)) {
        break;  // the focused node inserts it
      }
      // The order of the last frame, inside the active focus scope. Past
      // the end it goes around.
      _tab.clear();
      for (auto const& entry : _focus_order) {
        if (_in_active_scope(entry.index)) {
          _tab.push_back(entry.id);
        }
      }
      if (!_tab.empty()) {
        auto const count = _tab.size();
        auto const found = std::find(_tab.begin(), _tab.end(), _focus);
        auto next = std::size_t{0};
        if (found == _tab.end()) {
          next = pressed.mods.shift ? count - 1U : 0U;
        } else {
          auto const at = static_cast<std::size_t>(found - _tab.begin());
          next = pressed.mods.shift ? (at + count - 1U) % count : (at + 1U) % count;
        }
        _focus = _tab[next];
      }
      _focus_visible = true;
      break;
    }
    case key::escape:
      _focus = 0;
      _escape_seen = true;
      if (!_popup_ids.empty()) {
        _popup_escaped.push_back(_popup_ids.back());
      }
      break;
    case key::enter:
    case key::space:
      if (_focus != 0U && !pressed.repeat) {
        _focus_visible = true;
        _results.push_back({_focus, _result_kind::clicked, 1});
      }
      break;
    case key::left:
    case key::down:
    case key::right:
    case key::up: {
      // A held key steps faster the longer it is held.
      auto factor = 1;
      if (pressed.repeat && _hold_key == pressed.code) {
        factor = _hold_factor(time - _hold_start);
      } else {
        _hold_key = pressed.code;
        _hold_start = time;
      }
      if (_focus == 0U) {
        break;
      }
      _focus_visible = true;
      auto const bit = pressed.code == key::left    ? key_use::left
                       : pressed.code == key::right ? key_use::right
                       : pressed.code == key::up    ? key_use::up
                                                    : key_use::down;
      if (!has(_focus_uses(), bit)) {
        _navigate(pressed.code);
        break;
      }
      auto const forward = pressed.code == key::right || pressed.code == key::up;
      auto const amount = (pressed.mods.shift ? 5 : 1) * factor;
      _results.push_back({_focus, _result_kind::step, forward ? amount : -amount});
      auto const screen = pressed.code == key::right || pressed.code == key::down ? amount : -amount;
      _results.push_back({_focus, pressed.code == key::left || pressed.code == key::right ? _result_kind::step_x
                                                                                         : _result_kind::step_y,
                          screen});
      break;
    }
    case key::home:
    case key::end:
      if (_focus != 0U) {
        _focus_visible = true;
        _results.push_back({_focus, _result_kind::step, pressed.code == key::end ? 1000 : -1000});
      }
      break;
    case key::page_up:
    case key::page_down:
      if (_focus != 0U && has(_focus_uses(), key_use::page)) {
        _focus_visible = true;
        _results.push_back({_focus, _result_kind::page, pressed.code == key::page_up ? 1 : -1});
      } else {
        _scroll_page(pressed.code == key::page_down ? 1.0F : -1.0F, pressed.mods.shift);
      }
      break;
    default:
      break;
  }
}

MM_UI_INLINE void context::_note_popup_press(id_type under) {
  for (auto const popup : _popup_ids) {
    auto inside = false;
    for (std::size_t i = 0; i < _info.size() && !inside; ++i) {
      if (_info[i].id != popup) {
        continue;
      }
      auto const end = std::min(static_cast<std::size_t>(_info[i].subtree_end), _info.size());
      for (auto j = i; j < end && under != 0U; ++j) {
        if (_info[j].id == under) {
          inside = true;
          break;
        }
      }
      break;
    }
    if (!inside) {
      _popup_outside.push_back(popup);
    }
  }
}

MM_UI_INLINE void context::_on_button(pointer_button_changed const& change, double time) {
  auto const under = _pointer_valid ? _hit_test(_pointer) : _hit{};
  if (change.down && _pointer_valid) {
    // The topmost pane under the pointer comes to the front.
    for (auto it = _hits.rbegin(); it != _hits.rend(); ++it) {
      if (it->raisable && it->clip.contains(_pointer) && it->area.contains(_pointer)) {
        _raise_request = it->id;
        break;
      }
    }
  }
  if (change.down && _pointer_valid) {
    _note_popup_press(under.found ? under.id : 0U);
  }
  _tip_press = _tip_press || change.down;
  if (change.down) {
    // A click focuses what it presses, if that can be focused, and takes the
    // focus from everything else. The ring is for the keyboard.
    // Inside a focus scope, a click on something outside it does not take
    // the focus. The chrome of a pane (keeps_focus) leaves it alone.
    auto const target = under.interactive && under.focusable ? under.id : 0U;
    auto const outside = target != 0U && [&] {
      auto const* at = _find_focusable(target);
      return at != nullptr && !_in_active_scope(at->index);
    }();
    if (!outside && !(under.interactive && under.keeps_focus)) {
      _focus = target;
      _focus_visible = false;
    }
    if (under.interactive && change.button != pointer_button::left) {
      _side_press = {under.id, change.button};
    } else if (under.interactive && _active == 0U) {
      _active = under.id;
      _active_button = change.button;
      _press_position = _pointer;
      _results.push_back({under.id, _result_kind::pressed, 0, {}, change.mods});
    }
    return;
  }
  if (change.button != pointer_button::left) {
    auto const press = _side_press;
    _side_press = {};
    if (press.id != 0U && press.button == change.button && under.interactive && under.id == press.id) {
      _results.push_back({press.id, change.button == pointer_button::right ? _result_kind::right_clicked
                                                                           : _result_kind::middle_clicked,
                          1, _pointer});
    }
    return;
  }
  if (_active == 0U || change.button != _active_button) {
    return;
  }
  _results.push_back({_active, _result_kind::released, 0});
  if (under.interactive && under.id == _active) {
    auto const dx = _pointer.x - _last_click_position.x;
    auto const dy = _pointer.y - _last_click_position.y;
    auto const repeat = _last_click_id == _active && time - _last_click_time <= 0.4 &&
                        dx * dx + dy * dy <= 16.0F;
    _click_count = repeat ? _click_count + 1 : 1;
    _last_click_id = _active;
    _last_click_time = time;
    _last_click_position = _pointer;
    _results.push_back({_active, _result_kind::clicked, _click_count, {}, change.mods});
  }
  _active = 0;
}

MM_UI_INLINE auto context::_interaction(id_type id, bool off) -> interaction {
  interaction result;
  if (off || _disabled_depth > 0) {
    if (_active == id) {
      _active = 0;
    }
    return result;
  }
  result.hovered = _hot == id;
  result.held = _active == id;
  result.focused = _focus == id;
  if (result.held) {
    result.drag = _pointer - _press_position;
  }
  if (_live) {
    for (auto const& entry : _results) {
      if (entry.id != id) {
        continue;
      }
      switch (entry.kind) {
        case _result_kind::pressed:
          result.pressed = true;
          result.mods = entry.mods;
          break;
        case _result_kind::released:
          result.released = true;
          break;
        case _result_kind::clicked:
          result.clicked = true;
          result.clicks = entry.clicks;
          result.mods = entry.mods;
          break;
        case _result_kind::step:
          result.step += entry.clicks;
          break;
        case _result_kind::page:
          result.page += entry.clicks;
          break;
        case _result_kind::step_x:
          result.step_x += entry.clicks;
          break;
        case _result_kind::step_y:
          result.step_y += entry.clicks;
          break;
        case _result_kind::right_clicked:
          result.right_clicked = true;
          result.at = entry.at;
          break;
        case _result_kind::middle_clicked:
          result.middle_clicked = true;
          result.at = entry.at;
          break;
        case _result_kind::scrolled:
          result.scrolled = result.scrolled + entry.at;
          break;
      }
      _delivered = true;
    }
  }
  return result;
}
#endif
#undef MM_UI_STYLE_ANY
#undef MM_UI_STYLE_SET

#ifdef MM_UI_BODIES
MM_UI_INLINE context::context() = default;
#endif

}  // namespace mm::ui

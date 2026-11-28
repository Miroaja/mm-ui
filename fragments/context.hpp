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
#include <cmath>
#include <concepts>
#include <cstdint>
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

#include "anim.hpp"
#include "dock.hpp"
#include "draw.hpp"
#include "input.hpp"
#include "layout.hpp"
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
// down to its minimum content size. See ui_layout.hpp.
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

// What a text field shows while it is empty.
struct placeholder_style {
  std::string_view content{};
  std::optional<color> tint{};  // no value: the text color, faded
};

// The keys that a focused node handles itself. The arrow keys that it does not
// handle move the focus to the nearest focusable node in that direction.
// `page` is Page Up and Page Down. Home and End are always the node's.
enum class key_use : std::uint8_t {
  none = 0,
  left = 1,
  right = 2,
  up = 4,
  down = 8,
  page = 16,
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
  // Text fields: shown while the value is empty. No value: nothing.
  std::optional<placeholder_style> placeholder{};
  // Floating only: the node does not take the pointer (floating nodes
  // block it otherwise), so what is under it gets the press.
  bool passes_pointer{false};
};

// The rows of ui.list: all as high as `item_height`; `overscan` rows are
// declared beyond the view on each side.
struct list_style {
  float item_height{24.0F};
  std::size_t overscan{2};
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
  float tab_text_dim{0.65F};          // the other tabs: this share of the alpha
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
  // The default is Rose Pine Dawn. `theme::rose_pine()` is the dark one.
  color background{rose_pine::dawn.base};  // what the window is cleared to
  color panel{rose_pine::dawn.surface};
  color border{rose_pine::dawn.highlight_med};
  color widget{rose_pine::dawn.overlay};
  color accent{rose_pine::dawn.iris};
  color handle{rose_pine::dawn.surface};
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
  float handle_width{12.0F};
  float scroll_step{48.0F};       // units for one notch of the wheel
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
  [[nodiscard]] static theme rose_pine() {
    theme t;
    auto const& p = rose_pine::main;
    t.background = p.base;
    t.panel = p.surface;
    t.border = p.highlight_med;
    t.widget = p.overlay;
    t.accent = p.iris;
    t.handle = p.text;
    t.text = p.text;
    t.shadow = shadow_style{};
    t.panel_blur = blur_style{.radius = 28.0F, .tint = {p.surface.r, p.surface.g, p.surface.b, 0.3F}};
    return t;
  }
};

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

struct window_options {
  std::string title{};  // OS title of a native window. Empty: the id.
  // Native: size of the OS window when it opens (zero: 900 x 650). Pane:
  // size of the pane (zero: the size of its content).
  vec2 size{};
  vec2 at{32.0F, 32.0F};  // pane: position when it first appears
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
  bool changed{false};   // text_edit: the value changed in this frame
  bool submitted{false}; // text_edit: Enter was pressed in the field

  // `if (ui.button("ok")) ...` is a click.
  [[nodiscard]] explicit operator bool() const noexcept { return clicked; }
};

class context {
public:
  ui::theme theme;

  class scope {
  public:
    scope(scope const&) = delete;
    scope& operator=(scope const&) = delete;
    scope& operator=(scope&&) = delete;
    scope(scope&& other) noexcept : _owner{std::exchange(other._owner, nullptr)} {}
    ~scope() {
      if (_owner != nullptr) {
        _owner->_close();
      }
    }

  private:
    friend class context;
    explicit scope(context& owner) noexcept : _owner{&owner} {}
    context* _owner;
  };

  // Input -----------------------------------------------------------------

  // Events are handled in order at the start of the next frame.
  void push(event const& value, double time) {
    _queue.push_back({time, value});
  }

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
    if (_delivered) {
      _results.clear();
      _edit_events.clear();
      _delivered = false;
      _run(true, declare);
    }
    _finish();
  }

  [[nodiscard]] draw_list const& draw_data() const noexcept { return _draw; }
  // True while an animation runs. The application must draw the next frame
  // at once. When false, it may wait for input.
  // A caret that blinks counts: only while a text field has the focus.
  [[nodiscard]] bool wants_redraw() const noexcept { return _moving || _text_retry; }
  // Seconds, from the time of the last frame, until the window must draw
  // again although nothing moves (the caret of a focused field toggles), or a
  // negative value when it can sleep until an event comes.
  [[nodiscard]] double redraw_after() const noexcept {
    return _blink_at < 0.0 ? -1.0 : std::max(0.0, _blink_at - _time);
  }
  // Where text fields copy to and paste from (Ctrl+C, Ctrl+X, Ctrl+V). Without
  // hooks the context keeps its own text, which only its fields share. A
  // hook that is empty (null) is skipped.
  void set_clipboard(std::function<std::string()> get, std::function<void(std::string_view)> set) {
    _clipboard_get = std::move(get);
    _clipboard_set = std::move(set);
  }
  // The fonts that text nodes use. Not owned; the library must outlive the
  // context, and is shared by the windows of a program (one atlas).
  void set_fonts(font_library* fonts) noexcept { _fonts = fonts; }
  [[nodiscard]] font_library* fonts() const noexcept { return _fonts; }
  // True if the pointer is over UI or a widget holds it.
  [[nodiscard]] bool wants_pointer() const noexcept {
    return _over_ui || _active != 0U;
  }
  [[nodiscard]] bool had_misuse() const noexcept { return _misuse; }
  // Nodes that were removed and are still fading out (for tools and tests).
  [[nodiscard]] std::size_t ghost_count() const noexcept { return _ghosts.size(); }
  // Two nodes with the same id in the last frame: siblings with the same name
  // share their state (hover, animation, scroll offset). Checked in builds
  // without NDEBUG, or with MM_UI_CHECK_IDS defined; always false otherwise.
  [[nodiscard]] bool had_duplicate_ids() const noexcept { return _duplicate_ids; }
  // The id of the node that is on top at a point of the window (an
  // interactive node, or a floating one that blocks the pointer), or 0. In the
  // stacking of the last frame.
  [[nodiscard]] id_type hit_test_at(vec2 point) const noexcept { return _hit_test(point).id; }

  // The rectangles where a node takes or blocks the pointer (as of the last
  // frame, cut to their clip). A layer surface sets its input region to them.
  void pointer_regions(std::vector<rect>& out) const {
    out.clear();
    for (auto const& hit : _hits) {
      if (auto const area = intersect(hit.area, hit.clip); area.w > 0.0F && area.h > 0.0F) {
        out.push_back(area);
      }
    }
  }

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
  [[nodiscard]] vec2 content_size() const noexcept {
    return _nodes.empty() ? vec2{} : _nodes[0].fit_size;
  }
  [[nodiscard]] float viewport_scale() const noexcept { return _scale; }
  [[nodiscard]] scale_factor viewport_scale_exact() const noexcept { return _scale_q; }
  [[nodiscard]] vec2 pointer() const noexcept { return _pointer; }
  [[nodiscard]] vec2 wheel() const noexcept { return _wheel; }
  // False in a dry run. Do not change application state then.
  [[nodiscard]] bool live() const noexcept { return _live; }

  // Declaration -------------------------------------------------------------

  [[nodiscard]] scope row(node_options const& options) {
    return _scope(options, axis::row);
  }
  [[nodiscard]] scope column(node_options const& options) {
    return _scope(options, axis::column);
  }
  [[nodiscard]] scope stack(node_options const& options) {
    return _scope(options, axis::stack);
  }
  // A node with columns and rows: give it `.grid = grid_style{...}`.
  [[nodiscard]] scope grid(node_options const& options) {
    return _scope(options, axis::stack);
  }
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
  [[nodiscard]] scope panel(node_options options) {
    _panel_defaults(options);
    return _scope(options, axis::column);
  }
  template <typename body>
  void panel(node_options options, body&& declare) {
    _panel_defaults(options);
    auto const inner = _scope(options, axis::column);
    declare();
  }

  // A region that shows part of its content and scrolls it up and down: the
  // wheel over it, or the bar at its right edge (it shows when the content is
  // bigger). Give it a size (`.height = px(...)` or grow()). The content is a
  // column that has the width of the region and the height of what is in it.
  // The offset is the data of the region (it is remembered by id): the wheel
  // moves it with a spring, and dragging the bar sets it at once.
  template <typename body>
  void scroll(std::string_view name, node_options options, body&& declare) {
    _scroll_region(name, std::move(options), nullptr, [&](std::size_t, std::size_t) { declare(); });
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
    _scroll_region(name, std::move(options), &rows, [&](std::size_t first, std::size_t last) {
      for (auto index = first; index < last; ++index) {
        auto const key = scoped_id(index);
        auto const frame = _scope({.width = grow(),
                                   .height = px(rows.height),
                                   .layout_motion = motion::none,
                                   .virtual_item = true},
                                  axis::column);
        row(index);
      }
    });
  }
  template <typename row_body>
  void list(std::string_view name, node_options options, std::size_t count, float item_height, row_body&& row) {
    list(name, std::move(options), count, list_style{.item_height = item_height}, std::forward<row_body>(row));
  }

  // A node without children.
  void box(node_options const& options) {
    auto const inner = _scope(options, axis::column);
  }

  // A window, declared like a widget. It exists as long as it is declared.
  //   ui.window("tools", {.at = {320, 24}}, [&] { ui.slider(...); });
  // Inside a window this is a pane: a panel with a bar to drag it, kept inside
  // the surface, its position remembered. With `placement::native` it is an
  // OS window of its own and the body gets that window's context.
  template <typename body>
  void window(std::string_view id, window_options const& options, body&& declare) {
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
          other.theme = theme;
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
            other.window_drag("bar");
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
    auto const* known = _target_rect(id);
    space.ready = known != nullptr;
    space.area = space.ready ? *known : rect{0.0F, 0.0F, _size.x, _size.y};
    auto const& look = _dock_look();
    space.tab_height = options.tab_height > 0.0F ? options.tab_height
                       : look.tab_height > 0.0F   ? look.tab_height
                                                  : theme.control_height;
    space.declared.clear();
    space.drop = {};
    space.drop_set = options.drop;
    space.outer_set = options.outer;
    space.maximize_set = options.maximize;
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
    if (_live && _foreign.pane != 0U && space.ready) {
      if (auto const home = _panes.find(_foreign.pane); home != _panes.end() && home->second.home == space.id) {
        _dock_hover(space);
      }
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
  [[nodiscard]] std::string save_dock(std::string_view space) const {
    auto const found = _docks.find(id_of(space));
    return found != _docks.end() ? dock::save(found->second.tree) : dock::save(dock::tree{});
  }
  bool load_dock(std::string_view space, std::string_view text) {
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
  // The tree of a space (null: no such space yet), for tools and tests. A
  // panel is the id of its window: `id_of("tools")`.
  [[nodiscard]] dock::tree* dock_tree(std::string_view space) {
    auto const found = _docks.find(id_of(space));
    return found != _docks.end() ? &found->second.tree : nullptr;
  }
  // Where the last frame put the groups of a space, and what the drag shows.
  [[nodiscard]] dock::layout_result const* dock_layout(std::string_view space) const {
    auto const found = _docks.find(id_of(space));
    return found != _docks.end() ? &found->second.layout : nullptr;
  }

  // Set by the host: opens, or draws, a native window of this id.
  using native_window_hook = std::function<void(
    std::string_view, window_options const&, std::function<void(context&)>)>;
  void set_native_window_hook(native_window_hook hook) { _native_window = std::move(hook); }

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
  [[nodiscard]] id_type take_card_drag() noexcept { return std::exchange(_card_drag, id_type{0}); }
  [[nodiscard]] bool owns_pane(id_type pane) const { return _panes.contains(pane); }
  void foreign_drag(id_type pane, vec2 point) noexcept {
    _foreign = {pane, point};
  }
  void foreign_drag_end() noexcept {
    if (_foreign.pane == 0U) {
      return;
    }
    if (auto const home = _panes.find(_foreign.pane); home != _panes.end()) {
      if (auto const space = _docks.find(home->second.home); space != _docks.end()) {
        space->second.pending = {};
        space->second.armed = {};
      }
    }
    _foreign = {};
  }
  [[nodiscard]] bool foreign_drop() {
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
        }
      }
    }
    foreign_drag_end();
    return docked;
  }

  // Asks the application to close the window of this context.
  void close_window() noexcept { _close_requested = true; }
  [[nodiscard]] bool close_requested() const noexcept { return _close_requested; }
  void clear_close_request() noexcept { _close_requested = false; }

  [[nodiscard]] id_type id_of(std::string_view name) const noexcept {
    return hash_id(name, _seed());
  }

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
  void push_id(std::string_view key) {
    _push_key(hash_id(key, hash_combine(_seed(), 0x6b657931U)));
  }
  void pop_id() {
    if (!_keys_open()) {
      _misuse = true;
      return;
    }
    _keys.pop_back();
  }

  class id_guard {
  public:
    id_guard(id_guard const&) = delete;
    id_guard& operator=(id_guard const&) = delete;
    id_guard& operator=(id_guard&&) = delete;
    id_guard(id_guard&& other) noexcept : _owner{std::exchange(other._owner, nullptr)} {}
    ~id_guard() {
      if (_owner != nullptr) {
        _owner->pop_id();
      }
    }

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
  [[nodiscard]] id_type next_id() const noexcept {
    if (_open.empty()) {
      return hash_combine(root_id, 0U);
    }
    return hash_combine(_seed(), _keys_open() ? _keys.back().unnamed : _info[_open.back()].unnamed);
  }

  // The solved rectangle (layout target, not the animated one) of a node.
  // Using it makes the context run a dry pass in the next frames.
  [[nodiscard]] rect rect_of(std::string_view name) {
    if (_live) {
      _layout_read = true;
    }
    auto const* state = _states.find(id_of(name));
    return state != nullptr && state->has_target ? state->target : rect{};
  }

  // The animated rectangle of a node, as drawn in the last frame.
  [[nodiscard]] rect presented_of(std::string_view name) const {
    return _presented(id_of(name));
  }
  // The same by id. Ids of nested nodes: hash_id(name, id of the parent).
  [[nodiscard]] rect presented_of(id_type id) const { return _presented(id); }

  // Widgets -------------------------------------------------------------------

  // The resize grip of a native window (the host declares it when the window
  // has `grip`). A host with compositor driven resize (ui_sdl.hpp) hands the
  // rectangle window_grip_rect() to the window system, which then resizes the
  // window when it is pressed. Otherwise, while it is held,
  // window_size_request() is the size the window should have, and the host
  // gives it to the window system.
  void window_grip(grip_style const& style = {}) {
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
         .fill = style.visible ? theme.border : color{0.0F, 0.0F, 0.0F, 0.0F},
         .radius = 4.0F,
         .interactive = true,
         .layout_motion = motion::none,
         .cursor = cursor_shape::resize_diagonal,
         .z = 1 << 20});
  }
  [[nodiscard]] std::optional<vec2> window_size_request() const noexcept { return _window_request; }

  // The grip as drawn, in logical window coordinates, or nothing when the
  // frame did not declare it.
  [[nodiscard]] std::optional<rect> window_grip_rect() const {
    return _grip_declared ? std::optional{presented_of("window_grip")} : std::nullopt;
  }

  // Marks the node `name` (declared before this call, in the same scope) as
  // the place where the window system moves the window: a host with
  // compositor driven move gives window_drag_rect() to it, and a press
  // there never arrives as an event.
  void window_drag(std::string_view name) {
    _drag_id = id_of(name);
    _drag_declared = true;
  }
  [[nodiscard]] std::optional<rect> window_drag_rect() const {
    return _drag_declared ? std::optional{_presented(_drag_id)} : std::nullopt;
  }

  // A line (or lines) of text.
  void label(std::string_view content, node_options options = {}) {
    options.text = options.text.value_or(text_style{.content = content, .align = alignment::start});
    options.text->content = content;
    box(options);
  }

  interaction button(std::string_view name, node_options options = {}) {
    _focusable_control(options, name);
    _control_defaults(options, theme.button_width, theme.control_height);
    auto const id = id_of(name);
    auto const result = _interaction(id);
    box(options);
    return result;
  }

  // Returns true in the frame where the value changes.
  bool checkbox(std::string_view name, bool& value, node_options options = {}) {
    _focusable_control(options, name);
    _control_defaults(options, theme.control_height, theme.control_height);
    options.padding = theme.control_height * 0.25F;
    auto const result = _interaction(id_of(name));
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
         .fill = theme.accent,
         .radius = std::max(0.0F, theme.radius - 2.0F),
         .visible = value,
         .layout_motion = motion::pinned});
    return changed;
  }

  // A divider that changes a size by dragging: between two things in a row
  // (`axis::row`: a bar, `size` is the width of the one on the left) or in a
  // column (`axis::column`: a bar, `size` is the height of the one above).
  // The size is yours: give it to the first thing, and the rest follows.
  // Returns true in the frame where the size changes.
  bool splitter(std::string_view name, float& size, axis direction, float low, float high,
                node_options options = {}) {
    auto const id = id_of(name);
    auto const result = _interaction(id);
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
      options.fill = theme.border;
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
    box(options);
    return changed;
  }

  // Returns true in the frame where the value changes.
  bool slider(std::string_view name, float& value, float low, float high,
              node_options options = {}) {
    _focusable_control(options, name);
    options.uses_keys = key_use::horizontal | key_use::page;
    // At least the normal width, and it fills what its parent gives it: in a
    // pane that is resized it grows, and in a parent that sizes to its
    // content it keeps the normal width.
    if (options.width.kind == size_kind::fit && !(options.content.x > 0.0F)) {
      options.width = grow(1.0F, theme.slider_width);
    }
    _control_defaults(options, theme.slider_width, theme.control_height);
    options.padding = 0.0F;
    auto const id = id_of(name);
    auto const result = _interaction(id);
    auto changed = false;
    if (_live && result.held && high > low) {
      auto const track = _presented(id);
      auto const travel = track.w - theme.handle_width;
      if (travel > 0.0F) {
        auto const t = std::clamp(
          (_pointer.x - track.x - theme.handle_width * 0.5F) / travel, 0.0F, 1.0F);
        changed = _deliver(value, low + t * (high - low));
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
    auto const t = high > low ? std::clamp((value - low) / (high - low), 0.0F, 1.0F)
                              : 0.0F;
    auto const radius = std::max(0.0F, theme.radius - 2.0F);
    auto const track = _scope(options, axis::row);
    box({.id = "fill",
         .width = grow(t),
         .height = grow(),
         .fill = theme.accent,
         .radius = radius,
         .layout_motion = motion::pinned,
         .overhang = theme.handle_width * 0.5F});
    box({.id = "handle",
         .width = px(theme.handle_width),
         .height = grow(),
         .fill = theme.handle,
         .radius = radius,
         .layout_motion = motion::pinned});
    box({.id = "rest",
         .width = grow(1.0F - t),
         .height = grow(),
         .layout_motion = motion::pinned});
    return changed;
  }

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
  bool text_field(std::string_view name, std::string& value, node_options options = {}) {
    return text_edit(name, value, std::move(options)).changed;
  }

  // The selection of a text field, in bytes of its value: `caret` is where
  // typing goes, `anchor` the other end (the same: nothing is selected). Read
  // it after the field was declared; `select_text` sets it (clamped to the
  // value at the next frame).
  struct text_selection {
    std::size_t anchor{0};
    std::size_t caret{0};
  };
  [[nodiscard]] text_selection text_selection_of(std::string_view name) const {
    auto const found = _texts.find(id_of(name));
    return found == _texts.end() ? text_selection{} : text_selection{found->second.anchor, found->second.caret};
  }
  void select_text(std::string_view name, std::size_t anchor, std::size_t caret) {
    auto& state = _texts[id_of(name)];
    state.anchor = anchor;
    state.caret = caret;
    state.last = _edit_kind::none;
    state.activity = _time;
  }

  // The same with the whole result: `changed`, `submitted` (Enter), `focused`.
  interaction text_edit(std::string_view name, std::string& value, node_options options = {}) {
    _focusable_control(options, name);
    options.cursor = cursor_shape::text;
    // With text in it the arrows are the field's. An empty field has nothing
    // to move in, so they move the focus.
    options.uses_keys = value.empty() ? key_use::none : key_use::arrows;
    _control_defaults(options, theme.slider_width, theme.control_height);
    if (!(options.padding.horizontal() > 0.0F) && !(options.padding.vertical() > 0.0F)) {
      options.padding = edges{8.0F, 0.0F};
    }
    if (!options.fill_active) {
      options.fill_active = options.fill;  // a press does not flash the field
    }
    auto const size = options.text && options.text->size > 0.0F ? options.text->size : theme.font_size;
    auto const tint = options.text && options.text->tint ? *options.text->tint : theme.text;
    auto const hint = options.placeholder;
    auto const padding = options.padding;
    options.text.reset();
    options.placeholder.reset();

    auto const id = id_of(name);
    auto result = _interaction(id);
    auto& state = _texts[id];
    auto const* known = _states.find(id);
    auto const width = options.width.kind == size_kind::px ? options.width.value
                       : known != nullptr && known->has_target ? known->target.w : 0.0F;
    auto const height = options.height.kind == size_kind::px ? options.height.value
                        : known != nullptr && known->has_target ? known->target.h : theme.control_height;
    auto const inner_w = std::max(0.0F, width - padding.horizontal());
    auto const inner_h = std::max(0.0F, height - padding.vertical());
    auto const origin_x = (known != nullptr ? known->presented.x : 0.0F) + padding.left;

    state.caret = utf8::align_cluster_down(value, state.caret);
    state.anchor = utf8::align_cluster_down(value, state.anchor);
    auto const lay_out = [&] { return _fonts != nullptr ? _fonts->layout(value, size) : text_layout{}; };
    auto layout = lay_out();
    auto changed = false;
    auto submitted = false;
    if (_live) {
      if (result.focused != state.focused) {
        state.focused = result.focused;
        if (result.focused) {
          _text_touch(state);
        }
      }
      auto const at = [&](float x) {
        return utf8::align_cluster_down(value, offset_at(layout, value, x - origin_x + state.scroll));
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
        } else {
          auto const word = utf8::word_range(value, state.caret);
          state.anchor = word.begin;
          state.caret = word.end;
        }
        _text_touch(state);
      }
      for (auto const& entry : _edit_events) {
        if (entry.target != id) {
          continue;
        }
        if (entry.is_text) {
          if (_text_insertable(entry.codepoint)) {
            auto text = std::string{};
            utf8::append(text, entry.codepoint);
            changed = _text_replace(state, value, std::min(state.caret, state.anchor),
                                    std::max(state.caret, state.anchor), text, _edit_kind::typed) || changed;
          }
        } else {
          _text_key(state, value, entry, changed, submitted);
        }
      }
      if (changed) {
        layout = lay_out();
      }
    }
    auto const caret_at = caret_x(layout, state.caret);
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
    auto const outer = _scope(options, axis::stack);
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
      auto const low = caret_x(layout, std::min(state.caret, state.anchor));
      auto const high = caret_x(layout, std::max(state.caret, state.anchor));
      auto o = part("selection", {low - state.scroll, text_y}, 0);
      o.width = px(std::max(0.0F, high - low));
      o.height = px(line);
      o.fill = with_alpha_scaled(theme.accent, 0.45F);
      box(o);
    }
    if (!value.empty()) {
      auto o = part("text", {-state.scroll, text_y}, 1);
      o.text = text_style{.content = value, .size = size, .tint = tint, .align = alignment::start};
      box(o);
    } else if (hint && !hint->content.empty()) {
      auto o = part("placeholder", {0.0F, text_y}, 1);
      o.text = text_style{.content = hint->content, .size = size,
                          .tint = hint->tint ? hint->tint : std::optional<color>{with_alpha_scaled(tint, 0.4F)},
                          .align = alignment::start};
      box(o);
    }
    if (focused && _window_focused) {
      auto const blinks = theme.motion_scale > 0.0F;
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
    return result;
  }

private:
  struct _text_draw {
    std::shared_ptr<text_layout const> layout;
    float size{0.0F};
    color tint;
    alignment align{alignment::center};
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
    [[nodiscard]] _node_state* find(id_type id) noexcept {
      auto i = _slot_of(id);
      while (_slots[i].id != 0U) {
        if (_slots[i].id == id) {
          return &_states[_slots[i].index];
        }
        i = (i + 1U) & _mask();
      }
      return nullptr;
    }
    [[nodiscard]] _node_state const* find(id_type id) const noexcept {
      return const_cast<_state_table*>(this)->find(id);
    }

    // Same, with the pool index this node had in the last frame. The ids of a
    // list of nodes hash to places far apart, but the states of the same nodes
    // lie in one run: a hint that still names this id costs no hash probe.
    // A wrong hint (the list changed, collect() moved the states) is replaced.
    _node_state& obtain(id_type id, std::uint32_t& hint) {
      if (hint < _states.size() && _states[hint].id == id) {
        return _states[hint];
      }
      auto& state = obtain(id);
      hint = static_cast<std::uint32_t>(&state - _states.data());
      return state;
    }

    // The reference is valid until the next obtain() or collect().
    _node_state& obtain(id_type id) {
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

    // Drops the states that were last used before frame `oldest`.
    void collect(std::uint64_t oldest) {
      std::erase_if(_states, [oldest](_node_state const& s) { return s.seen < oldest; });
      _rebuild(_slots.size());
    }

  private:
    struct slot {
      id_type id{0};
      std::uint32_t index{0};
    };
    [[nodiscard]] std::size_t _mask() const noexcept { return _slots.size() - 1U; }
    [[nodiscard]] std::size_t _slot_of(id_type id) const noexcept {
      return (id ^ (id >> 29U)) & _mask();
    }
    [[nodiscard]] std::size_t _free_slot(id_type id) const noexcept {
      auto i = _slot_of(id);
      while (_slots[i].id != 0U) {
        i = (i + 1U) & _mask();
      }
      return i;
    }
    // `capacity` is a power of two.
    void _rebuild(std::size_t capacity) {
      _slots.assign(capacity, slot{});
      for (std::size_t k = 0; k < _states.size(); ++k) {
        _slots[_free_slot(_states[k].id)] = {_states[k].id, static_cast<std::uint32_t>(k)};
      }
    }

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
  template <typename declare_body>
  void _scroll_region(std::string_view name, node_options options, _list_rows const* rows, declare_body&& declare) {
    auto const id = id_of(name);
    auto& state = _scrolls[id];
    auto const* region = _target_rect(id);
    auto const* content = _target_rect(hash_id("content", id));
    auto const view = region != nullptr ? region->h : 0.0F;
    auto const total = rows != nullptr ? static_cast<float>(static_cast<double>(rows->count) * static_cast<double>(rows->height))
                                       : (content != nullptr ? content->h : 0.0F);
    state.max = std::max(0.0F, total - view);
    state.view = view;
    if (_live && _focus != state.seen_focus) {
      // The focus moved: if it is on something in this region, scroll just
      // as far as needed to show it.
      state.seen_focus = _focus;
      auto const* node = _focus != 0U ? _target_rect(_focus) : nullptr;
      if (node != nullptr && region != nullptr && content != nullptr) {
        auto const& n = *node;
        auto const& c = *content;
        auto const& r = *region;
        auto const inside = n.x >= r.x - 1.0F && n.right() <= r.right() + 1.0F && n.y >= c.y - 1.0F &&
                            n.bottom() <= c.bottom() + 1.0F;
        if (inside) {
          auto const top = n.y - c.y + state.origin;
          auto const bottom = top + n.h;
          if (top < state.target) {
            state.target = top;
          } else if (bottom > state.target + view) {
            state.target = bottom - view;
          }
        }
      }
    }
    state.target = std::clamp(state.target, 0.0F, state.max);
    // The handle of the bar: as high as the share of the content that shows.
    auto const handle = state.max > 0.0F ? std::clamp(view * view / std::max(total, 1.0F), 24.0F, view) : 0.0F;
    auto const bar = _interaction(hash_id("bar", id));
    if (_live) {
      if (bar.pressed) {
        state.grab = state.target;
      }
      if (bar.held && state.max > 0.0F) {
        // Dragging the handle by its own length moves the content by its own.
        state.target = std::clamp(state.grab + bar.drag.y * state.max / std::max(1.0F, view - handle), 0.0F, state.max);
        state.value.snap(state.target);
      }
    }
    if (state.stepped != _frame) {
      state.stepped = _frame;  // the passes of one frame step the spring once
      state.value.target = state.target;
      auto const channel = _make_channel(theme.response.scroll, theme.response.scroll_character);
      if (_step(state.value, channel, 0.05F / _scale, _snap)) {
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
                                  .width = grow(),
                                  .height = fit(),
                                  .floating = true,
                                  .offset = {0.0F, static_cast<float>(origin - static_cast<double>(state.value.value))},
                                  .layout_motion = motion::none,
                                  .keep_inside = false},
                                 axis::column);
      declare(first, last);
    }
    if (state.max > 0.0F && view > 0.0F) {
      auto const along = state.max > 0.0F ? std::clamp(state.value.value / state.max, 0.0F, 1.0F) : 0.0F;
      // The offset in x is more than there is: the node is kept inside, at the right edge.
      box({.id = "bar",
           .width = px(theme.scrollbar_width),
           .height = px(handle),
           .floating = true,
           .offset = {1.0e6F, (view - handle) * along},
           .fill = theme.border,
           .radius = theme.scrollbar_width * 0.5F,
           .interactive = true,
           .layout_motion = motion::none});
    }
  }

  // The layout rectangle of the last frame (null: the node has none yet).
  [[nodiscard]] rect const* _target_rect(id_type id) const {
    auto const* state = _states.find(id);
    return state != nullptr && state->has_target ? &state->target : nullptr;
  }

  struct _scroll_state {
    float target{0.0F};  // where the content should be: the value
    float max{0.0F};     // the most it can be: content - view, from the last frame
    float grab{0.0F};    // the target when the bar was pressed
    float view{0.0F};    // the height that shows, from the last frame
    float origin{0.0F};  // list: the offset of the first declared row in the content
    id_type seen_focus{0};  // the focus that was last scrolled into view
    spring value;        // where it is shown
    std::uint64_t stepped{~std::uint64_t{0}};
  };

  // Moves the target of a region by `amount`. False: it cannot move that way.
  [[nodiscard]] static bool _scroll_by(_scroll_state& state, float amount) noexcept {
    auto const next = std::clamp(state.target + amount, 0.0F, state.max);
    if (!(next < state.target || next > state.target)) {
      return false;
    }
    state.target = next;
    return true;
  }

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
  enum class _result_kind : std::uint8_t { pressed, released, clicked, step, page };

  struct _result {
    id_type id{0};
    _result_kind kind{_result_kind::pressed};
    int clicks{0};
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

    void end_reorder() noexcept {
      reorder_panel = 0U;
      reorder_on = false;
    }
    [[nodiscard]] bool has(dock::panel_id panel) const noexcept {
      return std::any_of(declared.begin(), declared.end(),
                         [panel](_dock_panel_info const& info) { return info.panel == panel; });
    }
  };

  struct _pane_state {
    vec2 position{};
    vec2 grab{};
    vec2 size{};       // set by resizing; zero: the size of the options or content
    vec2 grab_size{};
    int z{0};          // stacking among the floating nodes of the parent
    bool placed{false};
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

  // The size now: the set size, else the size of the options, else the size
  // of the last frame.
  [[nodiscard]] vec2 _pane_size(_pane_state const& pane, window_options const& options, id_type id) const {
    auto const* known = _target_rect(id);
    auto const last = known != nullptr ? vec2{known->w, known->h} : vec2{};
    return {pane.size.x > 0.0F ? pane.size.x : (options.size.x > 0.0F ? options.size.x : last.x),
            pane.size.y > 0.0F ? pane.size.y : (options.size.y > 0.0F ? options.size.y : last.y)};
  }

  // A floating panel with a grip bar. Dragging the bar moves it at once.
  template <typename body>
  void _pane(std::string_view id, window_options const& options, body&& declare,
             bool tearable, _dock_space* dock) {
    auto const pane_id = id_of(id);
    auto& pane = _panes[pane_id];
    if (!pane.placed) {
      pane.position = options.at;
      pane.placed = true;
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
      auto const h = pane.size.y > 0.0F ? pane.size.y : current.y;
      pane.position.x = std::clamp(pane.position.x, 0.0F, std::max(0.0F, _size.x - w));
      pane.position.y = std::clamp(pane.position.y, 0.0F, std::max(0.0F, _size.y - h));
    }
    // The size the user set, else the size of the options, else the content.
    auto const wanted = vec2{pane.size.x > 0.0F ? pane.size.x : options.size.x,
                             pane.size.y > 0.0F ? pane.size.y : options.size.y};
    node_options outer{.id = id,
                       .width = wanted.x > 0.0F ? px(wanted.x) : fit(),
                       .height = wanted.y > 0.0F ? px(wanted.y) : fit(),
                       .clip = wanted.x > 0.0F || wanted.y > 0.0F,  // content does not leave a set size
                       .floating = true,
                       .offset = pane.position,
                       .layout_motion = motion::none,
                       .shadow = theme.shadow,
                       .z = pane.z,
                       .raise_on_press = true};
    _panel_defaults(outer);
    auto const frame = _scope(outer, axis::column);
    box({.id = "bar",
         .width = grow(),
         .height = px(14.0F),
         .fill = theme.border,
         .radius = 5.0F,
         .interactive = true,
         .layout_motion = motion::none,
         .cursor = cursor_shape::move,
         .keeps_focus = true});
    declare();
    if (resizable && current.x > 0.0F && current.y > 0.0F) {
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
      grip_node.fill = theme.border;
      grip_node.radius = 4.0F;
      box(grip_node);
    }
  }

  // Where the floating children of the open node start (its inner corner), as
  // the last frame placed it.
  [[nodiscard]] vec2 _dock_origin(_dock_space const& space) const {
    auto const open = _open.back();
    auto const* target = open > 0U ? _target_rect(_info[open].id) : nullptr;
    if (target == nullptr) {
      return {space.area.x, space.area.y};
    }
    auto const& padding = _nodes[open].spec.padding;
    return {target->x + padding.left, target->y + padding.top};
  }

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
                                 .padding = theme.padding,
                                 .gap = theme.spacing,
                                 .clip = true,
                                 .floating = true,
                                 .offset = {body_area.x - origin.x, body_area.y - origin.y},
                                 .keep_inside = false},
                                axis::column);
      _call(declare, *this);
      return;
    }
  }

  [[nodiscard]] dock_theme const& _dock_look() const {
    static dock_theme const defaults{};
    return theme.dock ? *theme.dock : defaults;
  }

  // The pointer for the drop targets: the pointer of the window, or where a
  // card of another window is (`foreign_drag`).
  [[nodiscard]] vec2 _dock_point() const noexcept { return _foreign.pane != 0U ? _foreign.point : _pointer; }

  // The target at the pointer. `held` gives the hysteresis.
  [[nodiscard]] dock::drop_target _dock_find(_dock_space const& space, dock::drop_target const& held) const {
    if (!space.drop_set) {
      return dock::find_drop(space.layout, space.area, _dock_point());
    }
    return dock::find_drop(space.layout, space.area, _dock_point(), *space.drop_set, space.tab_height, held,
                           space.outer_set ? &*space.outer_set : nullptr);
  }

  // A held pane is over the space: the target under it, and what has been
  // there for the dwell is `drop` (the preview, and what a release takes).
  void _dock_hover(_dock_space& space) {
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

  // One group fills the space while it is maximized (the others fade out as
  // ghosts); the mark is dropped when its group is gone.
  void _dock_maximize(_dock_space& space) {
    space.group_count = space.layout.groups.size();
    if (space.maximized == 0U) {
      return;
    }
    auto const found = std::find_if(space.layout.groups.begin(), space.layout.groups.end(),
                                    [&space](dock::group_box const& g) { return g.node == space.maximized; });
    if (found == space.layout.groups.end()) {
      space.maximized = 0U;
      return;
    }
    auto only = *found;
    only.area = space.area;
    space.layout.groups.assign(1U, std::move(only));
    space.layout.dividers.clear();
  }

  void _dock_toggle_maximize(_dock_space& space, std::uint32_t node) {
    if (space.maximized == node) {
      space.maximized = 0U;
    } else if (space.maximized != 0U || space.group_count >= 2U) {
      space.maximized = node;
    }
    _delivered = true;
  }

  // The backgrounds of the groups, under the panels.
  void _dock_groups(_dock_space const& space) {
    auto const& look = _dock_look();
    auto const origin = vec2{space.area.x, space.area.y};
    for (auto const& group : space.layout.groups) {
      auto const key = scoped_id(group.node);
      box({.id = "group",
           .width = px(group.area.w),
           .height = px(group.area.h),
           .floating = true,
           .offset = {group.area.x - origin.x, group.area.y - origin.y},
           .fill = look.group_fill.value_or(with_alpha_scaled(theme.panel, theme.panel_opacity)),
           .border = border_style{theme.border, theme.border_width},
           .radius = look.group_radius.value_or(theme.panel_radius),
           .keep_inside = false,
           .passes_pointer = true});
    }
  }

  // Distance from a point to a rectangle (zero inside).
  [[nodiscard]] static float _distance_to(rect r, vec2 p) noexcept {
    auto const dx = std::max({r.x - p.x, 0.0F, p.x - (r.x + r.w)});
    auto const dy = std::max({r.y - p.y, 0.0F, p.y - (r.y + r.h)});
    return std::sqrt(dx * dx + dy * dy);
  }

  // The tab bars. A tab selects on press. Dragged along its bar it moves in
  // the tab order (a marker shows the slot, the tabs shift with their springs;
  // released, it stays there); dragged away from the bar, the panel becomes a
  // pane that the pointer keeps holding. The line under the active tab moves
  // to the tab that is chosen, with a spring. A double click maximizes.
  void _dock_tabs(_dock_space& space) {
    auto const& look = _dock_look();
    auto const accent = look.accent.value_or(theme.accent);
    auto const origin = vec2{space.area.x, space.area.y};
    auto const height = space.tab_height;
    for (auto const& group : space.layout.groups) {
      auto const key = scoped_id(group.node);
      auto const bar_id = id_of("tabs");
      auto const* bar_target = _target_rect(bar_id);
      auto const bar_x = bar_target != nullptr ? bar_target->x : 0.0F;
      auto const bar_rect = rect{group.area.x, group.area.y, group.area.w, height};
      id_type active_tab = 0;
      auto const bar = _scope({.id = "tabs",
                               .width = px(group.area.w),
                               .height = px(height),
                               .align_items = alignment::center,
                               .clip = true,
                               .floating = true,
                               .offset = {group.area.x - origin.x, group.area.y - origin.y},
                               .keep_inside = false},
                              axis::row);
      // Where a tab would go: before the first tab whose middle is right of the pointer.
      auto const held_here = space.reorder_on && std::find(group.panels.begin(), group.panels.end(),
                                                            space.reorder_panel) != group.panels.end();
      auto held_from = std::size_t{0};
      auto marker = group.panels.size() + 1U;  // no marker
      if (held_here) {
        auto slot = group.panels.size();
        for (auto index = std::size_t{0}; index < group.panels.size(); ++index) {
          auto const item_key = scoped_id(group.panels[index]);
          auto const* cell = _target_rect(id_of("cell"));
          if (group.panels[index] == space.reorder_panel) {
            held_from = index;
          }
          if (slot == group.panels.size() && cell != nullptr && _pointer.x < cell->x + cell->w * 0.5F) {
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
        if (info == nullptr) {
          continue;
        }
        auto const chosen = index == group.active;
        auto const item_key = scoped_id(panel);
        auto const cell_id = id_of("cell");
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
          }
          if (close.clicked) {
            *info->open = false;
          }
          if (tab.clicked && tab.clicks >= 2 && space.maximize_set && space.maximize_set->double_click) {
            _dock_toggle_maximize(space, group.node);
          }
          if (tab.held && space.reorder_panel == panel) {
            if (_distance_to(bar_rect, _pointer) > look.pull_out_distance) {
              space.end_reorder();
              _dock_pull_out(space, panel);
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
        auto text_color = look.tab_text.value_or(theme.text);
        if (!chosen) {
          text_color = with_alpha_scaled(text_color, look.tab_text_dim);
        }
        if (reordering) {
          text_color = with_alpha_scaled(text_color, 0.5F);
        }
        auto const hot = look.tab_hot.value_or(theme.widget);
        box({.id = "tab",
             .height = px(std::max(0.0F, height - look.tab_inset)),
             .padding = edges{look.tab_padding, 0.0F},
             .fill = look.tab_fill.value_or(color{0.0F, 0.0F, 0.0F, 0.0F}),
             .fill_hot = hot,
             .fill_active = hot,
             .radius = look.tab_radius.value_or(theme.radius),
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
               .text = text_style{.content = "x", .size = theme.font_size * 0.85F, .tint = text_color}});
        }
      }
      gap("gap_end", marker == group.panels.size());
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
           .passes_pointer = true});
      if (space.maximize_set && space.maximize_set->button) {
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
             .fill_hot = look.tab_hot.value_or(theme.widget),
             .fill_active = look.tab_hot.value_or(theme.widget),
             .border = border_style{with_alpha_scaled(look.tab_text.value_or(theme.text), 0.7F), 1.5F},
             .radius = 2.0F,
             .interactive = true,
             .keep_inside = false});
      }
    }
  }

  [[nodiscard]] static _dock_panel_info const* _dock_info(_dock_space const& space, dock::panel_id panel) noexcept {
    for (auto const& info : space.declared) {
      if (info.panel == panel) {
        return &info;
      }
    }
    return nullptr;
  }

  // The panel of a tab that is dragged out becomes a pane under the pointer,
  // and the pane bar takes over the press that the tab holds.
  void _dock_pull_out(_dock_space& space, dock::panel_id panel) {
    if (!space.tree.remove(panel)) {
      return;
    }
    auto& pane = _panes[panel];
    pane.placed = true;
    pane.size = {};
    // The pane bar is inside the padding of the pane, 14 high: put it under the pointer.
    pane.position = {_pointer.x - space.area.x - theme.padding - 20.0F,
                     _pointer.y - space.area.y - theme.padding - 7.0F};
    pane.grab = pane.position;
    _active = hash_id("bar", panel);
    _press_position = _pointer;
    space.cancelled = false;
    _delivered = true;
  }

  // The dividers between the groups. They are splitters on the ratio.
  void _dock_dividers(_dock_space& space) {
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
      options.offset = {divider.area.x - origin.x, divider.area.y - origin.y};
      if (splitter("divider", first, row ? axis::row : axis::column, divider.low, divider.high, options)) {
        space.tree.set_first_size(divider.split, first, divider.available);
      }
    }
  }

  // Where a pane would dock. It is always declared; it is shown while a pane
  // has stayed over a target for the dwell, and moves from target to target
  // with the springs of the layout. While it waits it is already where the
  // target is (hidden), so it fades in place instead of sliding in.
  void _dock_preview(_dock_space& space) {
    auto const& look = _dock_look();
    auto const accent = look.accent.value_or(theme.accent);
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
         .radius = look.tab_radius.value_or(theme.radius),
         .visible = on,
         .layout_character = look.preview_character,
         .keep_inside = false,
         .z = 1 << 20,
         .passes_pointer = true});
  }

  void _panel_defaults(node_options& o) const {
    if (!(o.padding.horizontal() > 0.0F) && !(o.padding.vertical() > 0.0F)) {
      o.padding = theme.padding;
    }
    if (!(o.gap > 0.0F)) {
      o.gap = theme.spacing;
    }
    if (!(o.fill.a > 0.0F)) {
      o.fill = with_alpha_scaled(theme.panel, theme.panel_opacity);
    }
    if (!o.border) {
      o.border = border_style{theme.border, theme.border_width};
    }
    if (!o.blur) {
      o.blur = theme.panel_blur;
    }
    if (!(o.radius > 0.0F)) {
      o.radius = theme.panel_radius;
    }
  }

  void _control_defaults(node_options& o, float width, float height) const {
    if (o.width.kind == size_kind::fit && !(o.content.x > 0.0F)) {
      o.width = px(width);
    }
    if (o.height.kind == size_kind::fit && !(o.content.y > 0.0F)) {
      o.height = px(height);
    }
    if (!(o.fill.a > 0.0F)) {
      o.fill = theme.widget;
    }
    if (!o.border) {
      o.border = border_style{theme.border, theme.border_width};
    }
    if (!(o.radius > 0.0F)) {
      o.radius = theme.radius;
    }
  }

  // Frame steps -----------------------------------------------------------------

  void _begin(double time, vec2 size, scale_factor scale) {
    auto const first = !_started;
    _dt = first ? 0.0F : std::clamp(static_cast<float>(time - _time), 0.0F, 0.1F);
    _snap = first || !detail::same_bits(size.x, _size.x) ||
            !detail::same_bits(size.y, _size.y) ||
            scale.numerator != _scale_q.numerator ||
            scale.denominator != _scale_q.denominator ||
            (_dry_next && !_dry_ran);  // layout reads start: no stale animation
    _first_pass = first;
    _text_retry = false;
    _escape_seen = false;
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

  template <typename callable>
  void _run(bool live, callable& declare) {
    _live = live;
    _nodes.clear();
    _info.clear();
    _virtual_nodes = 0;
    _open.clear();
    _keys.clear();
    _aux.clear();
    _limiters.clear();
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
  [[nodiscard]] color _lift(color c, float amount) const noexcept {
    return {lerp(c.r, theme.text.r, amount), lerp(c.g, theme.text.g, amount),
            lerp(c.b, theme.text.b, amount), c.a};
  }

  // The layout inside the anchor `a`, solved again in the animated size of the
  // anchor. The nodes of its subtree are in a copy with their links moved to
  // start at 0, and the results are relative to the anchor.
  void _solve_anchor(std::size_t a) {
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

  // exp() and the division are done once per frame for each kind of motion.
  struct _channel {
    spring_coeffs k{};
    bool instant{false};
  };

  [[nodiscard]] _channel _make_channel(float response,
                                       character c = character::settle) const noexcept {
    auto const effective = response * theme.motion_scale;
    if (!(effective > 0.0F) || !(_dt > 0.0F)) {
      return {{}, !(effective > 0.0F)};
    }
    return {spring::make_coeffs(_dt, effective, c), false};
  }

  // Returns true if the spring still moves.
  [[nodiscard]] bool _step(spring& s, _channel const& channel, float epsilon,
                           bool snap) const noexcept {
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

  [[nodiscard]] bool _declared_now(id_type id) const {
    auto const* state = _states.find(id);
    return state != nullptr && state->seen == _frame;
  }

  // How far a shadow reaches past its node (spread and offset, and one pixel).
  [[nodiscard]] static float _shadow_reach(shadow_style const& shadow) noexcept {
    return shadow.blur * 1.2F + std::max(std::abs(shadow.offset.x), std::abs(shadow.offset.y)) + 1.0F;
  }

  void _size_state_hints() {
    if (_state_hints.size() < _nodes.size()) {
      _state_hints.resize(_nodes.size(), ~std::uint32_t{0});
    }
  }

  void _finish() {
    _size_state_hints();
    _moving = _scroll_moving;
    _scroll_moving = false;
    _blink_at = _blink_next;
    _blink_next = -1.0;
    _dry_next = _layout_read;
    _draw.clear();
    _hits.clear();
    auto const rect_epsilon = 0.05F / _scale;
    constexpr auto small_epsilon = 0.003F;
    auto const& response = theme.response;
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
        s.appear.snap((_first_pass && !theme.fade_first_frame) || (in_row && !fade_in) ? 1.0F : 0.0F);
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
      _emit_items[i] = {area, with_alpha_scaled(fill, visibility),
                        with_alpha_scaled(o.border_color, visibility), visibility};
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
        if (_ghosts.size() >= 256U || !(theme.motion_scale > 0.0F) ||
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
    _emit_stack.clear();
    _emit_stack.push_back({0, false, false});
    while (!_emit_stack.empty()) {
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
      if (i != 0U && theme.cull) {
        auto const& a = _emit_items[i].area;
        auto const& so = _info[i].style;
        auto const seen = intersect(_draw.clip(), window_area);
        // The reach of the node: shadow (spread and offset), the focus ring
        // and the anti-aliasing margin.
        auto reach = std::max(3.0F, so.overhang + 1.0F);
        if (so.shadow) {
          reach = std::max(reach, _shadow_reach(*so.shadow));
        }
        if (so.border > 0.0F) {
          reach = std::max(reach, so.border + 1.0F);
        }
        own_out = intersect(inset(a, -reach), seen).empty();
        subtree_out = so.clip && intersect(a, seen).empty();
      }
      if (i != 0U && !own_out) {
        auto const& item = _emit_items[i];
        auto const& o = _info[i].style;
        auto const shown = item.visibility > 0.002F;
        if (shown && o.shadow) {
          _draw.add_shadow(item.area, o.shadow->offset, o.shadow->blur,
                           with_alpha_scaled(o.shadow->tint, item.visibility), o.radius);
        }
        if (shown && o.blur) {
          auto faded = *o.blur;
          faded.strength *= item.visibility;
          faded.tint = with_alpha_scaled(faded.tint, item.visibility);
          if (_draw.add_blur(item.area, o.radius, faded)) {
            _emit_stack.push_back({step.index, true, true});
          }
        }
        auto const shape = item.fill.a > 0.0F || (o.border > 0.0F && item.border.a > 0.0F);
        if (shown && shape) {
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
        if (_focus_visible && _window_focused && o.focusable && _info[i].id == _focus && shown) {
          // The ring of the focus: an outline outside the node.
          _draw.add_shape(inset(item.area, -2.0F), {0.0F, 0.0F, 0.0F, 0.0F},
                          with_alpha_scaled(theme.accent, item.visibility), 2.0F, o.radius + 2.0F);
        }
        // A node outside the window or its clip cannot be hit (with culling on
        // or off: the pointer outside the window holds nothing).
        if (o.visible && (o.interactive || o.blocker) &&
            !intersect(item.area, intersect(_draw.clip(), window_area)).empty()) {
          _hits.push_back({_info[i].id, item.area, _draw.clip(), o.interactive, o.raisable, o.focusable,
                           o.scrollable, o.keeps_focus});
        }
      }
      if (subtree_out) {
        continue;
      }
      if (i != 0U && _info[i].style.clip) {
        _draw.push_clip(_emit_items[i].area);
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
      for (auto k = _emit_kids.size(); k-- > 0;) {
        _emit_stack.push_back({_emit_kids[k], false, false});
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
      if (theme.cull) {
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
    if (_frame % 64U == 0U && _frame > 128U) {
      _states.collect(_frame - 128U);
      std::erase_if(_text_caches, [this](auto const& entry) { return entry.second.seen < _frame - 128U; });
    }
  }

  // Tree ---------------------------------------------------------------------------

  void _emit_text(_text_draw const& text, rect area, float visibility) {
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
    auto const tint = with_alpha_scaled(text.tint, visibility);
    auto const width = static_cast<float>(atlas.width());
    auto const height = static_cast<float>(atlas.height());
    _draw.push_clip(area);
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
    _text_retry = _text_retry || atlas.full();
  }

  // Keys that were not popped in the node that closes (rare, out of line:
  // _close is inlined into every scope guard).
  [[gnu::noinline]] void _drop_keys() {
    while (!_keys.empty() && _keys.back().owner == _open.back()) {
      _misuse = true;
      _keys.pop_back();
    }
  }

  [[nodiscard]] bool _keys_open() const noexcept {
    return !_keys.empty() && _keys.back().owner == _open.back();
  }

  [[nodiscard]] id_type _seed() const noexcept {
    if (_open.empty()) {
      return root_id;
    }
    return _keys_open() ? _keys.back().seed : _info[_open.back()].id;
  }

  void _push_key(id_type seed) {
    if (_open.empty()) {
      _misuse = true;  // not inside a frame
      return;
    }
    _keys.push_back({seed, 0U, _open.back()});
  }

  [[nodiscard]] static id_type _mix(id_type seed, std::uint64_t key) noexcept {
    auto h = seed ^ 0x9e3779b97f4a7c15ULL;
    for (auto i = 0U; i < 8U; ++i) {
      h ^= (key >> (8U * i)) & 0xffU;
      h *= 1099511628211ULL;
    }
    return h == 0U ? 1U : h;
  }

  // The cache entry of a text node, with the plain layout up to date.
  _text_cache& _text_cache_of(id_type id, std::string_view content, float size) {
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

  // After the solve: the layout of a node at the width it got. Returns the
  // content height the node should have.
  float _fit_text(std::int32_t index, float width) {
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

  [[nodiscard]] scope _scope(node_options const& options, axis direction) {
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
      text->size = options.text->size > 0.0F ? options.text->size : theme.font_size;
      text->tint = options.text->tint.value_or(theme.text);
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
    node.floating = options.floating;
    node.keep_inside = options.keep_inside;
    node.offset = options.offset;
    node.parent = parent_index;
    if (options.limits_window) {
      _limiters.push_back({index, options.limits_window->padding});
    }

    auto& info = _info.emplace_back();
    info.id = id;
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
    style.layout_character = options.layout_character.value_or(theme.response.layout_character);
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
    style.shadow = options.floating ? options.shadow : std::nullopt;
    style.blur = options.blur;
    if (options.interactive) {
      style.fill_hot = options.fill_hot.value_or(_lift(options.fill, 0.10F));
      style.fill_active = options.fill_active.value_or(_lift(options.fill, 0.20F));
    }
    _open.push_back(static_cast<std::size_t>(index));
    return scope{*this};
  }

  void _add_ext(layout_node& node, node_options const& options) {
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

  void _close() {
    if (_open.size() <= 1U) {
      _misuse = true;
      return;
    }
    if (!_keys.empty()) {
      _drop_keys();
    }
    _info[_open.back()].subtree_end = static_cast<std::int32_t>(_nodes.size());
    _open.pop_back();
  }

  // Text fields -------------------------------------------------------------------

  // What the last edit was: typing (or Backspace) in a row is one undo step.
  enum class _edit_kind : std::uint8_t { none, typed, backspace, erase, other };

  struct _text_snapshot {
    std::string value;
    std::size_t caret{0};
    std::size_t anchor{0};
  };

  struct _text_state {
    std::size_t caret{0};   // byte offset
    std::size_t anchor{0};  // the other end of the selection (the caret: none)
    float scroll{0.0F};     // how far the text is moved to the left
    double activity{0.0};   // the last time the caret moved: it shows solid then
    bool focused{false};
    _edit_kind last{_edit_kind::none};
    std::vector<_text_snapshot> undo;
    std::vector<_text_snapshot> redo;
  };

  // Keys and text for the node that had the focus when they came.
  struct _edit_event {
    id_type target{0};
    key code{key::unknown};
    modifiers mods{};
    bool repeat{false};
    char32_t codepoint{0};
    bool is_text{false};
  };

  static constexpr std::size_t _undo_steps = 100;
  static constexpr std::size_t _undo_bytes = 1U << 16U;  // a longer value has no undo

  void _text_touch(_text_state& state) const noexcept {
    state.last = _edit_kind::none;
    state.activity = _time;
  }

  [[nodiscard]] static bool _text_insertable(char32_t cp) noexcept {
    return cp >= 0x20U && cp != 0x7FU && !(cp >= 0x80U && cp <= 0x9FU);
  }

  // Pasted text: bad UTF-8 becomes U+FFFD, line breaks and tabs become spaces,
  // other control characters are dropped.
  [[nodiscard]] static std::string _text_clean(std::string_view text) {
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

  void _text_record(_text_state& state, std::string const& value, _edit_kind kind) const {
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

  // Replaces [low, high) and puts the caret after the new text. True if the
  // value changed.
  [[nodiscard]] bool _text_replace(_text_state& state, std::string& value, std::size_t low, std::size_t high,
                                   std::string_view with, _edit_kind kind) const {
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

  [[nodiscard]] bool _text_step(_text_state& state, std::string& value, bool redo) const {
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

  void _clipboard_write(std::string_view text) {
    if (_clipboard_set) {
      _clipboard_set(text);
    } else {
      _clipboard_text = text;
    }
  }

  [[nodiscard]] std::string _clipboard_read() const {
    return _clipboard_get ? _clipboard_get() : _clipboard_text;
  }

  void _text_key(_text_state& state, std::string& value, _edit_event const& input, bool& changed,
                 bool& submitted) {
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
             : ctrl                       ? utf8::word_left(value, state.caret)
                                          : utf8::prev_cluster(value, state.caret));
        break;
      case key::right:
        move(selecting && !shift && !ctrl ? high
             : ctrl                       ? utf8::word_right(value, state.caret)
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
          edit(utf8::word_left(value, state.caret), state.caret, _edit_kind::other);
        } else {
          edit(utf8::prev_cluster(value, state.caret), state.caret, _edit_kind::backspace);
        }
        break;
      case key::delete_key:
        if (selecting) {
          edit(low, high, _edit_kind::other);
        } else if (ctrl) {
          edit(state.caret, utf8::word_right(value, state.caret), _edit_kind::other);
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
        if (ctrl && selecting) {
          _clipboard_write(std::string_view{value}.substr(low, high - low));
        }
        break;
      case key::x:
        if (ctrl && selecting) {
          _clipboard_write(std::string_view{value}.substr(low, high - low));
          edit(low, high, _edit_kind::other);
        }
        break;
      case key::v:
        if (ctrl) {
          auto const text = _text_clean(_clipboard_read());
          changed = _text_replace(state, value, low, high, text, _edit_kind::other) || changed;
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

  // Focus ------------------------------------------------------------------------

  // After the frame: the order of Tab (the focusable nodes in declaration
  // order), the focus scopes, a focus on a node that is not there any more is
  // dropped, and the chain of the focused node up to the root.
  void _update_focus() {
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
  }

  [[nodiscard]] _focus_entry const* _find_focusable(id_type id) const noexcept {
    for (auto const& entry : _focus_order) {
      if (entry.id == id) {
        return &entry;
      }
    }
    return nullptr;
  }

  // No scope: everything is in. Otherwise only the nodes of the active scope.
  [[nodiscard]] bool _in_active_scope(std::size_t index) const noexcept {
    return _scope_active == 0U || (index >= _scope_first && index < _scope_last);
  }

  // The focus is on the node `ancestor` or in its subtree, as of the last frame.
  [[nodiscard]] bool _focus_in(id_type ancestor) const noexcept {
    return _focus != 0U && !_focus_chain.empty() && _focus_chain.front() == _focus &&
           std::find(_focus_chain.begin(), _focus_chain.end(), ancestor) != _focus_chain.end();
  }

  [[nodiscard]] key_use _focus_uses() const noexcept {
    auto const* at = _find_focusable(_focus);
    return at != nullptr ? _info[at->index].style.uses_keys : key_use::none;
  }

  // The arrow key moves the focus to the nearest focusable node on that side
  // of the focused one (in the active scope), by the rectangles as presented.
  // The cost is the gap along the direction plus twice the gap across it;
  // then the distance of the centres across, then the order of declaration.
  void _navigate(key code) {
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

  // Page Up / Page Down for what does not use them: the scroll region around
  // the focused node (the nearest one that can move that way), else the one
  // under the pointer. `direction` is +1 for Page Down.
  void _scroll_page(float direction) {
    auto const move = [&](id_type id) {
      auto const found = _scrolls.find(id);
      if (found == _scrolls.end()) {
        return false;
      }
      return _scroll_by(found->second, direction * found->second.view * 0.9F);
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

  // How many steps a held key makes: 1, then more the longer it is held.
  [[nodiscard]] int _hold_factor(double held) const noexcept {
    if (!theme.key_acceleration) {
      return 1;
    }
    auto const& a = *theme.key_acceleration;
    if (a.max_factor <= 1 || !(held >= static_cast<double>(a.delay))) {
      return 1;
    }
    if (!(a.ramp > 0.0F)) {
      return a.max_factor;
    }
    auto const extra = std::floor((held - static_cast<double>(a.delay)) / static_cast<double>(a.ramp));
    return extra >= static_cast<double>(a.max_factor) ? a.max_factor : std::min(a.max_factor, 2 + static_cast<int>(extra));
  }

  // Input -------------------------------------------------------------------------

  // Sets a widget value to `next` if it differs; true if it did, and the
  // frame then gets a settle pass.
  [[nodiscard]] bool _deliver(float& value, float next) noexcept {
    if (next < value || next > value) {
      value = next;
      _delivered = true;
      return true;
    }
    return false;
  }

  static void _focusable_control(node_options& options, std::string_view name) noexcept {
    options.id = name;
    options.interactive = true;
    options.focusable = true;
  }

  [[nodiscard]] _hit _hit_test(vec2 p) const noexcept {
    for (auto it = _hits.rbegin(); it != _hits.rend(); ++it) {
      if (it->clip.contains(p) && it->area.contains(p)) {
        return {it->id, it->interactive, it->focusable, it->keeps_focus, true};
      }
    }
    return {};
  }

  [[nodiscard]] rect _presented(id_type id) const {
    auto const* s = _states.find(id);
    return s != nullptr ? s->presented : rect{};
  }

  void _process_events() {
    _results.clear();
    _edit_events.clear();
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
        _on_wheel(wheel->delta);
      } else if (auto const* change = std::get_if<pointer_button_changed>(&item.value)) {
        _on_button(*change, item.time);
      } else if (auto const* pressed = std::get_if<key_changed>(&item.value)) {
        _on_key(*pressed, item.time);
      } else if (auto const* gained = std::get_if<window_focus_changed>(&item.value)) {
        _on_window_focus(gained->focused);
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
  }

  // The wheel goes to the topmost scroll region under the pointer that can
  // still move that way: a list at its end hands the wheel to its parent.
  void _on_wheel(vec2 delta) {
    if (!_pointer_valid || !(delta.y < 0.0F || delta.y > 0.0F)) {
      return;
    }
    for (auto it = _hits.rbegin(); it != _hits.rend(); ++it) {
      if (!it->scrollable || !it->clip.contains(_pointer) || !it->area.contains(_pointer)) {
        continue;
      }
      auto const found = _scrolls.find(it->id);
      if (found == _scrolls.end()) {
        continue;
      }
      if (_scroll_by(found->second, -delta.y * theme.scroll_step)) {
        return;
      }
    }
  }

  // Losing the window focus: a held button is released (the release may go to
  // another window), and a held key is not held any more.
  void _on_window_focus(bool focused) {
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

  void _on_key(key_changed const& pressed, double time) {
    if (!pressed.down) {
      if (pressed.code == _hold_key) {
        _hold_key = key::unknown;
      }
      return;
    }
    if (_focus != 0U) {
      _edit_events.push_back({_focus, pressed.code, pressed.mods, pressed.repeat, 0U, false});
    }
    switch (pressed.code) {
      case key::tab: {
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
          _scroll_page(pressed.code == key::page_down ? 1.0F : -1.0F);
        }
        break;
      default:
        break;
    }
  }

  void _on_button(pointer_button_changed const& change, double time) {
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
      if (under.interactive && _active == 0U) {
        _active = under.id;
        _active_button = change.button;
        _press_position = _pointer;
        _results.push_back({under.id, _result_kind::pressed, 0});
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
      _results.push_back({_active, _result_kind::clicked, _click_count});
    }
    _active = 0;
  }

  [[nodiscard]] interaction _interaction(id_type id) {
    interaction result;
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
            break;
          case _result_kind::released:
            result.released = true;
            break;
          case _result_kind::clicked:
            result.clicked = true;
            result.clicks = entry.clicks;
            break;
          case _result_kind::step:
            result.step += entry.clicks;
            break;
          case _result_kind::page:
            result.page += entry.clicks;
            break;
        }
        _delivered = true;
      }
    }
    return result;
  }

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
  std::vector<_emit_step> _emit_stack;
  std::vector<std::int32_t> _emit_kids;
  std::vector<rect> _presented_rects;
  id_type _raise_request{0};
  int _z_counter{0};
  id_type _focus{0};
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
  _dock_space* _dock_current{nullptr};  // the space whose body is being declared
  std::unordered_map<id_type, float> _grabs;  // value of a splitter when it was pressed
  std::unordered_map<id_type, _scroll_state> _scrolls;
  std::unordered_map<id_type, _text_state> _texts;
  std::vector<_edit_event> _edit_events;
  std::optional<std::pair<id_type, _text_state>> _text_return;  // the field state of a window that docks again
  std::function<std::string()> _clipboard_get;
  std::function<void(std::string_view)> _clipboard_set;
  std::string _clipboard_text;
  double _blink_next{-1.0};  // when the caret of a focused field toggles next (this frame's tree)
  double _blink_at{-1.0};    // the same, of the last frame; negative: none
  bool _scroll_moving{false};
  std::size_t _virtual_nodes{0};      // nodes of this pass with virtual_item
  std::vector<std::uint8_t> _virtual_mode;  // per node: 0 none, 1 virtual, 2 virtual in a new list
  native_window_hook _native_window;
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
  bool _pointer_valid{false};
  bool _over_ui{false};
  bool _started{false};
  bool _text_retry{false};
  font_library* _fonts{nullptr};
  bool _first_pass{false};
  bool _snap{false};
  bool _moving{false};
  bool _live{true};
  bool _layout_read{false};
  bool _dry_next{false};
  bool _dry_ran{false};
  bool _delivered{false};
  bool _escape_seen{false};  // Escape went down in this frame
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

}  // namespace mm::ui

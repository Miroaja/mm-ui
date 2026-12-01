#pragma once

// SDL3 glue for mm::ui. Include <SDL3/SDL.h> before this header.

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "context.hpp"

namespace mm::ui {

// Sends the events of one SDL window to a context. SDL has one sdl_event queue
// for every window: the loop reads it and gives each sdl_event to the input of
// the window it belongs to (window_of()). The window and the context must
// outlive this object.
class sdl_input {
public:
  sdl_input(SDL_Window* window, context& ctx) noexcept;
  sdl_input(sdl_input const&) = delete;
  sdl_input& operator=(sdl_input const&) = delete;
  sdl_input(sdl_input&&) = delete;
  sdl_input& operator=(sdl_input&&) = delete;
  ~sdl_input();

  // Seconds on the clock that every sdl_event of the UI uses.
  [[nodiscard]] static double now() noexcept;

  [[nodiscard]] SDL_WindowID id() const noexcept { return _id; }

  // The window an sdl_event belongs to, or 0 (quit, user events, devices).
  [[nodiscard]] static SDL_WindowID window_of(SDL_Event const& sdl_event) noexcept;

  // Handles an sdl_event of this window and returns true. An sdl_event of another
  // window is left alone (false).
  bool handle(SDL_Event const& sdl_event);

  // The user asked to close the window (the button of the title bar, a key
  // of the compositor).
  [[nodiscard]] bool close_requested() const noexcept { return _close; }
  void clear_close() noexcept { _close = false; }

  // Text fields copy to and paste from the system clipboard (opt-in). A
  // clipboard with no text pastes nothing.
  void use_clipboard();

  // The shape of the pointer over the window (context::cursor()). SDL is
  // called only when the shape changes, and only while the pointer is over
  // this window (the cursor of SDL belongs to the program).
  void set_cursor(cursor_shape shape);

  // True if something happened to the window since the last call: input,
  // a new size or scale, or an expose. A window with nothing new and no
  // animation does not need a new frame.
  [[nodiscard]] bool take_dirty() noexcept;
  [[nodiscard]] bool dirty() const noexcept { return _dirty; }

  // Everything about the size of the window, read together. Use one snapshot
  // for the whole frame.
  struct window_metrics {
    vec2 logical;               // window size in logical units (whole numbers)
    std::uint32_t width{0};     // size in pixels
    std::uint32_t height{0};
    scale_factor scale{1};      // exact: the display scale of the window
  };

  // The scale is the display scale of the window, as the nearest N / 120. It
  // is not the ratio of pixel size to window size: that ratio changes with
  // every odd window size under fractional scaling, and the whole pixel grid
  // of the UI would jump with it.
  [[nodiscard]] window_metrics metrics() const;

  // The exact scale from what SDL reports: the display scale (the content
  // scale of the compositor, with the pixel density of the window), else the
  // pixel density, else 1.
  [[nodiscard]] static scale_factor scale_from(float display_scale, float pixel_density);

  // A size in logical units as whole numbers, rounded up, at least 1.
  [[nodiscard]] static std::pair<int, int> whole_size(vec2 logical) noexcept;

  // Makes the window exactly this size, and fixed: a minimum and a maximum
  // that are the same. A fixed size is also how a Wayland client asks a
  // tiling compositor to float a window. SDL is called only when the value
  // changes.
  void fit_to(vec2 logical);

  // Asks the window system for this size (logical units). The window system
  // may choose another one (a tiling compositor does).
  void resize_to(vec2 logical);

  // Gives the window the smallest size the UI needs (min_viewport_size()).
  // Zero on an axis means no limit. A limit only stops the window from
  // getting smaller, so when the window is already smaller than the new
  // minimum, it is asked to grow to it (once for each new minimum). SDL is
  // called only when the value changes.
  void set_min_size(vec2 logical);

  // Compositor driven resize and move (the portable way: SDL asks the
  // window system to take over, xdg_toplevel.resize / move on Wayland,
  // _NET_WM_MOVERESIZE on X11, the native one on Windows). A press inside
  // `grip` starts a resize from the bottom right corner, one inside `drag`
  // moves the window. Both are in logical window coordinates, and read from
  // the thread of the window system. Returns false where the platform has no
  // hit testing (the caller keeps the grip widget and window_size_request()).
  // An empty rectangle switches a region off.
  bool set_regions(std::optional<rect> grip, std::optional<rect> drag);
  [[nodiscard]] bool hit_test_active() const noexcept { return _hit_test; }

  // What a press at `point` does, from the two regions (logical window
  // coordinates, right and bottom edge exclusive).
  [[nodiscard]] static SDL_HitTestResult classify(SDL_Point point, std::array<int, 4> const& grip,
                                                  std::array<int, 4> const& drag) noexcept;

  // An SDL key as a mm::ui key. Keys that are not in the list are `unknown`.
  [[nodiscard]] static key map_key(SDL_Keycode sdl_key) noexcept;

  // Buttons: SDL counts left, middle, right (1, 2, 3). Others are ignored.
  [[nodiscard]] static std::optional<pointer_button> map_button(int sdl_button) noexcept;

  [[nodiscard]] static modifiers map_modifiers(SDL_Keymod mods) noexcept;

  // The composition of an input method (`SDL_EVENT_TEXT_EDITING`). SDL gives
  // `start` and `length` in code points; a negative number is 0. The text is
  // cut to `text_editing::capacity` bytes.
  [[nodiscard]] static text_editing editing_of(SDL_TextEditingEvent const& edit);

  // The rectangle of SDL for a caret rectangle in window units: the corner
  // rounded down, the far corner rounded up, at least 1 x 1.
  [[nodiscard]] static SDL_Rect text_input_rect(rect const& area) noexcept;

  // Tells the input method where the caret is (`context::text_input_area()`),
  // so it can put its candidate window there. SDL is called only when the
  // rectangle changes.
  void set_text_input_area(std::optional<rect> const& area);

  // The code points of a UTF-8 text sdl_event (invalid bytes give U+FFFD).
  [[nodiscard]] static std::u32string decode_text(std::string_view text);

private:
  [[nodiscard]] std::pair<int, int> _window_size() const noexcept;

  static SDL_SystemCursor system_cursor(cursor_shape shape) noexcept;

  static bool _inside(SDL_Point point, std::array<int, 4> const& box) noexcept;

  using region = std::array<std::atomic<int>, 4>;

  static void _store(region& target, std::optional<rect> value) noexcept;

  static std::array<int, 4> _load(region const& source) noexcept;

  static SDL_HitTestResult SDLCALL _test(SDL_Window*, SDL_Point const* area, void* data);

  SDL_Window* _window;
  context* _ctx;
  SDL_WindowID _id;
  int _min_w{0};
  int _min_h{0};
  int _fit_w{0};
  int _fit_h{0};
  SDL_Cursor* _cursors[7]{};
  cursor_shape _shape{cursor_shape::arrow};
  region _grip{};
  region _drag{};
  bool _cursor_set{false};
  SDL_Rect _text_area{};
  bool _has_text_area{false};
  bool _clipboard{false};
  bool _hit_test{false};
  bool _hit_test_failed{false};
  bool _close{false};
  bool _dirty{true};
};

#ifdef MM_UI_BODIES
MM_UI_INLINE sdl_input::sdl_input(SDL_Window* window, context& ctx) noexcept : _window{window}, _ctx{&ctx}, _id{SDL_GetWindowID(window)} {
  SDL_StartTextInput(_window);
  if ((SDL_GetWindowFlags(_window) & SDL_WINDOW_INPUT_FOCUS) == 0U) {
    _ctx->push(window_focus_changed{false}, now());
  }
  float x = 0.0F;
  float y = 0.0F;
  if (SDL_GetMouseFocus() == _window) {
    SDL_GetMouseState(&x, &y);
  }
  _ctx->push(pointer_moved{{x, y}}, now());
}

MM_UI_INLINE sdl_input::~sdl_input() {
  if (_clipboard) {
    _ctx->set_clipboard({}, {});
  }
  if (_hit_test) {
    SDL_SetWindowHitTest(_window, nullptr, nullptr);
  }
  SDL_StopTextInput(_window);
  for (auto* const cursor : _cursors) {
    if (cursor != nullptr) {
      SDL_DestroyCursor(cursor);
    }
  }
}

MM_UI_INLINE double sdl_input::now() noexcept {
  return static_cast<double>(SDL_GetTicksNS()) * 1.0e-9;
}

MM_UI_INLINE auto sdl_input::window_of(SDL_Event const& sdl_event) noexcept -> SDL_WindowID {
  if (sdl_event.type >= SDL_EVENT_WINDOW_FIRST && sdl_event.type <= SDL_EVENT_WINDOW_LAST) {
    return sdl_event.window.windowID;
  }
  switch (sdl_event.type) {
    case SDL_EVENT_MOUSE_MOTION: return sdl_event.motion.windowID;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP: return sdl_event.button.windowID;
    case SDL_EVENT_MOUSE_WHEEL: return sdl_event.wheel.windowID;
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP: return sdl_event.key.windowID;
    case SDL_EVENT_TEXT_INPUT: return sdl_event.text.windowID;
    case SDL_EVENT_TEXT_EDITING: return sdl_event.edit.windowID;
    default: return 0;
  }
}

MM_UI_INLINE bool sdl_input::handle(SDL_Event const& sdl_event) {
  if (window_of(sdl_event) != _id) {
    return false;
  }
  _dirty = true;
  auto const time = now();
  switch (sdl_event.type) {
    case SDL_EVENT_MOUSE_MOTION:
      _ctx->push(pointer_moved{{sdl_event.motion.x, sdl_event.motion.y}}, time);
      break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
      if (auto const button = map_button(sdl_event.button.button)) {
        _ctx->push(pointer_button_changed{*button, sdl_event.button.down, map_modifiers(SDL_GetModState())}, time);
      }
      break;
    case SDL_EVENT_MOUSE_WHEEL:
      _ctx->push(wheel_scrolled{{sdl_event.wheel.x, sdl_event.wheel.y}, map_modifiers(SDL_GetModState())}, time);
      break;
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP:
      {
        auto const pressed = key_changed{map_key(sdl_event.key.key), sdl_event.key.down,
                                         sdl_event.key.down && sdl_event.key.repeat, map_modifiers(sdl_event.key.mod)};
        _ctx->push(pressed, time);
        _ctx->post_global_key(pressed);
      }
      break;
    case SDL_EVENT_TEXT_INPUT:
      for (auto const codepoint : decode_text(sdl_event.text.text != nullptr ? sdl_event.text.text : "")) {
        _ctx->push(text_entered{codepoint}, time);
      }
      break;
    case SDL_EVENT_TEXT_EDITING:
      _ctx->push(editing_of(sdl_event.edit), time);
      break;
    case SDL_EVENT_WINDOW_FOCUS_GAINED:
      _ctx->push(window_focus_changed{true}, time);
      break;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
      _ctx->push(window_focus_changed{false}, time);
      break;
    case SDL_EVENT_WINDOW_MOUSE_ENTER:
      _cursor_set = false;  // the cursor is shared by the windows of the program
      break;
    case SDL_EVENT_WINDOW_MOUSE_LEAVE:
      _ctx->push(pointer_left{}, time);
      break;
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
      _close = true;
      break;
    default:
      break;
  }
  return true;
}

MM_UI_INLINE void sdl_input::use_clipboard() {
  _ctx->set_clipboard(
    [] {
      auto* const text = SDL_GetClipboardText();
      auto result = text != nullptr ? std::string{text} : std::string{};
      SDL_free(text);
      return result;
    },
    [](std::string_view text) { SDL_SetClipboardText(std::string{text}.c_str()); });
  _clipboard = true;
}

MM_UI_INLINE void sdl_input::set_cursor(cursor_shape shape) {
  if (SDL_GetMouseFocus() != _window || (_cursor_set && shape == _shape)) {
    return;
  }
  auto const index = static_cast<std::size_t>(shape);
  if (_cursors[index] == nullptr && shape != cursor_shape::arrow) {
    _cursors[index] = SDL_CreateSystemCursor(system_cursor(shape));
  }
  SDL_SetCursor(_cursors[index] != nullptr ? _cursors[index] : SDL_GetDefaultCursor());
  _shape = shape;
  _cursor_set = true;
}

MM_UI_INLINE bool sdl_input::take_dirty() noexcept {
  return std::exchange(_dirty, false);
}

MM_UI_INLINE auto sdl_input::metrics() const -> window_metrics {
  int w = 0;
  int h = 0;
  int pw = 0;
  int ph = 0;
  SDL_GetWindowSize(_window, &w, &h);
  SDL_GetWindowSizeInPixels(_window, &pw, &ph);
  return {{static_cast<float>(w), static_cast<float>(h)},
          pw > 0 ? static_cast<std::uint32_t>(pw) : 0U,
          ph > 0 ? static_cast<std::uint32_t>(ph) : 0U,
          scale_from(SDL_GetWindowDisplayScale(_window), SDL_GetWindowPixelDensity(_window))};
}

MM_UI_INLINE auto sdl_input::scale_from(float display_scale, float pixel_density) -> scale_factor {
  if (display_scale > 0.0F) {
    return scale_from_float(display_scale);
  }
  return pixel_density > 0.0F ? scale_from_float(pixel_density) : scale_factor{1};
}

MM_UI_INLINE std::pair<int, int> sdl_input::whole_size(vec2 logical) noexcept {
  return {std::max(1, static_cast<int>(std::ceil(logical.x))), std::max(1, static_cast<int>(std::ceil(logical.y)))};
}

MM_UI_INLINE void sdl_input::fit_to(vec2 logical) {
  auto const [w, h] = whole_size(logical);
  if (w == _fit_w && h == _fit_h) {
    return;
  }
  _fit_w = w;
  _fit_h = h;
  SDL_SetWindowMinimumSize(_window, w, h);
  SDL_SetWindowMaximumSize(_window, w, h);
  SDL_SetWindowSize(_window, w, h);
}

MM_UI_INLINE void sdl_input::resize_to(vec2 logical) {
  auto const [w, h] = whole_size(logical);
  auto const [current_w, current_h] = _window_size();
  if (w != current_w || h != current_h) {
    SDL_SetWindowSize(_window, w, h);
  }
}

MM_UI_INLINE void sdl_input::set_min_size(vec2 logical) {
  auto const w = logical.x > 0.0F ? static_cast<int>(std::ceil(logical.x)) : 0;
  auto const h = logical.y > 0.0F ? static_cast<int>(std::ceil(logical.y)) : 0;
  if (w == _min_w && h == _min_h) {
    return;
  }
  _min_w = w;
  _min_h = h;
  SDL_SetWindowMinimumSize(_window, w, h);
  auto const [current_w, current_h] = _window_size();
  if (current_w < w || current_h < h) {
    SDL_SetWindowSize(_window, std::max(current_w, w), std::max(current_h, h));
  }
}

MM_UI_INLINE bool sdl_input::set_regions(std::optional<rect> grip, std::optional<rect> drag) {
  _store(_grip, grip);
  _store(_drag, drag);
  if (!_hit_test && (grip || drag)) {
    _hit_test = SDL_SetWindowHitTest(_window, &_test, this);
    _hit_test_failed = !_hit_test;
  }
  return !_hit_test_failed;
}

MM_UI_INLINE auto sdl_input::classify(
    SDL_Point point,
    std::array<int, 4> const& grip,
    std::array<int, 4> const& drag) noexcept -> SDL_HitTestResult {
  if (_inside(point, grip)) {
    return SDL_HITTEST_RESIZE_BOTTOMRIGHT;
  }
  return _inside(point, drag) ? SDL_HITTEST_DRAGGABLE : SDL_HITTEST_NORMAL;
}

MM_UI_INLINE auto sdl_input::map_key(SDL_Keycode sdl_key) noexcept -> key {
  if (sdl_key >= SDLK_A && sdl_key <= SDLK_Z) {
    return static_cast<key>(static_cast<int>(key::a) + static_cast<int>(sdl_key - SDLK_A));
  }
  if (sdl_key >= SDLK_0 && sdl_key <= SDLK_9) {
    return static_cast<key>(static_cast<int>(key::d0) + static_cast<int>(sdl_key - SDLK_0));
  }
  if (sdl_key >= SDLK_F1 && sdl_key <= SDLK_F12) {
    return static_cast<key>(static_cast<int>(key::f1) + static_cast<int>(sdl_key - SDLK_F1));
  }
  switch (sdl_key) {
    case SDLK_TAB: return key::tab;
    case SDLK_RETURN:
    case SDLK_KP_ENTER: return key::enter;
    case SDLK_SPACE: return key::space;
    case SDLK_ESCAPE: return key::escape;
    case SDLK_BACKSPACE: return key::backspace;
    case SDLK_DELETE: return key::delete_key;
    case SDLK_LEFT: return key::left;
    case SDLK_RIGHT: return key::right;
    case SDLK_UP: return key::up;
    case SDLK_DOWN: return key::down;
    case SDLK_HOME: return key::home;
    case SDLK_END: return key::end;
    case SDLK_PAGEUP: return key::page_up;
    case SDLK_PAGEDOWN: return key::page_down;
    default: return key::unknown;
  }
}

MM_UI_INLINE auto sdl_input::map_button(int sdl_button) noexcept -> std::optional<pointer_button> {
  switch (sdl_button) {
    case SDL_BUTTON_LEFT: return pointer_button::left;
    case SDL_BUTTON_RIGHT: return pointer_button::right;
    case SDL_BUTTON_MIDDLE: return pointer_button::middle;
    default: return std::nullopt;
  }
}

MM_UI_INLINE auto sdl_input::map_modifiers(SDL_Keymod mods) noexcept -> modifiers {
  return {(mods & SDL_KMOD_SHIFT) != 0, (mods & SDL_KMOD_CTRL) != 0, (mods & SDL_KMOD_ALT) != 0,
          (mods & SDL_KMOD_GUI) != 0};
}

MM_UI_INLINE auto sdl_input::editing_of(SDL_TextEditingEvent const& edit) -> text_editing {
  return {edit.text != nullptr ? std::string_view{edit.text} : std::string_view{}, std::max(edit.start, 0),
          std::max(edit.length, 0)};
}

MM_UI_INLINE auto sdl_input::text_input_rect(rect const& area) noexcept -> SDL_Rect {
  auto const left = static_cast<int>(std::floor(area.x));
  auto const top = static_cast<int>(std::floor(area.y));
  auto const right = static_cast<int>(std::ceil(area.right()));
  auto const bottom = static_cast<int>(std::ceil(area.bottom()));
  return {left, top, std::max(1, right - left), std::max(1, bottom - top)};
}

MM_UI_INLINE void sdl_input::set_text_input_area(std::optional<rect> const& area) {
  if (!area || !std::isfinite(area->x) || !std::isfinite(area->y) || !std::isfinite(area->w) ||
      !std::isfinite(area->h)) {
    if (_has_text_area) {
      SDL_SetTextInputArea(_window, nullptr, 0);
      _has_text_area = false;
    }
    return;
  }
  auto const next = text_input_rect(*area);
  if (_has_text_area && next.x == _text_area.x && next.y == _text_area.y && next.w == _text_area.w &&
      next.h == _text_area.h) {
    return;
  }
  SDL_SetTextInputArea(_window, &next, 0);
  _text_area = next;
  _has_text_area = true;
}

MM_UI_INLINE std::u32string sdl_input::decode_text(std::string_view text) {
  std::u32string result;
  for (std::size_t i = 0; i < text.size();) {
    result.push_back(utf8::decode(text, i));
  }
  return result;
}

MM_UI_INLINE std::pair<int, int> sdl_input::_window_size() const noexcept {
  int w = 0;
  int h = 0;
  SDL_GetWindowSize(_window, &w, &h);
  return {w, h};
}

MM_UI_INLINE auto sdl_input::system_cursor(cursor_shape shape) noexcept -> SDL_SystemCursor {
  switch (shape) {
    case cursor_shape::hand: return SDL_SYSTEM_CURSOR_POINTER;
    case cursor_shape::text: return SDL_SYSTEM_CURSOR_TEXT;
    case cursor_shape::resize_h: return SDL_SYSTEM_CURSOR_EW_RESIZE;
    case cursor_shape::resize_v: return SDL_SYSTEM_CURSOR_NS_RESIZE;
    case cursor_shape::resize_diagonal: return SDL_SYSTEM_CURSOR_NWSE_RESIZE;
    case cursor_shape::move: return SDL_SYSTEM_CURSOR_MOVE;
    case cursor_shape::arrow: break;
  }
  return SDL_SYSTEM_CURSOR_DEFAULT;
}

MM_UI_INLINE bool sdl_input::_inside(SDL_Point point, std::array<int, 4> const& box) noexcept {
  return box[2] > box[0] && point.x >= box[0] && point.x < box[2] && point.y >= box[1] && point.y < box[3];
}

MM_UI_INLINE void sdl_input::_store(region& target, std::optional<rect> value) noexcept {
  // The right edge is stored first as zero: a reader never sees a box that
  // is half the old one and half the new one as a big box.
  target[2].store(0, std::memory_order_relaxed);
  if (!value || value->w <= 0.0F || value->h <= 0.0F) {
    return;
  }
  target[0].store(static_cast<int>(std::floor(value->x)), std::memory_order_relaxed);
  target[1].store(static_cast<int>(std::floor(value->y)), std::memory_order_relaxed);
  target[3].store(static_cast<int>(std::ceil(value->bottom())), std::memory_order_relaxed);
  target[2].store(static_cast<int>(std::ceil(value->right())), std::memory_order_release);
}

MM_UI_INLINE std::array<int, 4> sdl_input::_load(region const& source) noexcept {
  return {source[0].load(std::memory_order_relaxed), source[1].load(std::memory_order_relaxed),
          source[2].load(std::memory_order_acquire), source[3].load(std::memory_order_relaxed)};
}

MM_UI_INLINE auto sdl_input::_test(
    SDL_Window*,
    SDL_Point const* area,
    void* data) -> SDL_HitTestResult SDLCALL {
  auto const* const self = static_cast<sdl_input const*>(data);
  return classify(*area, _load(self->_grip), _load(self->_drag));
}
#endif

}  // namespace mm::ui

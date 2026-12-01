#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <variant>

#include "math.hpp"

namespace mm::ui {

enum class pointer_button : std::uint8_t { left = 0, right = 1, middle = 2 };

struct modifiers {
  bool shift{false};
  bool control{false};
  bool alt{false};
  bool super{false};
};

// Events are consumed in the order they arrive, with their own time stamps.
// A press, a release and a press inside one frame stay three events.
struct pointer_moved {
  vec2 position;
};
struct pointer_button_changed {
  pointer_button button{pointer_button::left};
  bool down{false};
  modifiers mods{};  // held when the button changed (selection with Ctrl and Shift)
};
struct pointer_left {};
struct wheel_scrolled {
  vec2 delta;
  modifiers mods{};  // held at the event (plots: Shift zooms x, Ctrl zooms y)
};

// Keys by what they are, not by the layout of the keyboard: the letters and
// digits are the physical keys of a US layout, text comes as text_entered.
enum class key : std::uint16_t {
  unknown = 0,
  tab, enter, space, escape, backspace, delete_key,
  left, right, up, down, home, end, page_up, page_down,
  a = 32, b, c, d, e, f, g, h, i, j, k, l, m, n, o, p, q, r, s, t, u, v, w, x, y, z,
  d0 = 64, d1, d2, d3, d4, d5, d6, d7, d8, d9,
  f1 = 80, f2, f3, f4, f5, f6, f7, f8, f9, f10, f11, f12
};

struct key_changed {
  key code{key::unknown};
  bool down{false};
  bool repeat{false};  // the key is held and the system repeats it (down is true)
  modifiers mods{};
};

// A character that was typed, after the layout and the modifiers. A text
// field uses this and not key_changed.
struct text_entered {
  char32_t codepoint{0};
};

// The text that an input method is composing (not part of the value yet).
// The text is empty when the composition ends (it was committed through
// `text_entered`, or dropped). `start` and `length` mark the part the method
// has selected, in code points of the text. The text is kept in the event (no
// allocation) and is cut to `capacity` bytes, not inside a UTF-8 sequence.
struct text_editing {
  static constexpr std::size_t capacity = 255;
  std::array<char, capacity> data{};
  std::uint8_t size{0};
  std::int32_t start{0};
  std::int32_t length{0};

  text_editing() = default;
  text_editing(std::string_view text, std::int32_t from, std::int32_t count) noexcept
      : start{from}, length{count} {
    auto n = std::min(text.size(), capacity);
    while (n > 0U && n < text.size() && (static_cast<unsigned char>(text[n]) & 0xC0U) == 0x80U) {
      --n;
    }
    std::copy_n(text.begin(), n, data.begin());
    size = static_cast<std::uint8_t>(n);
  }
  [[nodiscard]] std::string_view view() const noexcept { return {data.data(), size}; }
};

// The window gained or lost the keyboard focus of the system. While it is
// lost the focus ring and the caret are hidden and a held pointer button is
// released (the release may never come to this window).
struct window_focus_changed {
  bool focused{true};
};

using event = std::variant<pointer_moved, pointer_button_changed, pointer_left,
                           wheel_scrolled, key_changed, text_entered, text_editing, window_focus_changed>;

// What the pointer should look like. A node asks for a shape; the one under
// the pointer (or the one that holds it) is used. The host applies it.
enum class cursor_shape : std::uint8_t {
  arrow,
  hand,       // something that can be pressed
  text,
  resize_h,   // a divider between things side by side: left and right
  resize_v,   // a divider between things one above the other: up and down
  resize_diagonal,  // the corner of a pane
  move        // something that can be dragged around (the bar of a pane)
};

struct timed_event {
  double time{0.0};
  event value;
};

}  // namespace mm::ui

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "input.hpp"

namespace mm::ui {

// A key with exactly these modifiers. A chord needs a key that is not
// `unknown`. Modifiers must match exactly: Ctrl+S is not Ctrl+Shift+S.
struct chord {
  key code{key::unknown};
  modifiers mods{};

  [[nodiscard]] constexpr bool valid() const noexcept { return code != key::unknown; }
  // One number for each chord (key and the four modifiers).
  [[nodiscard]] constexpr std::uint32_t packed() const noexcept {
    return (static_cast<std::uint32_t>(code) << 4U) | (mods.shift ? 1U : 0U) | (mods.control ? 2U : 0U) |
           (mods.alt ? 4U : 0U) | (mods.super ? 8U : 0U);
  }
  [[nodiscard]] constexpr bool operator==(chord const& other) const noexcept { return packed() == other.packed(); }
  // True when the key event is this chord.
  [[nodiscard]] constexpr bool matches(key event_code, modifiers const& event_mods) const noexcept {
    return valid() && packed() == chord{event_code, event_mods}.packed();
  }
};

// The names of the modifiers when a chord is shown to a person.
enum class modifier_names : std::uint8_t {
  portable,  // Ctrl, Alt, Shift, Super
  windows,   // Ctrl, Alt, Shift, Win
  mac        // Ctrl, Option, Shift, Cmd
};

[[nodiscard]] constexpr modifier_names system_modifier_names() noexcept {
#if defined(__APPLE__)
  return modifier_names::mac;
#elif defined(_WIN32)
  return modifier_names::windows;
#else
  return modifier_names::portable;
#endif
}

namespace shortcut_detail {

[[nodiscard]] constexpr char lower(char c) noexcept {
  return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
}

[[nodiscard]] constexpr bool same_name(std::string_view a, std::string_view b) noexcept {
  if (a.size() != b.size()) {
    return false;
  }
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (lower(a[i]) != lower(b[i])) {
      return false;
    }
  }
  return true;
}

[[nodiscard]] constexpr std::string_view trim(std::string_view text) noexcept {
  while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) {
    text.remove_prefix(1);
  }
  while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) {
    text.remove_suffix(1);
  }
  return text;
}

struct key_name {
  std::string_view name;
  key code;
};

inline constexpr key_name named_keys[] = {
    {"tab", key::tab},           {"enter", key::enter},         {"return", key::enter},
    {"space", key::space},       {"escape", key::escape},       {"esc", key::escape},
    {"backspace", key::backspace}, {"delete", key::delete_key}, {"del", key::delete_key},
    {"left", key::left},         {"right", key::right},         {"up", key::up},
    {"down", key::down},         {"home", key::home},           {"end", key::end},
    {"pageup", key::page_up},    {"page_up", key::page_up},     {"pgup", key::page_up},
    {"pagedown", key::page_down}, {"page_down", key::page_down}, {"pgdn", key::page_down},
};

[[nodiscard]] constexpr std::optional<key> key_of(std::string_view name) noexcept {
  if (name.size() == 1) {
    auto const c = lower(name[0]);
    if (c >= 'a' && c <= 'z') {
      return static_cast<key>(static_cast<int>(key::a) + (c - 'a'));
    }
    if (c >= '0' && c <= '9') {
      return static_cast<key>(static_cast<int>(key::d0) + (c - '0'));
    }
  }
  if ((name.size() == 2 || name.size() == 3) && lower(name[0]) == 'f') {
    auto number = 0;
    for (std::size_t i = 1; i < name.size(); ++i) {
      if (name[i] < '0' || name[i] > '9') {
        return std::nullopt;
      }
      number = number * 10 + (name[i] - '0');
    }
    if (name[1] != '0' && number >= 1 && number <= 12) {
      return static_cast<key>(static_cast<int>(key::f1) + (number - 1));
    }
    return std::nullopt;
  }
  for (auto const& entry : named_keys) {
    if (same_name(name, entry.name)) {
      return entry.code;
    }
  }
  return std::nullopt;
}

// Sets the modifier the word names. False if the word is not a modifier.
[[nodiscard]] constexpr bool modifier_of(std::string_view word, modifiers& mods, bool& repeated) noexcept {
  auto* flag = static_cast<bool*>(nullptr);
  if (same_name(word, "ctrl") || same_name(word, "control")) {
    flag = &mods.control;
  } else if (same_name(word, "shift")) {
    flag = &mods.shift;
  } else if (same_name(word, "alt") || same_name(word, "option") || same_name(word, "opt")) {
    flag = &mods.alt;
  } else if (same_name(word, "super") || same_name(word, "meta") || same_name(word, "win") ||
             same_name(word, "cmd") || same_name(word, "command") || same_name(word, "logo")) {
    flag = &mods.super;
  }
  if (flag == nullptr) {
    return false;
  }
  repeated = repeated || *flag;
  *flag = true;
  return true;
}

[[nodiscard]] constexpr std::string_view name_of(key code) noexcept {
  switch (code) {
    case key::tab: return "Tab";
    case key::enter: return "Enter";
    case key::space: return "Space";
    case key::escape: return "Escape";
    case key::backspace: return "Backspace";
    case key::delete_key: return "Delete";
    case key::left: return "Left";
    case key::right: return "Right";
    case key::up: return "Up";
    case key::down: return "Down";
    case key::home: return "Home";
    case key::end: return "End";
    case key::page_up: return "PageUp";
    case key::page_down: return "PageDown";
    default: return {};
  }
}

}  // namespace shortcut_detail

// "Ctrl+Shift+S", "F5", "Alt+Left". Names are not case sensitive, spaces
// around a name are allowed, modifiers come in any order (Ctrl, Control, Shift,
// Alt, Option, Super, Meta, Win, Cmd). Exactly one key. Nothing is guessed: an
// empty text, an empty part ("Ctrl++S"), a repeated modifier, two keys, no key,
// or an unknown name gives no value.
[[nodiscard]] constexpr std::optional<chord> parse_chord(std::string_view text) noexcept {
  chord result;
  auto have_key = false;
  auto repeated = false;
  while (true) {
    auto const cut = text.find('+');
    auto const word = shortcut_detail::trim(text.substr(0, cut));
    if (word.empty()) {
      return std::nullopt;
    }
    if (!shortcut_detail::modifier_of(word, result.mods, repeated)) {
      auto const code = shortcut_detail::key_of(word);
      if (!code || have_key) {
        return std::nullopt;
      }
      result.code = *code;
      have_key = true;
    }
    if (repeated) {
      return std::nullopt;
    }
    if (cut == std::string_view::npos) {
      break;
    }
    text.remove_prefix(cut + 1);
  }
  if (!have_key) {
    return std::nullopt;
  }
  return result;
}

// The text of a chord for a person: modifiers in the order Ctrl, Alt, Shift,
// Super, then the key ("Ctrl+Shift+S"). `parse_chord` reads the portable text
// back. An invalid chord gives an empty text.
[[nodiscard]] MM_UI_INLINE std::string chord_text(chord const& value,
                                            modifier_names names = system_modifier_names());
#ifdef MM_UI_BODIES
MM_UI_INLINE std::string chord_text(chord const& value, modifier_names names) {
  if (!value.valid()) {
    return {};
  }
  std::string out;
  auto const add = [&out](std::string_view part) {
    out += part;
    out += '+';
  };
  if (value.mods.control) {
    add("Ctrl");
  }
  if (value.mods.alt) {
    add(names == modifier_names::mac ? "Option" : "Alt");
  }
  if (value.mods.shift) {
    add("Shift");
  }
  if (value.mods.super) {
    add(names == modifier_names::mac ? "Cmd" : (names == modifier_names::windows ? "Win" : "Super"));
  }
  auto const code = static_cast<int>(value.code);
  if (code >= static_cast<int>(key::a) && code <= static_cast<int>(key::z)) {
    out += static_cast<char>('A' + (code - static_cast<int>(key::a)));
  } else if (code >= static_cast<int>(key::d0) && code <= static_cast<int>(key::d9)) {
    out += static_cast<char>('0' + (code - static_cast<int>(key::d0)));
  } else if (code >= static_cast<int>(key::f1) && code <= static_cast<int>(key::f12)) {
    out += 'F';
    out += std::to_string(code - static_cast<int>(key::f1) + 1);
  } else {
    out += shortcut_detail::name_of(value.code);
  }
  return out;
}
#endif

}  // namespace mm::ui

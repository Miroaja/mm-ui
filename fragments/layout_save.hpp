#pragma once

// The text forms that keep the layout of a window between runs, with no
// context: pane positions and sizes (`mm-panes 1`) and a bundle of dock trees
// and panes (`mm-layout 1`). Pure, so tests and fuzzers can use them alone.
//
// Panes: a header line, then one line for each pane:
//   p <id hex> <x> <y> <width> <height> <z>
// A size of 0 means "the size of the options or the content". The torn flag is
// not saved: a card is a window of the session.
//
// Layout: a header line, then sections with a byte count, so that the text of a
// section can hold any line:
//   dock <space id hex> <bytes>\n<text of dock::save>\n
//   panes <bytes>\n<text of save_panes>\n
//
// Text that cannot be used is refused as a whole: a bad header or line, a
// version the code does not know, a number that is not finite, too many bytes
// or panes, a repeated section, a section that is cut short, a section with a
// bad text of its own. Inside what is accepted, an id of 0 is skipped, a
// repeated pane id keeps its first line, a negative size is 0, and numbers far
// out are brought into range.

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "dock.hpp"
#include "math.hpp"

namespace mm::ui::saved {

struct pane_record {
  std::uint64_t id{0};
  vec2 position{};
  vec2 size{};
  int z{0};
};

inline constexpr int panes_version = 1;
inline constexpr int layout_version = 1;
inline constexpr std::size_t max_bytes = 1U << 20U;
inline constexpr std::size_t max_panes = 4096U;
inline constexpr float max_extent = 1.0e6F;
inline constexpr int max_z = 1 << 28;

namespace detail {

using reader = dock::detail::loader;

MM_UI_INLINE void append_float(std::string& out, float value);
#ifdef MM_UI_BODIES
MM_UI_INLINE void append_float(std::string& out, float value) {
  char buffer[32];
  auto const done = std::to_chars(buffer, buffer + sizeof buffer, value);
  out.append(buffer, done.ptr);
}
#endif

MM_UI_INLINE void append_hex(std::string& out, std::uint64_t value);
#ifdef MM_UI_BODIES
MM_UI_INLINE void append_hex(std::string& out, std::uint64_t value) {
  char buffer[32];
  auto const done = std::to_chars(buffer, buffer + sizeof buffer, value, 16);
  out.append(buffer, done.ptr);
}
#endif

[[nodiscard]] MM_UI_INLINE bool header(std::string_view& row, std::string_view magic, int newest);
#ifdef MM_UI_BODIES
MM_UI_INLINE bool header(std::string_view& row, std::string_view magic, int newest) {
  auto const name = reader::word(row);
  auto const number = reader::word(row);
  auto const version = number ? reader::parse<int>(*number) : std::nullopt;
  return name && *name == magic && version && *version >= 1 && *version <= newest && !reader::word(row);
}
#endif

}  // namespace detail

[[nodiscard]] MM_UI_INLINE std::string save_panes(std::vector<pane_record> panes);
#ifdef MM_UI_BODIES
MM_UI_INLINE std::string save_panes(std::vector<pane_record> panes) {
  std::sort(panes.begin(), panes.end(), [](pane_record const& a, pane_record const& b) { return a.id < b.id; });
  std::string out = "mm-panes " + std::to_string(panes_version) + "\n";
  for (auto const& pane : panes) {
    out += "p ";
    detail::append_hex(out, pane.id);
    for (auto const value : {pane.position.x, pane.position.y, pane.size.x, pane.size.y}) {
      out += ' ';
      detail::append_float(out, value);
    }
    out += ' ' + std::to_string(pane.z) + '\n';
  }
  return out;
}
#endif

[[nodiscard]] MM_UI_INLINE std::optional<std::vector<pane_record>> load_panes(std::string_view text);
#ifdef MM_UI_BODIES
MM_UI_INLINE std::optional<std::vector<pane_record>> load_panes(std::string_view text) {
  if (text.size() > max_bytes) {
    return std::nullopt;
  }
  detail::reader in{text, 0U, 0U, {}, nullptr, false};
  auto head = in.line();
  if (!head || !detail::header(*head, "mm-panes", panes_version)) {
    return std::nullopt;
  }
  std::vector<pane_record> result;
  while (auto row = in.line()) {
    auto const kind = detail::reader::word(*row);
    if (!kind || *kind != "p") {
      return std::nullopt;
    }
    auto const id_word = detail::reader::word(*row);
    auto const id = id_word ? detail::reader::parse<std::uint64_t>(*id_word, 16) : std::nullopt;
    float values[4]{};
    for (auto& value : values) {
      auto const word = detail::reader::word(*row);
      auto const parsed = word ? detail::reader::parse_float(*word) : std::nullopt;
      if (!parsed) {
        return std::nullopt;
      }
      value = *parsed;
    }
    auto const z_word = detail::reader::word(*row);
    auto const z = z_word ? detail::reader::parse<long long>(*z_word) : std::nullopt;
    if (!id || !z || detail::reader::word(*row)) {
      return std::nullopt;
    }
    if (result.size() >= max_panes) {
      return std::nullopt;
    }
    if (*id == 0U || std::any_of(result.begin(), result.end(), [&](pane_record const& p) { return p.id == *id; })) {
      continue;
    }
    auto const clamp_position = [](float v) { return std::clamp(v, -max_extent, max_extent); };
    auto const clamp_size = [](float v) { return std::clamp(v, 0.0F, max_extent); };
    result.push_back({*id,
                      {clamp_position(values[0]), clamp_position(values[1])},
                      {clamp_size(values[2]), clamp_size(values[3])},
                      static_cast<int>(std::clamp<long long>(*z, -max_z, max_z))});
  }
  return result;
}
#endif

struct layout_bundle {
  std::vector<std::pair<std::uint64_t, dock::tree>> docks;
  std::optional<std::vector<pane_record>> panes;
};

// `docks`: the id of each space and its text from `dock::save`; `panes`: a text
// from `save_panes`.
[[nodiscard]] MM_UI_INLINE std::string save_layout(std::vector<std::pair<std::uint64_t, std::string>> docks,
                                             std::string const& panes);
#ifdef MM_UI_BODIES
MM_UI_INLINE std::string save_layout(
    std::vector<std::pair<std::uint64_t, std::string>> docks,
    std::string const& panes) {
  std::sort(docks.begin(), docks.end(), [](auto const& a, auto const& b) { return a.first < b.first; });
  std::string out = "mm-layout " + std::to_string(layout_version) + "\n";
  for (auto const& [id, body] : docks) {
    out += "dock ";
    detail::append_hex(out, id);
    out += ' ' + std::to_string(body.size()) + '\n' + body + '\n';
  }
  out += "panes " + std::to_string(panes.size()) + '\n' + panes + '\n';
  return out;
}
#endif

namespace detail {

struct section {
  std::string_view kind;
  std::uint64_t id{0};  // 0: the kind has no id
  std::string_view body;
};

// The sections of a text with a header line and sections of the form
// `<kind> [<id hex>] <bytes>\n<body>\n`. `kinds_with_id` say which kinds carry
// an id. Nothing is returned for a text that cannot be cut into sections.
[[nodiscard]] MM_UI_INLINE std::optional<std::vector<section>> sections(std::string_view text, std::string_view magic,
                                                                  int newest,
                                                                  std::initializer_list<std::string_view> kinds_with_id,
                                                                  std::initializer_list<std::string_view> kinds);
#ifdef MM_UI_BODIES
MM_UI_INLINE std::optional<std::vector<section>> sections(
    std::string_view text,
    std::string_view magic,
    int newest,
    std::initializer_list<std::string_view> kinds_with_id,
    std::initializer_list<std::string_view> kinds) {
  if (text.size() > max_bytes) {
    return std::nullopt;
  }
  auto const next_row = [&text](std::size_t& at) {
    auto end = text.find('\n', at);
    if (end == std::string_view::npos) {
      end = text.size();
    }
    auto row = text.substr(at, end - at);
    at = std::min(text.size(), end + 1U);
    while (!row.empty() && (row.back() == '\r' || row.back() == ' ' || row.back() == '\t')) {
      row.remove_suffix(1);
    }
    return row;
  };
  auto at = std::size_t{0};
  if (text.empty()) {
    return std::nullopt;
  }
  auto head = next_row(at);
  if (!header(head, magic, newest)) {
    return std::nullopt;
  }
  std::vector<section> result;
  while (at < text.size()) {
    auto row = next_row(at);
    if (row.empty()) {
      continue;
    }
    auto const kind = reader::word(row);
    if (!kind || std::find(kinds.begin(), kinds.end(), *kind) == kinds.end()) {
      return std::nullopt;
    }
    section entry{*kind, 0U, {}};
    if (std::find(kinds_with_id.begin(), kinds_with_id.end(), *kind) != kinds_with_id.end()) {
      auto const id_word = reader::word(row);
      auto const id = id_word ? reader::parse<std::uint64_t>(*id_word, 16) : std::nullopt;
      if (!id || *id == 0U) {
        return std::nullopt;
      }
      entry.id = *id;
    }
    auto const count_word = reader::word(row);
    auto const count = count_word ? reader::parse<std::size_t>(*count_word) : std::nullopt;
    if (!count || reader::word(row) || *count > text.size() - at) {
      return std::nullopt;
    }
    entry.body = text.substr(at, *count);
    at += *count;
    if (at < text.size() && text[at] == '\n') {
      ++at;
    }
    result.push_back(entry);
  }
  return result;
}
#endif

}  // namespace detail

[[nodiscard]] MM_UI_INLINE std::optional<layout_bundle> load_layout(std::string_view text);
#ifdef MM_UI_BODIES
MM_UI_INLINE std::optional<layout_bundle> load_layout(std::string_view text) {
  auto const parts = detail::sections(text, "mm-layout", layout_version, {"dock"}, {"dock", "panes"});
  if (!parts) {
    return std::nullopt;
  }
  layout_bundle result;
  for (auto const& part : *parts) {
    if (part.kind == "dock") {
      if (std::any_of(result.docks.begin(), result.docks.end(), [&](auto const& d) { return d.first == part.id; })) {
        return std::nullopt;
      }
      auto tree = dock::load(part.body);
      if (!tree) {
        return std::nullopt;
      }
      result.docks.emplace_back(part.id, std::move(*tree));
    } else {
      if (result.panes) {
        return std::nullopt;
      }
      auto panes = load_panes(part.body);
      if (!panes) {
        return std::nullopt;
      }
      result.panes = std::move(*panes);
    }
  }
  return result;
}
#endif

// The layouts of several windows in one text (`mm-layouts 1`), by the key of
// the window: `window <key hex> <bytes>\n<text of save_layout>\n`. The loader
// returns the texts of the windows, each checked by `load_layout`; one bad
// text, or a repeated key, refuses the whole.
inline constexpr int windows_version = 1;

[[nodiscard]] MM_UI_INLINE std::string save_windows(std::vector<std::pair<std::uint64_t, std::string>> windows);
#ifdef MM_UI_BODIES
MM_UI_INLINE std::string save_windows(std::vector<std::pair<std::uint64_t, std::string>> windows) {
  std::sort(windows.begin(), windows.end(), [](auto const& a, auto const& b) { return a.first < b.first; });
  std::string out = "mm-layouts " + std::to_string(windows_version) + "\n";
  for (auto const& [key, body] : windows) {
    out += "window ";
    detail::append_hex(out, key);
    out += ' ' + std::to_string(body.size()) + '\n' + body + '\n';
  }
  return out;
}
#endif

[[nodiscard]] MM_UI_INLINE std::optional<std::vector<std::pair<std::uint64_t, std::string>>> load_windows(
  std::string_view text);
#ifdef MM_UI_BODIES
MM_UI_INLINE std::optional<std::vector<std::pair<std::uint64_t, std::string>>> load_windows(
    std::string_view text) {
  auto const parts = detail::sections(text, "mm-layouts", windows_version, {"window"}, {"window"});
  if (!parts) {
    return std::nullopt;
  }
  std::vector<std::pair<std::uint64_t, std::string>> result;
  for (auto const& part : *parts) {
    if (std::any_of(result.begin(), result.end(), [&](auto const& w) { return w.first == part.id; }) ||
        !load_layout(part.body)) {
      return std::nullopt;
    }
    result.emplace_back(part.id, std::string{part.body});
  }
  return result;
}
#endif

}  // namespace mm::ui::saved

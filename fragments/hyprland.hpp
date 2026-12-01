#pragma once

// Hyprland hints for mm::ui windows (what SDL cannot do portably: see CLAUDE.md). Opt-in glue, used by ui_gui.hpp only
// when Hyprland is running (HYPRLAND_INSTANCE_SIGNATURE is set).
//
// A Wayland client cannot ask a tiling compositor to float a window, or to
// draw no border around it. Hyprland has an IPC socket for that. The
// functions here find the window by process id and title, and send
// two kinds of hints:
//   float:  the window floats.
//   card:   no border and no shadow of the compositor. The window is a card
//           (a rounded element on a transparent window), and a rectangle
//           around it would show.
// Every function fails quietly: without Hyprland nothing happens.

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace mm::ui::hyprland {

struct client {
  std::string address;
  std::string title;
  long pid{0};
  bool floating{false};
};

[[nodiscard]] inline bool available() {
  return std::getenv("HYPRLAND_INSTANCE_SIGNATURE") != nullptr &&
         std::getenv("XDG_RUNTIME_DIR") != nullptr;
}

// One request on the socket, and the whole reply. Empty on failure.
[[nodiscard]] inline std::string request(std::string_view message) {
  if (!available()) {
    return {};
  }
  auto const path = std::string{std::getenv("XDG_RUNTIME_DIR")} + "/hypr/" +
                    std::getenv("HYPRLAND_INSTANCE_SIGNATURE") + "/.socket.sock";
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  if (path.size() >= sizeof(address.sun_path)) {
    return {};
  }
  std::memcpy(address.sun_path, path.c_str(), path.size() + 1U);
  auto const fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
  if (fd < 0) {
    return {};
  }
  timeval timeout{1, 0};
  ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
  ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
  std::string reply;
  if (::connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0 &&
      ::send(fd, message.data(), message.size(), 0) == static_cast<ssize_t>(message.size())) {
    ::shutdown(fd, SHUT_WR);
    char buffer[4096];
    for (;;) {
      auto const got = ::recv(fd, buffer, sizeof(buffer), 0);
      if (got <= 0) {
        break;
      }
      reply.append(buffer, static_cast<std::size_t>(got));
    }
  }
  ::close(fd);
  return reply;
}

namespace detail {

// The top-level objects of a JSON array, as text. Strings are skipped.
[[nodiscard]] MM_UI_INLINE std::vector<std::string_view> objects(std::string_view json);
#ifdef MM_UI_BODIES
MM_UI_INLINE std::vector<std::string_view> objects(std::string_view json) {
  std::vector<std::string_view> result;
  auto depth = 0;
  auto start = std::size_t{0};
  auto in_string = false;
  for (std::size_t i = 0; i < json.size(); ++i) {
    auto const ch = json[i];
    if (in_string) {
      if (ch == '\\') {
        ++i;
      } else if (ch == '"') {
        in_string = false;
      }
      continue;
    }
    if (ch == '"') {
      in_string = true;
    } else if (ch == '{') {
      if (depth++ == 0) {
        start = i;
      }
    } else if (ch == '}') {
      if (--depth == 0) {
        result.push_back(json.substr(start, i - start + 1U));
      }
    }
  }
  return result;
}
#endif

// The text after `"key":` in an object, or empty.
[[nodiscard]] MM_UI_INLINE std::string_view value_of(std::string_view object, std::string_view key);
#ifdef MM_UI_BODIES
MM_UI_INLINE std::string_view value_of(std::string_view object, std::string_view key) {
  auto const needle = std::string{"\""} + std::string{key} + "\":";
  auto const found = object.find(needle);
  if (found == std::string_view::npos) {
    return {};
  }
  auto rest = object.substr(found + needle.size());
  while (!rest.empty() && rest.front() == ' ') {
    rest.remove_prefix(1);
  }
  return rest;
}
#endif

[[nodiscard]] MM_UI_INLINE std::string string_of(std::string_view object, std::string_view key);
#ifdef MM_UI_BODIES
MM_UI_INLINE std::string string_of(std::string_view object, std::string_view key) {
  auto rest = value_of(object, key);
  if (rest.empty() || rest.front() != '"') {
    return {};
  }
  std::string text;
  for (std::size_t i = 1; i < rest.size(); ++i) {
    if (rest[i] == '\\' && i + 1U < rest.size()) {
      text.push_back(rest[++i]);
    } else if (rest[i] == '"') {
      break;
    } else {
      text.push_back(rest[i]);
    }
  }
  return text;
}
#endif

}  // namespace detail

// The windows of a process, from the reply of `j/clients`.
[[nodiscard]] MM_UI_INLINE std::vector<client> parse_clients(std::string_view json, long pid);
#ifdef MM_UI_BODIES
MM_UI_INLINE std::vector<client> parse_clients(std::string_view json, long pid) {
  std::vector<client> result;
  for (auto const object : detail::objects(json)) {
    auto const number = detail::value_of(object, "pid");
    if (number.empty() || std::strtol(std::string{number.substr(0, 20)}.c_str(), nullptr, 10) != pid) {
      continue;
    }
    client c;
    c.pid = pid;
    c.address = detail::string_of(object, "address");
    c.title = detail::string_of(object, "title");
    c.floating = detail::value_of(object, "floating").starts_with("true");
    result.push_back(std::move(c));
  }
  return result;
}
#endif

// Addresses already hinted for a window of this process. Two windows with
// the same title each get their own client.
[[nodiscard]] MM_UI_INLINE std::vector<std::string>& claimed();
#ifdef MM_UI_BODIES
MM_UI_INLINE std::vector<std::string>& claimed() {
  static std::vector<std::string> addresses;
  return addresses;
}
#endif

MM_UI_INLINE void release(std::string_view address);
#ifdef MM_UI_BODIES
MM_UI_INLINE void release(std::string_view address) {
  std::erase(claimed(), std::string{address});
}
#endif

// The client for a window with this title: of this process, with this
// title, and not taken by another window. The compositor lists clients in
// the order they were mapped, so equal titles are given out in that order.
[[nodiscard]] MM_UI_INLINE std::optional<client> pick(std::vector<client> const& clients, long pid,
                                                std::string_view title,
                                                std::vector<std::string> const& taken);
#ifdef MM_UI_BODIES
MM_UI_INLINE std::optional<client> pick(
    std::vector<client> const& clients,
    long pid,
    std::string_view title,
    std::vector<std::string> const& taken) {
  for (auto const& c : clients) {
    if (c.pid == pid && c.title == title && std::find(taken.begin(), taken.end(), c.address) == taken.end()) {
      return c;
    }
  }
  return std::nullopt;
}
#endif

// When to ask the compositor again, on a time basis (seconds, any clock the
// caller keeps). It starts after the first presented frame: the first try is
// at once, then the wait doubles from 0.05 s to 0.5 s, and it gives up
// `limit` seconds after the start. A success ends it.
class retry_timer {
public:
  static constexpr double first_wait = 0.05;
  static constexpr double longest_wait = 0.5;
  static constexpr double limit = 10.0;

  [[nodiscard]] bool started() const noexcept { return _started; }
  [[nodiscard]] bool finished() const noexcept { return _finished; }

  void start(double now) noexcept;

  // True when a try is due now.
  [[nodiscard]] bool due(double now) const noexcept;

  // Seconds until the next try, or a negative number when nothing is waiting.
  [[nodiscard]] double wait(double now) const noexcept;

  void failed(double now) noexcept;

  void succeeded() noexcept { _finished = true; }

private:
  bool _started{false};
  bool _finished{false};
  double _begin{0.0};
  double _next{0.0};
  double _wait{first_wait};
};

#ifdef MM_UI_BODIES
MM_UI_INLINE void retry_timer::start(double now) noexcept {
  if (!_started) {
    _started = true;
    _begin = now;
    _next = now;
  }
}

MM_UI_INLINE bool retry_timer::due(double now) const noexcept {
  return _started && !_finished && now >= _next;
}

MM_UI_INLINE double retry_timer::wait(double now) const noexcept {
  return !_started || _finished ? -1.0 : std::max(0.0, _next - now);
}

MM_UI_INLINE void retry_timer::failed(double now) noexcept {
  if (now - _begin >= limit) {
    _finished = true;
    return;
  }
  _next = now + _wait;
  _wait = std::min(_wait * 2.0, longest_wait);
}
#endif

MM_UI_INLINE void dispatch(std::string const& code);
#ifdef MM_UI_BODIES
MM_UI_INLINE void dispatch(std::string const& code) { (void)request("/dispatch " + code); }
#endif

MM_UI_INLINE void float_window(client const& c);
#ifdef MM_UI_BODIES
MM_UI_INLINE void float_window(client const& c) {
  dispatch("hl.dsp.window.float({ action = \"enable\", window = \"address:" + c.address + "\" })");
}
#endif

// Hyprland picks its own size when it floats a mapped window and ignores the size
// a client asks for: used once, to give a floated fit window its size back. Logical pixels.
MM_UI_INLINE void resize_window(std::string const& address, int width, int height);
#ifdef MM_UI_BODIES
MM_UI_INLINE void resize_window(std::string const& address, int width, int height) {
  if (address.empty()) {
    return;
  }
  dispatch("hl.dsp.window.resize({ x = " + std::to_string(width) + ", y = " + std::to_string(height) +
           ", window = \"address:" + address + "\" })");
}
#endif

// No border, no shadow, and the window rounded like the element it is: the
// compositor blurs and clips the window by its own rounding (its default is
// not ours), so with a smaller one the blur shows in the corners outside the
// element's arc. `radius` is in logical pixels.
MM_UI_INLINE void make_card(client const& c, float radius);
#ifdef MM_UI_BODIES
MM_UI_INLINE void make_card(client const& c, float radius) {
  auto const rounding = std::to_string(static_cast<int>(radius + 0.5F));
  for (auto const& [prop, value] : {std::pair<char const*, std::string>{"border_size", "0"},
                                    {"no_shadow", "1"},
                                    {"rounding", rounding}}) {
    dispatch(std::string{"hl.dsp.window.set_prop({ prop = \""} + prop + "\", value = \"" + value +
             "\", window = \"address:" + c.address + "\" })");
  }
}
#endif

// Applies the hints to the window of this process with this title. Returns
// its address when the window was found (so the caller can stop asking), and
// the address stays claimed until release().
MM_UI_INLINE std::optional<std::string> hint(std::string_view title, bool want_float, bool card,
                                       float card_radius = 10.0F);
#ifdef MM_UI_BODIES
MM_UI_INLINE std::optional<std::string> hint(
    std::string_view title,
    bool want_float,
    bool card,
    float card_radius) {
  auto const pid = static_cast<long>(::getpid());
  auto found = pick(parse_clients(request("j/clients"), pid), pid, title, claimed());
  if (!found) {
    return std::nullopt;
  }
  claimed().push_back(found->address);
  if (want_float && !found->floating) {
    float_window(*found);
  }
  if (card) {
    make_card(*found, card_radius);
  }
  return found->address;
}
#endif

}  // namespace mm::ui::hyprland

#pragma once

// Layer surfaces (wlr-layer-shell): bars, panels, launchers, overlays. Opt-in
// (MM_UI_LAYER, needs libwayland-client). A layer surface is an SDL window with
// a custom Wayland role (SDL_PROP_WINDOW_CREATE_WAYLAND_SURFACE_ROLE_CUSTOM_BOOLEAN):
// SDL keeps the input, the scale and the Vulkan surface, and we give its
// wl_surface the layer role. The two protocol interfaces are written by hand
// below, so no xml and no generated code are needed. The listeners run on the
// default queue of SDL's display, inside its event pump.

#include <SDL3/SDL.h>
#include <wayland-client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "math.hpp"

namespace mm::ui {

enum class layer_level : std::uint8_t { background, bottom, top, overlay };
enum class keyboard_mode : std::uint8_t { none, exclusive, on_demand };

// Where the surface takes the pointer. `all`: everywhere. `nodes`: only where
// a node blocks or takes it (a popup layer that covers the output). `none`:
// nowhere (an indicator that the pointer goes through).
enum class input_mode : std::uint8_t { all, nodes, none };

enum class edge : std::uint8_t { none = 0, top = 1, bottom = 2, left = 4, right = 8 };

[[nodiscard]] constexpr edge operator|(edge a, edge b) noexcept {
  return static_cast<edge>(static_cast<std::uint8_t>(a) | static_cast<std::uint8_t>(b));
}

[[nodiscard]] constexpr bool has_edge(edge set, edge bit) noexcept {
  return (static_cast<std::uint8_t>(set) & static_cast<std::uint8_t>(bit)) != 0U;
}

struct layer_options {
  layer_level level{layer_level::top};
  // The edges it sticks to. A surface anchored to both edges of an axis is
  // stretched along it; with one or none it keeps its size.
  edge anchor{edge::top | edge::left | edge::right};
  // Logical units. Zero on an axis: stretched when both edges of the axis are
  // anchored, else as big as the content.
  vec2 size{};
  edges margin{};
  // More than zero: other windows keep that much away from the anchored edge.
  // Zero: none. -1: the surface ignores the zones of the others.
  float exclusive_zone{0.0F};
  // The zone is the size of the surface across its edge (the height of a bar
  // anchored to the top or the bottom, the width of one on a side), also when
  // the content changes it. `exclusive_zone` is then not used.
  bool exclusive_auto{false};
  keyboard_mode keyboard{keyboard_mode::none};
  input_mode input{input_mode::all};
  // False: the surface slides off its edge (the margin of the edge it sticks to
  // goes down by its size, with the spring of the layout), its exclusive zone
  // goes down with it, and it takes no pointer. True: it slides back. A surface
  // that sticks to no single edge only changes at once. It starts as it is
  // declared the first time (no slide at creation).
  bool visible{true};
  // The output: the name of its display as SDL gives it (the description of
  // the output, for example "Headless output 3"), or else its index in the list
  // of displays of SDL. No value for both: the compositor chooses.
  std::optional<std::string> output_name{};
  std::optional<std::uint32_t> output{};
  std::string name_space{"mm-ui"};  // a compositor rule can match it
  // The glass of the panels in this surface. `blur` is `theme.panel_blur` for
  // the body: the compositor blurs what is behind the surface (inside the
  // surface nothing is behind a panel), so its mode is always `compositor`.
  // `panel_opacity` is `theme.panel_opacity` (the default 0.86 hides most of the
  // blur). The body may still change the theme. Needs a compositor with
  // ext-background-effect-v1 that can blur; else the panels are only see-through.
  std::optional<blur_style> blur{};
  std::optional<float> panel_opacity{};
  // Set to false when the compositor closes the surface (the output went away).
  bool* open{nullptr};
};

namespace layer {

// What a layer surface puts in the theme before its body runs.
MM_UI_INLINE void apply_glass(theme& t, layer_options const& options);
#ifdef MM_UI_BODIES
MM_UI_INLINE void apply_glass(theme& t, layer_options const& options) {
  if (options.blur) {
    auto glass = *options.blur;
    glass.mode = blur_mode::compositor;
    t.panel_blur = glass;
  }
  if (options.panel_opacity && std::isfinite(*options.panel_opacity)) {
    t.panel_opacity = std::clamp(*options.panel_opacity, 0.0F, 1.0F);
  }
}
#endif

// The edge a surface slides off: the one it sticks to when it does not stick
// to the opposite one (a bar on the top and the sides slides off the top).
// Vertical before horizontal. `none`: it has no single edge.
[[nodiscard]] constexpr edge slide_edge(edge anchor) noexcept {
  auto const top = has_edge(anchor, edge::top);
  auto const bottom = has_edge(anchor, edge::bottom);
  auto const left = has_edge(anchor, edge::left);
  auto const right = has_edge(anchor, edge::right);
  if (top != bottom) {
    return top ? edge::top : edge::bottom;
  }
  if (left != right) {
    return left ? edge::left : edge::right;
  }
  return edge::none;
}

// The margin of a surface that is `shown` (1: in place, 0: off the screen): the
// margin of the slide edge goes down by the size across that edge.
[[nodiscard]] constexpr edges slid_margin(edges margin, edge anchor, std::array<std::uint32_t, 2> size,
                                          float shown) noexcept {
  auto const hidden = 1.0F - std::clamp(shown, 0.0F, 1.0F);
  switch (slide_edge(anchor)) {
    case edge::top: margin.top -= static_cast<float>(size[1]) * hidden; break;
    case edge::bottom: margin.bottom -= static_cast<float>(size[1]) * hidden; break;
    case edge::left: margin.left -= static_cast<float>(size[0]) * hidden; break;
    case edge::right: margin.right -= static_cast<float>(size[0]) * hidden; break;
    case edge::none: break;
  }
  return margin;
}

// The zone for `exclusive_auto`: the size across the edge the surface sticks
// to. Zero when it does not stick to exactly one edge, or has no size yet.
[[nodiscard]] constexpr float auto_zone(edge anchor, std::array<std::uint32_t, 2> size) noexcept {
  auto const top = has_edge(anchor, edge::top);
  auto const bottom = has_edge(anchor, edge::bottom);
  auto const left = has_edge(anchor, edge::left);
  auto const right = has_edge(anchor, edge::right);
  if (top != bottom && left == right) {
    return static_cast<float>(size[1]);
  }
  if (left != right && top == bottom) {
    return static_cast<float>(size[0]);
  }
  return 0.0F;
}

// The size to ask for, per axis (width, height). Zero means "stretch", which
// the protocol allows only when both edges of that axis are anchored.
[[nodiscard]] MM_UI_INLINE std::array<std::uint32_t, 2> request_size(layer_options const& options, vec2 content) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE std::array<std::uint32_t, 2> request_size(layer_options const& options, vec2 content) noexcept {
  auto const axis_size = [](float given, float needed, bool stretched) -> std::uint32_t {
    if (given > 0.0F) {
      return static_cast<std::uint32_t>(std::ceil(given));
    }
    if (stretched) {
      return 0U;
    }
    return static_cast<std::uint32_t>(std::max(1.0F, std::ceil(needed)));
  };
  return {axis_size(options.size.x, content.x, has_edge(options.anchor, edge::left) && has_edge(options.anchor, edge::right)),
          axis_size(options.size.y, content.y, has_edge(options.anchor, edge::top) && has_edge(options.anchor, edge::bottom))};
}
#endif

struct int_rect {
  int x{0};
  int y{0};
  int w{0};
  int h{0};
  [[nodiscard]] bool operator==(int_rect const&) const noexcept = default;
};

// The rectangles of an input region: each rounded outward, cut to the
// surface, empty ones dropped.
[[nodiscard]] MM_UI_INLINE std::vector<int_rect> region_of(std::span<rect const> rects, vec2 size);
// The same with rounded corners: a rectangle with radius r becomes a middle
// block and one row per pixel on the top and the bottom, each row inset by what
// the corner circle cuts (rounded up, so the region stays inside the shape).
// `radii` may be shorter than `rects`; a missing radius is 0.
[[nodiscard]] MM_UI_INLINE std::vector<int_rect> rounded_region_of(std::span<rect const> rects,
                                                                    std::span<float const> radii, vec2 size);
#ifdef MM_UI_BODIES
MM_UI_INLINE std::vector<int_rect> rounded_region_of(std::span<rect const> rects, std::span<float const> radii,
                                                      vec2 size) {
  std::vector<int_rect> out;
  for (std::size_t i = 0; i < rects.size(); ++i) {
    auto const radius = i < radii.size() && std::isfinite(radii[i]) ? std::max(0.0F, radii[i]) : 0.0F;
    auto const box = region_of(std::span<rect const>{&rects[i], 1U}, size);
    if (box.empty()) {
      continue;
    }
    auto const b = box.front();
    auto const rows = std::min(static_cast<int>(std::ceil(radius)), b.h / 2);
    if (rows <= 0) {
      out.push_back(b);
      continue;
    }
    auto const r = static_cast<double>(radius);
    for (int row = 0; row < rows; ++row) {
      auto const dy = r - (static_cast<double>(row) + 0.5);
      auto const cut = r - std::sqrt(std::max(0.0, r * r - dy * dy));
      auto const inset = std::min(static_cast<int>(std::ceil(cut)), b.w / 2);
      if (b.w - 2 * inset <= 0) {
        continue;
      }
      out.push_back({b.x + inset, b.y + row, b.w - 2 * inset, 1});
      out.push_back({b.x + inset, b.y + b.h - 1 - row, b.w - 2 * inset, 1});
    }
    if (b.h - 2 * rows > 0) {
      out.push_back({b.x, b.y + rows, b.w, b.h - 2 * rows});
    }
  }
  return out;
}
#endif

#ifdef MM_UI_BODIES
MM_UI_INLINE std::vector<int_rect> region_of(std::span<rect const> rects, vec2 size) {
  std::vector<int_rect> out;
  auto const width = static_cast<int>(std::ceil(size.x));
  auto const height = static_cast<int>(std::ceil(size.y));
  for (auto const& r : rects) {
    if (!(r.w > 0.0F) || !(r.h > 0.0F)) {
      continue;
    }
    auto const x0 = std::max(0, static_cast<int>(std::floor(r.x)));
    auto const y0 = std::max(0, static_cast<int>(std::floor(r.y)));
    auto const x1 = std::min(width, static_cast<int>(std::ceil(r.x + r.w)));
    auto const y1 = std::min(height, static_cast<int>(std::ceil(r.y + r.h)));
    if (x1 > x0 && y1 > y0) {
      out.push_back({x0, y0, x1 - x0, y1 - y0});
    }
  }
  return out;
}
#endif

namespace detail {

// zwlr_layer_shell_v1 and zwlr_layer_surface_v1, version 4 (on_demand keyboard).
struct interfaces_type {
  static constexpr std::uint32_t version = 4;
  wl_interface shell{};
  wl_interface surface{};
  wl_message shell_requests[2]{};
  wl_message surface_requests[10]{};
  wl_message surface_events[2]{};
  wl_interface const* get_types[5]{};
  wl_interface const* no_types[4]{};

  interfaces_type();
};

#ifdef MM_UI_BODIES
MM_UI_INLINE interfaces_type::interfaces_type() {
  get_types[0] = &surface;
  get_types[1] = &wl_surface_interface;
  get_types[2] = &wl_output_interface;
  shell_requests[0] = {"get_layer_surface", "no?ous", get_types};
  shell_requests[1] = {"destroy", "3", no_types};
  shell = {"zwlr_layer_shell_v1", static_cast<int>(version), 2, shell_requests, 0, nullptr};
  surface_requests[0] = {"set_size", "uu", no_types};
  surface_requests[1] = {"set_anchor", "u", no_types};
  surface_requests[2] = {"set_exclusive_zone", "i", no_types};
  surface_requests[3] = {"set_margin", "iiii", no_types};
  surface_requests[4] = {"set_keyboard_interactivity", "u", no_types};
  surface_requests[5] = {"get_popup", "o", no_types};
  surface_requests[6] = {"ack_configure", "u", no_types};
  surface_requests[7] = {"destroy", "", no_types};
  surface_requests[8] = {"set_layer", "2u", no_types};
  surface_requests[9] = {"set_exclusive_edge", "5u", no_types};
  surface_events[0] = {"configure", "uuu", no_types};
  surface_events[1] = {"closed", "", no_types};
  surface = {"zwlr_layer_surface_v1", static_cast<int>(version), 10, surface_requests, 2, surface_events};
}
#endif

[[nodiscard]] inline interfaces_type const& interfaces() {
  static interfaces_type const value;
  return value;
}

// ext_background_effect_manager_v1 and ext_background_effect_surface_v1,
// version 1: the compositor blurs what is behind a region of the surface.
struct effect_interfaces_type {
  wl_interface manager{};
  wl_interface surface{};
  wl_message manager_requests[2]{};
  wl_message manager_events[1]{};
  wl_message surface_requests[2]{};
  wl_interface const* get_types[2]{};
  wl_interface const* region_types[1]{};
  wl_interface const* no_types[1]{};

  effect_interfaces_type();
};

#ifdef MM_UI_BODIES
MM_UI_INLINE effect_interfaces_type::effect_interfaces_type() {
  get_types[0] = &surface;
  get_types[1] = &wl_surface_interface;
  region_types[0] = &wl_region_interface;
  manager_requests[0] = {"destroy", "", no_types};
  manager_requests[1] = {"get_background_effect", "no", get_types};
  manager_events[0] = {"capabilities", "u", no_types};
  manager = {"ext_background_effect_manager_v1", 1, 2, manager_requests, 1, manager_events};
  surface_requests[0] = {"destroy", "", no_types};
  surface_requests[1] = {"set_blur_region", "?o", region_types};
  surface = {"ext_background_effect_surface_v1", 1, 2, surface_requests, 0, nullptr};
}
#endif

[[nodiscard]] inline effect_interfaces_type const& effect_interfaces() {
  static effect_interfaces_type const value;
  return value;
}

// Opcodes. The shell has two requests, the surface ten.
enum request : std::uint32_t {
  get_layer_surface = 0,
  shell_destroy = 1,
  set_size = 0,
  set_anchor = 1,
  set_exclusive_zone = 2,
  set_margin = 3,
  set_keyboard_interactivity = 4,
  ack_configure = 6,
  destroy = 7,
  set_layer = 8,
};

MM_UI_INLINE void wake_loop();
#ifdef MM_UI_BODIES
MM_UI_INLINE void wake_loop() {
  SDL_Event wake{};
  wake.type = SDL_EVENT_USER;
  SDL_PushEvent(&wake);
}
#endif

// ext_session_lock_manager_v1, ext_session_lock_v1 and ext_session_lock_surface_v1,
// version 1.
struct lock_interfaces_type {
  wl_interface manager{};
  wl_interface lock{};
  wl_interface surface{};
  wl_message manager_requests[2]{};
  wl_message lock_requests[3]{};
  wl_message lock_events[2]{};
  wl_message surface_requests[2]{};
  wl_message surface_events[1]{};
  wl_interface const* lock_types[1]{};
  wl_interface const* get_types[3]{};
  wl_interface const* no_types[3]{};

  lock_interfaces_type();
};

#ifdef MM_UI_BODIES
MM_UI_INLINE lock_interfaces_type::lock_interfaces_type() {
  lock_types[0] = &lock;
  get_types[0] = &surface;
  get_types[1] = &wl_surface_interface;
  get_types[2] = &wl_output_interface;
  manager_requests[0] = {"destroy", "", no_types};
  manager_requests[1] = {"lock", "n", lock_types};
  manager = {"ext_session_lock_manager_v1", 1, 2, manager_requests, 0, nullptr};
  lock_requests[0] = {"destroy", "", no_types};
  lock_requests[1] = {"get_lock_surface", "noo", get_types};
  lock_requests[2] = {"unlock_and_destroy", "", no_types};
  lock_events[0] = {"locked", "", no_types};
  lock_events[1] = {"finished", "", no_types};
  lock = {"ext_session_lock_v1", 1, 3, lock_requests, 2, lock_events};
  surface_requests[0] = {"destroy", "", no_types};
  surface_requests[1] = {"ack_configure", "u", no_types};
  surface_events[0] = {"configure", "uuu", no_types};
  surface = {"ext_session_lock_surface_v1", 1, 2, surface_requests, 1, surface_events};
}
#endif

[[nodiscard]] inline lock_interfaces_type const& lock_interfaces() {
  static lock_interfaces_type const value;
  return value;
}

}  // namespace detail

}  // namespace layer

// The globals of the compositor that layer surfaces need, bound once on the
// display of SDL.
class layer_host {
public:
  layer_host(layer_host const&) = delete;
  layer_host& operator=(layer_host const&) = delete;

  ~layer_host();

  // Null when SDL is not on Wayland or the compositor has no layer shell.
  [[nodiscard]] static std::unique_ptr<layer_host> create();

  [[nodiscard]] wl_display* display() const noexcept { return _display; }
  [[nodiscard]] wl_proxy* shell() const noexcept { return _shell; }
  [[nodiscard]] wl_compositor* compositor() const noexcept { return _compositor; }
  [[nodiscard]] std::uint32_t version() const noexcept { return _shell_version; }
  // The compositor blurs behind a region (ext-background-effect-v1), if it says it can.
  [[nodiscard]] wl_proxy* effects() const noexcept { return _blur_capable ? _effects : nullptr; }
  [[nodiscard]] wl_proxy* lock_manager() const noexcept { return _lock_manager; }

private:
  layer_host() = default;

  static void _on_global(void* data, wl_registry* registry, std::uint32_t name, char const* interface,
                         std::uint32_t version);
  static void _on_remove(void*, wl_registry*, std::uint32_t) {}
  static void _on_capabilities(void* data, wl_proxy*, std::uint32_t flags);

  wl_display* _display{nullptr};
  wl_proxy* _shell{nullptr};
  wl_compositor* _compositor{nullptr};
  wl_proxy* _effects{nullptr};
  wl_proxy* _lock_manager{nullptr};
  bool _blur_capable{false};
  std::uint32_t _shell_version{0};
};

#ifdef MM_UI_BODIES
MM_UI_INLINE layer_host::~layer_host() {
  if (_shell != nullptr) {
    wl_proxy_marshal_flags(_shell, layer::detail::request::shell_destroy, nullptr, wl_proxy_get_version(_shell),
                           WL_MARSHAL_FLAG_DESTROY);
  }
  if (_effects != nullptr) {
    wl_proxy_marshal_flags(_effects, 0, nullptr, wl_proxy_get_version(_effects), WL_MARSHAL_FLAG_DESTROY);
  }
  if (_lock_manager != nullptr) {
    wl_proxy_marshal_flags(_lock_manager, 0, nullptr, wl_proxy_get_version(_lock_manager), WL_MARSHAL_FLAG_DESTROY);
  }
  if (_compositor != nullptr) {
    wl_compositor_destroy(_compositor);
  }
}

MM_UI_INLINE auto layer_host::create() -> std::unique_ptr<layer_host> {
  auto* const display = static_cast<wl_display*>(
    SDL_GetPointerProperty(SDL_GetGlobalProperties(), SDL_PROP_GLOBAL_VIDEO_WAYLAND_WL_DISPLAY_POINTER, nullptr));
  if (display == nullptr) {
    return nullptr;
  }
  auto host = std::unique_ptr<layer_host>{new layer_host};
  host->_display = display;
  auto* const registry = wl_display_get_registry(display);
  static wl_registry_listener const listener{&layer_host::_on_global, &layer_host::_on_remove};
  wl_registry_add_listener(registry, &listener, host.get());
  wl_display_roundtrip(display);
  wl_registry_destroy(registry);
  if (host->_shell == nullptr || host->_compositor == nullptr) {
    return nullptr;
  }
  if (host->_effects != nullptr) {
    wl_display_roundtrip(display);  // the capabilities come after the bind
  }
  return host;
}

MM_UI_INLINE void layer_host::_on_global(
    void* data,
    wl_registry* registry,
    std::uint32_t name,
    char const* interface,
    std::uint32_t version) {
  auto& self = *static_cast<layer_host*>(data);
  if (std::strcmp(interface, "zwlr_layer_shell_v1") == 0) {
    self._shell_version = std::min(version, layer::detail::interfaces_type::version);
    self._shell = static_cast<wl_proxy*>(
      wl_registry_bind(registry, name, &layer::detail::interfaces().shell, self._shell_version));
  } else if (std::strcmp(interface, "ext_session_lock_manager_v1") == 0) {
    self._lock_manager = static_cast<wl_proxy*>(
      wl_registry_bind(registry, name, &layer::detail::lock_interfaces().manager, 1));
  } else if (std::strcmp(interface, "ext_background_effect_manager_v1") == 0) {
    self._effects = static_cast<wl_proxy*>(
      wl_registry_bind(registry, name, &layer::detail::effect_interfaces().manager, 1));
    static void (*const listener[1])(void) = {reinterpret_cast<void (*)(void)>(&layer_host::_on_capabilities)};
    wl_proxy_add_listener(self._effects, const_cast<void (**)(void)>(listener), &self);
  } else if (std::strcmp(interface, "wl_compositor") == 0) {
    self._compositor = static_cast<wl_compositor*>(
      wl_registry_bind(registry, name, &wl_compositor_interface, std::min(version, 4U)));
  }
}

MM_UI_INLINE void layer_host::_on_capabilities(void* data, wl_proxy*, std::uint32_t flags) {
  static_cast<layer_host*>(data)->_blur_capable = (flags & 1U) != 0U;
}
#endif

// One layer surface on the wl_surface of an SDL window.
class layer_surface {
public:
  layer_surface(layer_surface const&) = delete;
  layer_surface& operator=(layer_surface const&) = delete;

  ~layer_surface();

  // Gives the surface the layer role and waits for the first configure.
  // `width` and `height` are the requested size (0: stretch). Null on failure.
  [[nodiscard]] static std::unique_ptr<layer_surface> create(layer_host& host, wl_surface* surface, wl_output* output,
                                                             layer_options const& options,
                                                             std::array<std::uint32_t, 2> size);

  void set_size(std::uint32_t width, std::uint32_t height);
  void set_anchor(edge anchor);
  void set_level(layer_level level);
  void set_exclusive_zone(float zone);
  void set_margin(edges margin);
  void set_keyboard(keyboard_mode mode);

  // The size of the last configure, once, or nothing. The configure is
  // acknowledged: the next commit may use the new size.
  [[nodiscard]] std::optional<std::array<std::uint32_t, 2>> take_configure();

  [[nodiscard]] bool closed() const noexcept { return _closed; }
  [[nodiscard]] std::array<std::uint32_t, 2> configured_size() const noexcept {
    return {_configured_width, _configured_height};
  }

  // The input region: everywhere (`all`), or the union of `rects` (logical
  // units; empty: nowhere). Only changes are sent.
  void set_input(bool everywhere, std::span<layer::int_rect const> rects);

  // The compositor blurs what is behind these rectangles (surface units), when it can.
  void set_blur(std::span<layer::int_rect const> rects);

  [[nodiscard]] bool can_blur() const noexcept { return _effect != nullptr; }

  void flush() { wl_display_flush(_host->display()); }

private:
  layer_surface() = default;

  static void _on_configure(void* data, wl_proxy*, std::uint32_t serial, std::uint32_t width, std::uint32_t height);
  static void _on_closed(void* data, wl_proxy*);

  layer_host* _host{nullptr};
  wl_surface* _surface{nullptr};
  wl_proxy* _proxy{nullptr};
  wl_region* _region{nullptr};
  wl_proxy* _effect{nullptr};
  std::vector<layer::int_rect> _blur_rects;
  std::uint32_t _serial{0};
  std::uint32_t _configured_width{0};
  std::uint32_t _configured_height{0};
  std::int32_t _zone_sent{INT32_MIN};
  std::uint32_t _anchor_sent{~0U};
  std::uint32_t _level_sent{~0U};
  std::uint32_t _keyboard_sent{~0U};
  std::array<std::int32_t, 4> _margin_sent{INT32_MIN, INT32_MIN, INT32_MIN, INT32_MIN};
  std::uint32_t _width_asked{~0U};
  std::uint32_t _height_asked{~0U};
  bool _configured{false};
  bool _pending{false};
  bool _closed{false};
  bool _input_all{true};
  std::vector<layer::int_rect> _input_rects;
};

#ifdef MM_UI_BODIES
MM_UI_INLINE layer_surface::~layer_surface() {
  if (_region != nullptr) {
    wl_region_destroy(_region);
  }
  if (_effect != nullptr) {
    wl_proxy_marshal_flags(_effect, 0, nullptr, wl_proxy_get_version(_effect), WL_MARSHAL_FLAG_DESTROY);
  }
  if (_proxy != nullptr) {
    wl_proxy_marshal_flags(_proxy, layer::detail::request::destroy, nullptr, wl_proxy_get_version(_proxy),
                           WL_MARSHAL_FLAG_DESTROY);
    wl_display_flush(_host->display());
  }
}

MM_UI_INLINE auto layer_surface::create(
    layer_host& host,
    wl_surface* surface,
    wl_output* output,
    layer_options const& options,
    std::array<std::uint32_t, 2> size) -> std::unique_ptr<layer_surface> {
  auto self = std::unique_ptr<layer_surface>{new layer_surface};
  self->_host = &host;
  self->_surface = surface;
  auto const version = host.version();
  self->_proxy = wl_proxy_marshal_flags(host.shell(), layer::detail::request::get_layer_surface,
                                        &layer::detail::interfaces().surface, version, 0, nullptr, surface, output,
                                        static_cast<std::uint32_t>(options.level), options.name_space.c_str());
  if (self->_proxy == nullptr) {
    return nullptr;
  }
  static void (*const listener[2])(void) = {reinterpret_cast<void (*)(void)>(&layer_surface::_on_configure),
                                            reinterpret_cast<void (*)(void)>(&layer_surface::_on_closed)};
  wl_proxy_add_listener(self->_proxy, const_cast<void (**)(void)>(listener), self.get());
  if (host.effects() != nullptr) {
    self->_effect = wl_proxy_marshal_flags(host.effects(), 1, &layer::detail::effect_interfaces().surface, 1, 0,
                                           nullptr, surface);
  }
  self->set_size(size[0], size[1]);
  self->set_anchor(options.anchor);
  self->set_exclusive_zone(options.exclusive_zone);
  self->set_margin(options.margin);
  self->set_keyboard(options.keyboard);
  wl_surface_commit(surface);
  wl_display_roundtrip(host.display());
  if (!self->_configured) {
    std::fputs("mm::ui: the compositor did not configure the layer surface\n", stderr);
    return nullptr;
  }
  return self;
}

MM_UI_INLINE void layer_surface::set_size(std::uint32_t width, std::uint32_t height) {
  if (width == _width_asked && height == _height_asked) {
    return;
  }
  _width_asked = width;
  _height_asked = height;
  wl_proxy_marshal_flags(_proxy, layer::detail::request::set_size, nullptr, wl_proxy_get_version(_proxy), 0, width,
                         height);
}

MM_UI_INLINE void layer_surface::set_anchor(edge anchor) {
  auto const value = static_cast<std::uint32_t>(anchor);
  if (value == _anchor_sent) {
    return;
  }
  _anchor_sent = value;
  wl_proxy_marshal_flags(_proxy, layer::detail::request::set_anchor, nullptr, wl_proxy_get_version(_proxy), 0, value);
}

MM_UI_INLINE void layer_surface::set_level(layer_level level) {
  auto const value = static_cast<std::uint32_t>(level);
  if (value == _level_sent || _host->version() < 2U) {
    return;
  }
  _level_sent = value;
  wl_proxy_marshal_flags(_proxy, layer::detail::request::set_layer, nullptr, wl_proxy_get_version(_proxy), 0, value);
}

MM_UI_INLINE void layer_surface::set_exclusive_zone(float zone) {
  auto const value = static_cast<std::int32_t>(std::lround(zone));
  if (value == _zone_sent) {
    return;
  }
  _zone_sent = value;
  wl_proxy_marshal_flags(_proxy, layer::detail::request::set_exclusive_zone, nullptr, wl_proxy_get_version(_proxy), 0,
                         value);
}

MM_UI_INLINE void layer_surface::set_margin(edges margin) {
  std::array<std::int32_t, 4> const value{static_cast<std::int32_t>(std::lround(margin.top)),
                                          static_cast<std::int32_t>(std::lround(margin.right)),
                                          static_cast<std::int32_t>(std::lround(margin.bottom)),
                                          static_cast<std::int32_t>(std::lround(margin.left))};
  if (value == _margin_sent) {
    return;
  }
  _margin_sent = value;
  wl_proxy_marshal_flags(_proxy, layer::detail::request::set_margin, nullptr, wl_proxy_get_version(_proxy), 0,
                         value[0], value[1], value[2], value[3]);
}

MM_UI_INLINE void layer_surface::set_keyboard(keyboard_mode mode) {
  auto value = static_cast<std::uint32_t>(mode);
  if (mode == keyboard_mode::on_demand && _host->version() < 4U) {
    value = 1U;  // the closest an older compositor has
  }
  if (value == _keyboard_sent) {
    return;
  }
  _keyboard_sent = value;
  wl_proxy_marshal_flags(_proxy, layer::detail::request::set_keyboard_interactivity, nullptr,
                         wl_proxy_get_version(_proxy), 0, value);
}

MM_UI_INLINE std::optional<std::array<std::uint32_t, 2>> layer_surface::take_configure() {
  if (!_pending) {
    return std::nullopt;
  }
  _pending = false;
  wl_proxy_marshal_flags(_proxy, layer::detail::request::ack_configure, nullptr, wl_proxy_get_version(_proxy), 0,
                         _serial);
  return std::array<std::uint32_t, 2>{_configured_width, _configured_height};
}

MM_UI_INLINE void layer_surface::set_input(bool everywhere, std::span<layer::int_rect const> rects) {
  if (everywhere == _input_all && (everywhere || std::ranges::equal(rects, _input_rects))) {
    return;
  }
  _input_all = everywhere;
  _input_rects.assign(rects.begin(), rects.end());
  if (_region != nullptr) {
    wl_region_destroy(_region);
    _region = nullptr;
  }
  if (everywhere) {
    wl_surface_set_input_region(_surface, nullptr);
  } else {
    _region = wl_compositor_create_region(_host->compositor());
    for (auto const& r : _input_rects) {
      wl_region_add(_region, r.x, r.y, r.w, r.h);
    }
    wl_surface_set_input_region(_surface, _region);
  }
}

MM_UI_INLINE void layer_surface::set_blur(std::span<layer::int_rect const> rects) {
  if (_effect == nullptr || std::ranges::equal(rects, _blur_rects)) {
    return;
  }
  _blur_rects.assign(rects.begin(), rects.end());
  if (_blur_rects.empty()) {
    wl_proxy_marshal_flags(_effect, 1, nullptr, 1, 0, static_cast<wl_region*>(nullptr));
    return;
  }
  auto* const region = wl_compositor_create_region(_host->compositor());
  for (auto const& r : _blur_rects) {
    wl_region_add(region, r.x, r.y, r.w, r.h);
  }
  wl_proxy_marshal_flags(_effect, 1, nullptr, 1, 0, region);
  wl_region_destroy(region);  // the request copies it
}

MM_UI_INLINE void layer_surface::_on_configure(
    void* data,
    wl_proxy*,
    std::uint32_t serial,
    std::uint32_t width,
    std::uint32_t height) {
  auto& self = *static_cast<layer_surface*>(data);
  self._serial = serial;
  self._configured_width = width;
  self._configured_height = height;
  self._configured = true;
  self._pending = true;
  layer::detail::wake_loop();
}

MM_UI_INLINE void layer_surface::_on_closed(void* data, wl_proxy*) {
  static_cast<layer_surface*>(data)->_closed = true;
  layer::detail::wake_loop();
}
#endif

// The lock of the session (ext-session-lock-v1). While it exists and the
// compositor has said `locked`, the compositor shows only the lock surfaces.
// It is released only by `unlock`: a program that dies without it leaves the
// session locked, which is the point of the protocol.
enum class lock_state : std::uint8_t {
  unavailable,  // the compositor has no ext-session-lock-v1
  requested,    // asked, no answer yet
  locked,       // the session is locked
  refused       // the compositor ended it (another lock, or it does not allow this one)
};

class session_lock {
public:
  session_lock(session_lock const&) = delete;
  session_lock& operator=(session_lock const&) = delete;

  ~session_lock();

  // Null when there is no lock manager.
  [[nodiscard]] static std::unique_ptr<session_lock> create(layer_host& host);

  [[nodiscard]] lock_state state() const noexcept { return _state; }
  [[nodiscard]] wl_proxy* proxy() const noexcept { return _proxy; }
  [[nodiscard]] layer_host& host() const noexcept { return *_host; }

  // Releases the session. After `finished` the object is only destroyed.
  void unlock();

private:
  session_lock() = default;

  static void _on_locked(void* data, wl_proxy*);
  static void _on_finished(void* data, wl_proxy*);

  layer_host* _host{nullptr};
  wl_proxy* _proxy{nullptr};
  lock_state _state{lock_state::requested};
};

#ifdef MM_UI_BODIES
MM_UI_INLINE session_lock::~session_lock() {
  // A lock that is destroyed without `unlock` stays: a destroy of a locked
  // session is a protocol error, so it is released first.
  if (_proxy != nullptr) {
    unlock();
  }
}

MM_UI_INLINE auto session_lock::create(layer_host& host) -> std::unique_ptr<session_lock> {
  if (host.lock_manager() == nullptr) {
    return nullptr;
  }
  auto self = std::unique_ptr<session_lock>{new session_lock};
  self->_host = &host;
  self->_proxy = wl_proxy_marshal_flags(host.lock_manager(), 1, &layer::detail::lock_interfaces().lock, 1, 0, nullptr);
  if (self->_proxy == nullptr) {
    return nullptr;
  }
  static void (*const listener[2])(void) = {reinterpret_cast<void (*)(void)>(&session_lock::_on_locked),
                                            reinterpret_cast<void (*)(void)>(&session_lock::_on_finished)};
  wl_proxy_add_listener(self->_proxy, const_cast<void (**)(void)>(listener), self.get());
  wl_display_flush(host.display());
  return self;
}

MM_UI_INLINE void session_lock::unlock() {
  if (_proxy == nullptr) {
    return;
  }
  if (_state == lock_state::requested) {
    wl_display_roundtrip(_host->display());  // the answer decides: unlock or only destroy
  }
  wl_proxy_marshal_flags(_proxy, _state == lock_state::locked ? 2U : 0U, nullptr, wl_proxy_get_version(_proxy),
                         WL_MARSHAL_FLAG_DESTROY);
  _proxy = nullptr;
  wl_display_roundtrip(_host->display());
}

MM_UI_INLINE void session_lock::_on_locked(void* data, wl_proxy*) {
  static_cast<session_lock*>(data)->_state = lock_state::locked;
  layer::detail::wake_loop();
}

MM_UI_INLINE void session_lock::_on_finished(void* data, wl_proxy*) {
  static_cast<session_lock*>(data)->_state = lock_state::refused;
  layer::detail::wake_loop();
}
#endif

// The lock surface of one output, on the wl_surface of an SDL window.
class lock_surface {
public:
  lock_surface(lock_surface const&) = delete;
  lock_surface& operator=(lock_surface const&) = delete;

  ~lock_surface();

  // Waits for the first configure. Null on failure.
  [[nodiscard]] static std::unique_ptr<lock_surface> create(session_lock& lock, wl_surface* surface, wl_output* output);

  // The size of the last configure, once, or nothing; acknowledged.
  [[nodiscard]] std::optional<std::array<std::uint32_t, 2>> take_configure();

private:
  lock_surface() = default;

  static void _on_configure(void* data, wl_proxy*, std::uint32_t serial, std::uint32_t width, std::uint32_t height);

  session_lock* _lock{nullptr};
  wl_proxy* _proxy{nullptr};
  std::uint32_t _serial{0};
  std::uint32_t _width{0};
  std::uint32_t _height{0};
  bool _configured{false};
  bool _pending{false};
};

#ifdef MM_UI_BODIES
MM_UI_INLINE lock_surface::~lock_surface() {
  if (_proxy != nullptr) {
    wl_proxy_marshal_flags(_proxy, 0, nullptr, wl_proxy_get_version(_proxy), WL_MARSHAL_FLAG_DESTROY);
    wl_display_flush(_lock->host().display());
  }
}

MM_UI_INLINE auto lock_surface::create(
    session_lock& lock,
    wl_surface* surface,
    wl_output* output) -> std::unique_ptr<lock_surface> {
  if (lock.proxy() == nullptr) {
    return nullptr;
  }
  auto self = std::unique_ptr<lock_surface>{new lock_surface};
  self->_lock = &lock;
  self->_proxy = wl_proxy_marshal_flags(lock.proxy(), 1, &layer::detail::lock_interfaces().surface, 1, 0, nullptr,
                                        surface, output);
  if (self->_proxy == nullptr) {
    return nullptr;
  }
  static void (*const listener[1])(void) = {reinterpret_cast<void (*)(void)>(&lock_surface::_on_configure)};
  wl_proxy_add_listener(self->_proxy, const_cast<void (**)(void)>(listener), self.get());
  // No commit here: the first commit of a lock surface must carry a buffer.
  wl_display_roundtrip(lock.host().display());
  if (!self->_configured) {
    std::fputs("mm::ui: the compositor did not configure the lock surface\n", stderr);
    return nullptr;
  }
  return self;
}

MM_UI_INLINE std::optional<std::array<std::uint32_t, 2>> lock_surface::take_configure() {
  if (!_pending) {
    return std::nullopt;
  }
  _pending = false;
  wl_proxy_marshal_flags(_proxy, 1, nullptr, wl_proxy_get_version(_proxy), 0, _serial);
  return std::array<std::uint32_t, 2>{_width, _height};
}

MM_UI_INLINE void lock_surface::_on_configure(
    void* data,
    wl_proxy*,
    std::uint32_t serial,
    std::uint32_t width,
    std::uint32_t height) {
  auto& self = *static_cast<lock_surface*>(data);
  self._serial = serial;
  self._width = width;
  self._height = height;
  self._configured = true;
  self._pending = true;
  layer::detail::wake_loop();
}
#endif

// An output, for `gui::layer_on_outputs`.
struct layer_output {
  std::uint32_t index{0};    // in the list of displays of SDL
  std::uint32_t display{0};  // the SDL display id
  std::string name;          // as SDL names it
};

// What the window host needs to make a layer window.
struct layer_request {
  layer_host* host{nullptr};
  layer_options const* options{nullptr};  // a layer surface, or
  session_lock* lock{nullptr};            // a lock surface for the output with this display index
  std::uint32_t lock_output{0};
};

}  // namespace mm::ui

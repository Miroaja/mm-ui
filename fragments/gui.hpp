#pragma once

// mm::ui on Vulkan and SDL3, in the style of an immediate mode library: you
// own the loop, and windows are declared in code like any widget.
//
//   #include "gui.hpp"
//   int main() {
//     mm::ui::gui gui;
//     float volume = 0.5F;
//     while (gui.frame()) {
//       gui.window("main", {}, [&](mm::ui::context& ui) {
//         ui.panel({}, [&] {
//           ui.slider("volume", volume, 0, 1);
//           ui.window("tools", {}, [&] { ui.button("a"); });  // a pane in "main"
//         });
//       });
//     }
//     return gui.exit_code();
//   }
//
// frame() handles events and sleeps while nothing happens. A window declared
// at the top level is an OS window. Declared inside another window it is a
// pane in that window. A window exists while you declare it: stop declaring
// it and it is closed. The open state is yours: give `.open = &flag` and the
// flag is set to false when the user closes the window. Without it, closing
// the window ends the loop (frame() returns false).
//
// With MM_UI_LAYER (layer.hpp) `gui.layer(id, {.anchor = ..., .exclusive_zone = 28}, body)`
// declares a layer surface (a bar, a panel, an overlay) in the same way.
//
// A window is drawn by the window() call that declares it, so the loop body
// is the frame.

#include <vulkan/vulkan.h>

#include <SDL3/SDL.h>

#include <mm/gfx.hpp>

#ifdef MM_UI_BODIES
#include <chrono>
#include <fstream>
#include <sstream>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <iterator>
#include <unordered_map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "context.hpp"
#include "damage.hpp"
#include "dialog.hpp"
#include "gfx.hpp"
#include "layout_save.hpp"
#include "sdl.hpp"
#ifdef MM_UI_HYPRLAND
#include "hyprland.hpp"
#endif
#ifdef MM_UI_LAYER
#include "layer.hpp"
#endif
#ifdef MM_UI_DND
#include "dnd.hpp"
#endif

namespace mm::ui {

struct layer_request;  // layer.hpp, with MM_UI_LAYER

// Which windows redraw only what changed and tell the compositor (damage.hpp).
// The window then keeps its last frame in an image and copies the whole of it to
// the swapchain image each frame, so it costs one more image and a copy, and it
// pays off when little changes in a big surface: a layer surface that covers
// the output. A frame with a blur is always drawn whole.
enum class damage_mode : std::uint8_t { off, layers, all };

struct gui_config {
  damage_mode damage{damage_mode::layers};
  // The integrated GPU drives the display on most laptops. Presenting from
  // it avoids a copy, and resizing a window is much faster.
  bool low_power_gpu{true};
  // Mailbox keeps only the newest finished frame. With FIFO, frames of older
  // sizes can wait in the queue and show while a window is resized.
  bool mailbox{true};

  // For tests and tools. Both limits make frame() return false. A limit also
  // stops frame() from sleeping.
  std::uint32_t max_frames{0};
  double max_seconds{0.0};
  // Time of the UI in steps of this many seconds per frame, instead of the
  // clock. Makes animation results independent of the speed of drawing.
  double fixed_time_step{0.0};
  // One line per drawn window: window, framebuffer, swapchain, scale, limits.
  bool log_frames{false};

  // The class (Wayland app id) of every window, so a rule of the compositor
  // can match them.
  std::string app_id{"mm-ui"};
  // Only with MM_UI_HYPRLAND defined (opt-in glue, not part of the portable
  // library): ask Hyprland over its socket to float the windows that want it
  // (`floating`) and to draw no border and no shadow around cards. Without
  // the macro this does nothing.
  bool compositor_hints{true};
  // The window system moves a torn-off card when its bar is pressed (SDL hit
  // testing). A press there is then not an event, so double clicking the bar
  // does not dock the pane again.
  bool compositor_move{false};
  // A floating window with no parent of its own gets the oldest open window as
  // its parent, which is how a compositor knows to float it (see CLAUDE.md).
  bool floating_parent{true};
  // A file that keeps the dock trees and pane places of the top level windows
  // between runs: read when the gui starts, written when it ends (an empty
  // name: neither). A window takes what the file has for its id when it
  // opens. A bad or missing file changes nothing.
  std::string layout_file{};
};

using capture_callback = std::function<void(gfx::extent2, std::span<std::byte const>)>;

class gui;

using renderer_resources = gfx_renderer<gfx::vulkan_backend>::resources;
// The pipeline and the white texel of the renderers, by target format: a new
// window uses what an earlier one made, if that one is still there.
using shared_renderer_resources = std::unordered_map<std::uint8_t, std::weak_ptr<renderer_resources>>;

// A popup window: a child of another window at an offset from its origin
// (logical units). The window system places it and keeps it on the display.
struct popup_spec {
  int x{0};
  int y{0};
  bool tooltip{false};  // no input, no focus
  theme const* style_theme{nullptr};  // what the popup copies (style overrides at its place)
};

// An OS window with its swapchain, renderer and context.
class native_window {
public:
  native_window(native_window const&) = delete;
  native_window& operator=(native_window const&) = delete;
  native_window(native_window&&) = delete;
  native_window& operator=(native_window&&) = delete;

  ~native_window();

  [[nodiscard]] context& ui() noexcept { return _ui; }

  // The Wayland surface, or null (not Wayland).
  [[nodiscard]] void* wayland_surface() const noexcept;

private:
  friend class gui;
  using backend = gfx::vulkan_backend;

  struct destroy_sdl_window {
    void operator()(SDL_Window* handle) const noexcept { SDL_DestroyWindow(handle); }
  };

  struct capture_request {
    double after{0.0};
    capture_callback callback;
  };

#define MM_UI_TRY(name, expression)                          \
  auto name##_result = (expression);                         \
  if (!name##_result) {                                      \
    return std::unexpected{name##_result.error()};           \
  }                                                          \
  auto& name = *name##_result

#define MM_UI_CHECK(expression)                              \
  if (auto const checked_ = (expression); !checked_) {       \
    return std::unexpected{checked_.error()};                \
  }

  native_window() = default;

  [[nodiscard]] static gfx::result<std::unique_ptr<native_window>> create(
    gfx::context<backend>& ctx, gui_config const& config, shared_renderer_resources& shared,
    std::string const& title, vec2 size, bool floating, bool fit, bool fixed, bool transparent,
    bool grip, SDL_Window* parent, layer_request const* layer = nullptr, popup_spec const* popup = nullptr);

  // True if the window has nothing to do: no event, no animation.
  [[nodiscard]] bool idle() const noexcept;

  // The popup moves when its anchor moves (the window system keeps it on the display).
  void _popup_move(popup_spec const& to);

  [[nodiscard]] bool closing() const noexcept;

  void clear_close() noexcept;

  // One frame of this window. A window of size zero (minimized) has no frame.
  [[nodiscard]] gfx::result<void> render(std::function<void(context&)> const& declare,
                                         std::function<void()> const& poll,
                                         capture_request* capture, font_library* fonts,
                                         atlas_texture<backend>* atlas, image_atlas* images,
                                         atlas_texture<backend>* image_tex);


  [[nodiscard]] static double now_seconds() noexcept;

  [[nodiscard]] bool _is_layer() const noexcept;

  [[nodiscard]] bool _layer_sliding() const noexcept;

  [[nodiscard]] bool _layer_closed() const noexcept;

#ifdef MM_UI_LAYER
  // Gives the SDL window its layer role and takes the size the compositor
  // configures. `content` is the size of the content, for an axis that is not
  // stretched and has no size of its own.
  [[nodiscard]] gfx::result<void> _make_layer(layer_request const& request, vec2 content);

  // The role of a lock surface on this window, for the output with the index
  // of the request, and the size the compositor gave.
  [[nodiscard]] gfx::result<void> _make_lock(layer_request const& request, wl_surface* surface);

  // The size the compositor gave: the window follows it.
  void _apply_layer_configure();

  // The options of a layer can change from frame to frame (visible, margin,
  // zone, keyboard, anchor, level, input). The name space cannot.
  void _take_layer_options(layer_options const& options);

  // After a frame: the size the content needs on the axes that are not
  // stretched, the slide, the zone, the input region, and the other options.
  void _update_layer(vec2 size, double time);
#else
  void _apply_layer_configure() {}
  void _update_layer(vec2, double) {}
#endif

  [[nodiscard]] bool _hints_wanted() const noexcept;

  // Hints to the compositor. They start after the first presented frame (the
  // compositor knows the window by then) and are tried again on a timer until
  // the window is found or the time is up.
  void _send_hints();

  // Seconds until this window must draw again with nothing else happening
  // (the caret of a focused text field), or negative when it can sleep.
  [[nodiscard]] double _timed_wait() const noexcept;
  [[nodiscard]] bool _timed_due() const noexcept;

  [[nodiscard]] double _hint_wait() const noexcept;

  static constexpr std::uint32_t frames_in_flight = 2;

  // Destruction runs from the last member to the first: renderer, ring,
  // swapchain, surface (the order mm::gfx needs), then input and context,
  // and the SDL window last.
  gfx::context<backend>* _ctx{nullptr};
  gui_config const* _config{nullptr};
  std::unique_ptr<SDL_Window, destroy_sdl_window> _handle;
#ifdef MM_UI_LAYER
  // After the members that draw on the surface, before the SDL window: the
  // layer role goes first, then the window and its surface.
  std::unique_ptr<layer_surface> _layer;
  std::unique_ptr<lock_surface> _lock_surface;
  layer_options _layer_options;
  std::vector<rect> _regions;
  spring _slide{1.0F, 0.0F, 1.0F};  // 1: in place, 0: slid off (layer_options::visible)
  double _slide_time{0.0};
  bool _slide_ready{false};
  bool _slide_moving{false};
#endif
  context _ui;
  std::unique_ptr<sdl_input> _input;
  std::optional<gfx::surface<backend>> _surface;
  std::optional<gfx::swapchain<backend>> _swapchain;
  std::optional<gfx::frame_ring<backend>> _ring;
  std::optional<gfx_renderer<backend>> _renderer;
  bool* _open{nullptr};
  bool _warned_duplicates{false};
  bool _fit{false};
  bool _fixed{false};  // fit, and the user cannot resize it
  vec2 _opened{};  // the size the window was created with (logical)
  bool _card{false};
  double _wake_after{-1.0};  // see _timed_wait
  double _rendered_at{0.0};
  bool _grip{false};  // a resize grip in the corner
  bool _damage_on{false};  // see damage_mode
  damage_tracker _damage;
  bool _want_float{false};
  bool _popup{false};  // a popup window of its parent (see gui::_host_popup)
  popup_spec _popup_at{};
  bool _popup_sink{true};       // `open` of a popup that has none
  bool _popup_chain{false};     // a menu item closed the chain (this frame)
  std::uint64_t _popup_chain_frame{0};
#ifdef MM_UI_HYPRLAND
  hyprland::retry_timer _hint_timer;
  std::string _hint_address;
#endif
  std::string _title;
  std::uint64_t _seen{0};   // the frame in which it was last declared
  std::uint64_t _frame{0};
  bool _force{true};
  bool _dimmed{false};  // a card whose picture is dragged: darkened (dim_overlay)
  id_type _key{0};         // its id in the host
  id_type _parent_key{0};  // the window it came from (a card), else 0
  std::uint64_t _order{0};  // creation order
};

#ifdef MM_UI_BODIES
MM_UI_INLINE native_window::~native_window() {
  if (_ctx != nullptr) {
    if (_ring.has_value()) {
      (void)_ring->drain();
    }
    // No wait_idle: the other windows keep drawing. Destroying the
    // swapchain waits for submitted work only, and what the renderer
    // and the textures free is held back by the timeline serial.
  }
#ifdef MM_UI_HYPRLAND
  hyprland::release(_hint_address);
#endif
}

MM_UI_INLINE void* native_window::wayland_surface() const noexcept {
  return _handle ? SDL_GetPointerProperty(SDL_GetWindowProperties(_handle.get()),
                                          SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, nullptr)
                 : nullptr;
}

MM_UI_INLINE auto native_window::create(
    gfx::context<backend>& ctx,
    gui_config const& config,
    shared_renderer_resources& shared,
    std::string const& title,
    vec2 size,
    bool floating,
    bool fit,
    bool fixed,
    bool transparent,
    bool grip,
    SDL_Window* parent,
    layer_request const* layer,
    popup_spec const* popup) -> gfx::result<std::unique_ptr<native_window>> {
  auto self = std::unique_ptr<native_window>{new native_window};
  self->_ctx = &ctx;
  self->_config = &config;
  self->_fit = fit;
  self->_fixed = fixed;
  self->_opened = size;
  self->_grip = grip;
  self->_title = title;
  self->_want_float = floating;
  self->_card = fit || transparent || layer != nullptr;
  self->_popup = popup != nullptr;
  if (popup != nullptr) {
    self->_popup_at = {popup->x, popup->y};
  }
  if (self->_card) {
    // A card has no background of its own: only what is drawn shows.
    self->_ui.theme.background.a = 0.0F;
  }

  // Every window can be transparent: its transparency is the alpha of
  // theme.background. A card has no frame of the window system.
  auto const props = SDL_CreateProperties();
  SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, title.c_str());
  SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, std::max(1, static_cast<int>(size.x)));
  SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, std::max(1, static_cast<int>(size.y)));
  SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_VULKAN_BOOLEAN, true);
  SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_RESIZABLE_BOOLEAN, popup == nullptr);
  if (popup != nullptr) {
    SDL_SetBooleanProperty(props, popup->tooltip ? SDL_PROP_WINDOW_CREATE_TOOLTIP_BOOLEAN
                                                 : SDL_PROP_WINDOW_CREATE_MENU_BOOLEAN, true);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X_NUMBER, popup->x);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_Y_NUMBER, popup->y);
  }
  SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_TRANSPARENT_BOOLEAN, true);
  SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_HIGH_PIXEL_DENSITY_BOOLEAN, true);
  SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_BORDERLESS_BOOLEAN, self->_card);
  if (layer != nullptr) {
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_WAYLAND_SURFACE_ROLE_CUSTOM_BOOLEAN, true);
  }
  if (parent != nullptr) {
    SDL_SetPointerProperty(props, SDL_PROP_WINDOW_CREATE_PARENT_POINTER, parent);
  }
  self->_handle.reset(SDL_CreateWindowWithProperties(props));
  SDL_DestroyProperties(props);
  if (!self->_handle) {
    return gfx::fail(gfx::error_code::backend_failure);
  }
#ifdef MM_UI_LAYER
  if (layer != nullptr) {
    MM_UI_CHECK(self->_make_layer(*layer, size));
  }
#endif
  self->_input = std::make_unique<sdl_input>(self->_handle.get(), self->_ui);
  self->_input->use_clipboard();

  SDL_Window* raw = self->_handle.get();
  MM_UI_TRY(surface, ctx.create_surface(raw));
  self->_surface.emplace(std::move(surface));
  MM_UI_TRY(chain, ctx.create_swapchain(
                     {.surface = self->_surface->get(),
                      .extent = gfx::context<backend>::framebuffer_extent(raw),
                      .pixel_format = gfx::format::bgra8_unorm,
                      .image_count = 3,
                      .mode = config.mailbox ? gfx::present_mode::mailbox
                                             : gfx::present_mode::fifo,
                      .usage = gfx::image_usage::color_target |
                               gfx::image_usage::transfer_src | gfx::image_usage::transfer_dst,
                      .transparent = true}));
  self->_damage_on = config.damage == damage_mode::all || (config.damage == damage_mode::layers && layer != nullptr);
  self->_swapchain.emplace(std::move(chain));
  auto const target_format = ctx.describe(*self->_swapchain).pixel_format;
  auto& weak = shared[static_cast<std::uint8_t>(target_format)];
  MM_UI_TRY(renderer, gfx_renderer<backend>::create(
                        ctx, weak.lock(),
                        {.target_format = target_format, .frames_in_flight = frames_in_flight}));
  weak = renderer.shared_resources();
  self->_renderer.emplace(std::move(renderer));
  MM_UI_TRY(ring, ctx.create_frame_ring(frames_in_flight));
  self->_ring.emplace(std::move(ring));
  return self;
}

MM_UI_INLINE bool native_window::idle() const noexcept {
  return !_force && !_input->dirty() && !_ui.wants_redraw() && !_timed_due() && !_layer_sliding();
}

MM_UI_INLINE void native_window::_popup_move(popup_spec const& to) {
  if (to.x != _popup_at.x || to.y != _popup_at.y) {
    _popup_at = to;
    SDL_SetWindowPosition(_handle.get(), to.x, to.y);
  }
}

MM_UI_INLINE bool native_window::closing() const noexcept {
  return _input->close_requested() || _ui.close_requested() || _layer_closed();
}

MM_UI_INLINE void native_window::clear_close() noexcept {
  _input->clear_close();
  _ui.clear_close_request();
}

MM_UI_INLINE auto native_window::render(
    std::function<void(context&)> const& declare,
    std::function<void()> const& poll,
    capture_request* capture,
    font_library* fonts,
    atlas_texture<backend>* atlas,
    image_atlas* images,
    atlas_texture<backend>* image_tex) -> gfx::result<void> {
  _force = false;
  (void)_input->take_dirty();
  _apply_layer_configure();
  // One snapshot of the window for the whole frame. The layout and the
  // target use it, even if the window changes while we wait for the image.
  auto const metrics = _input->metrics();
  if (metrics.width == 0U || metrics.height == 0U) {
    return {};
  }
  auto const wanted = gfx::extent2{metrics.width, metrics.height};
  auto info = _ctx->describe(*_swapchain);
  if (wanted.width != info.extent.width || wanted.height != info.extent.height) {
    MM_UI_CHECK(_ctx->resize(*_swapchain, wanted));
    info = _ctx->describe(*_swapchain);
    _damage.reset();
  }

  MM_UI_TRY(slot, _ring->begin());
  auto acquired = _ctx->acquire(*_swapchain);
  if (!acquired) {
    if (acquired.error().code == gfx::error_code::out_of_date) {
      _ring->cancel();
      _force = true;
      return {};
    }
    return std::unexpected{acquired.error()};
  }
  // Acquire can block until the display is ready. Events that came during
  // that time are read now, so they show in this frame.
  poll();

  auto const time = _config->fixed_time_step > 0.0
                      ? static_cast<double>(_frame) * _config->fixed_time_step
                      : sdl_input::now();
  _ui.set_fonts(fonts);
  _ui.set_images(images);
#if defined(MM_UI_LAYER)
  if (_is_layer()) {
    layer::apply_glass(_ui.theme, _layer_options);
  }
#endif
  _ui.frame(time, metrics.logical, metrics.scale, [&] {
    declare(_ui);
    if (_grip) {
      _ui.host().window_grip(grip_style{.visible = !_card});
    }
    if (_dimmed) {
      _ui.dim_overlay(0.55F);
    }
  });
  _update_layer(metrics.logical, time);
  // The window system resizes by itself when the grip is pressed, where
  // SDL has hit testing. Otherwise the grip asks for a size.
  if (auto const request = _ui.host().window_size_request()) {
    _input->resize_to(*request);
  }
  if (_grip || (_config->compositor_move && _card)) {
    _input->set_regions(_ui.host().window_grip_rect(),
                        _config->compositor_move ? _ui.host().window_drag_rect() : std::nullopt);
  }
  _input->set_cursor(_ui.cursor());
  _input->set_text_input_area(_ui.host().text_input_area());
  if (_is_layer()) {
    // The size belongs to the compositor and the anchors, not to the content.
  } else if (_popup) {
    _input->resize_to(_ui.content_size());
  } else if (_fit && _fixed) {
    _input->fit_to(_ui.content_size());
  } else if (_fit) {
    _input->set_min_size(_ui.content_size());  // never smaller than the content
  } else {
    _input->set_min_size(_ui.min_viewport_size());
  }

  // What changed since the last frame (only for a window that keeps its last
  // frame): the renderer draws that part, the compositor is told about it.
  std::optional<gfx::rect2> damage_region;
  if (_damage_on) {
    auto const found = _damage.update(_ui.draw_data(), metrics.logical, to_float(metrics.scale),
                                      info.extent.width, info.extent.height, _ui.theme.background);
    // Nothing changed: a corner pixel (the image still has to be copied and presented).
    auto const box = found.none ? pixel_rect{0, 0, 1, 1} : found.box;
    damage_region = gfx::rect2{box.x, box.y, static_cast<std::uint32_t>(box.w), static_cast<std::uint32_t>(box.h)};
    if (!found.full) {
      acquired->set_damage(std::span<gfx::rect2 const>{&*damage_region, 1});
    }
  }
  auto const capturing = capture != nullptr && capture->callback && time >= capture->after;
  std::optional<gfx::buffer<backend>> readback;
  if (capturing) {
    MM_UI_TRY(buffer, _ctx->create_buffer(
                        {.size = std::uint64_t{info.extent.width} * info.extent.height * 4U,
                         .usage = gfx::buffer_usage::transfer_dst,
                         .memory = gfx::memory_kind::host_visible}));
    readback.emplace(std::move(buffer));
  }

  // The target holds premultiplied alpha. If the platform has no alpha for
  // the window, the window is opaque and the alpha is ignored.
  auto const& background = _ui.theme.background;
  auto const alpha = std::clamp(background.a, 0.0F, 1.0F);
  std::optional<gfx::fence<backend>> fence;
  {
    MM_UI_TRY(tx, _ctx->begin());
    if (fonts != nullptr && atlas != nullptr) {
      MM_UI_CHECK(atlas->sync(*_ctx, tx, fonts->atlas()));
      _renderer->set_glyph_image(atlas->handle());
    }
    if (images != nullptr && image_tex != nullptr && images->count() > 0U) {
      MM_UI_CHECK(image_tex->sync(*_ctx, tx, *images));
      _renderer->set_image_image(image_tex->handle());
    }
    MM_UI_CHECK(_renderer->render(tx, acquired->image(),
                                  {background.r * alpha, background.g * alpha, background.b * alpha, alpha},
                                  slot, _ui.draw_data(), info.extent, to_float(metrics.scale),
                                  damage_region ? &*damage_region : nullptr));
    if (readback.has_value()) {
      tx.copy_image_to_buffer({.src = acquired->image(),
                               .dst = readback->get(),
                               .extent = {info.extent.width, info.extent.height, 1}});
    }
    MM_UI_TRY(committed, tx.commit());
    fence.emplace(std::move(committed));
  }
  if (readback.has_value()) {
    MM_UI_CHECK(_ctx->wait(*fence, std::chrono::seconds{5}));
    MM_UI_TRY(map, _ctx->map(*readback));
    auto done = std::move(capture->callback);
    capture->callback = nullptr;
    done(info.extent, std::span<std::byte const>{map.bytes().data(),
                                                  std::size_t{info.extent.width} * info.extent.height * 4U});
  }
  MM_UI_CHECK(_ring->end(std::move(*fence)));
  _wake_after = _ui.redraw_after();
  _rendered_at = now_seconds();
#ifdef MM_UI_HYPRLAND
  _hint_timer.start(now_seconds());
#endif

  if (_ui.had_duplicate_ids() && !_warned_duplicates) {
    _warned_duplicates = true;
    std::fprintf(stderr, "mm::ui: two nodes have the same id in the window \"%s\" (siblings with the same "
                         "name share their state)\n", _title.c_str());
  }
  if (_config->log_frames) {
    auto const logical = metrics.logical;
    char damage_text[48] = "off";
    if (damage_region) {
      std::snprintf(damage_text, sizeof damage_text, "%d,%d,%ux%u", damage_region->x, damage_region->y,
                    damage_region->width, damage_region->height);
    }
    std::printf("frame window=%dx%d fb=%ux%u swapchain=%ux%u scale=%d/%d min=%.0fx%.0f alpha=%d damage=%s\n",
                static_cast<int>(logical.x), static_cast<int>(logical.y), metrics.width,
                metrics.height, info.extent.width, info.extent.height,
                metrics.scale.numerator, metrics.scale.denominator,
                static_cast<double>(_ui.min_viewport_size().x),
                static_cast<double>(_ui.min_viewport_size().y), info.transparent ? 1 : 0, damage_text);
  }
  ++_frame;
  return {};
}

MM_UI_INLINE double native_window::now_seconds() noexcept {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

MM_UI_INLINE bool native_window::_is_layer() const noexcept {
#ifdef MM_UI_LAYER
  return _layer != nullptr || _lock_surface != nullptr;
#else
  return false;
#endif
}

MM_UI_INLINE bool native_window::_layer_sliding() const noexcept {
#ifdef MM_UI_LAYER
  return _slide_moving;
#else
  return false;
#endif
}

MM_UI_INLINE bool native_window::_layer_closed() const noexcept {
#ifdef MM_UI_LAYER
  return _layer != nullptr && _layer->closed();
#else
  return false;
#endif
}

#if defined(MM_UI_LAYER)
MM_UI_INLINE auto native_window::_make_layer(layer_request const& request, vec2 content) -> gfx::result<void> {
  auto* const surface = static_cast<wl_surface*>(
    SDL_GetPointerProperty(SDL_GetWindowProperties(_handle.get()), SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, nullptr));
  if (surface == nullptr) {
    return gfx::fail(gfx::error_code::backend_failure);
  }
  if (request.lock != nullptr) {
    return _make_lock(request, surface);
  }
  wl_output* output = nullptr;
  if (request.options->output_name.has_value() || request.options->output.has_value()) {
    auto count = 0;
    auto* const displays = SDL_GetDisplays(&count);
    for (auto i = 0; displays != nullptr && i < count; ++i) {
      auto const* const name = SDL_GetDisplayName(displays[i]);
      auto const chosen = request.options->output_name.has_value()
                            ? (name != nullptr && *request.options->output_name == name)
                            : static_cast<std::uint32_t>(i) == *request.options->output;
      if (chosen) {
        output = static_cast<wl_output*>(SDL_GetPointerProperty(
          SDL_GetDisplayProperties(displays[i]), SDL_PROP_DISPLAY_WAYLAND_WL_OUTPUT_POINTER, nullptr));
        break;
      }
    }
    SDL_free(displays);
  }
  _layer_options = *request.options;
  _layer = layer_surface::create(*request.host, surface, output, _layer_options,
                                 layer::request_size(_layer_options, content));
  if (!_layer) {
    return gfx::fail(gfx::error_code::backend_failure);
  }
  _apply_layer_configure();
  return {};
}
#endif

#if defined(MM_UI_LAYER)
MM_UI_INLINE auto native_window::_make_lock(
    layer_request const& request,
    wl_surface* surface) -> gfx::result<void> {
  wl_output* output = nullptr;
  auto count = 0;
  auto* const displays = SDL_GetDisplays(&count);
  if (displays != nullptr && request.lock_output < static_cast<std::uint32_t>(count)) {
    output = static_cast<wl_output*>(SDL_GetPointerProperty(
      SDL_GetDisplayProperties(displays[request.lock_output]), SDL_PROP_DISPLAY_WAYLAND_WL_OUTPUT_POINTER, nullptr));
  }
  SDL_free(displays);
  _lock_surface = lock_surface::create(*request.lock, surface, output);
  if (!_lock_surface) {
    return gfx::fail(gfx::error_code::backend_failure);
  }
  _apply_layer_configure();
  return {};
}
#endif

#if defined(MM_UI_LAYER)
MM_UI_INLINE void native_window::_apply_layer_configure() {
  if (_lock_surface != nullptr) {
    if (auto const size = _lock_surface->take_configure(); size && (*size)[0] > 0U && (*size)[1] > 0U) {
      SDL_SetWindowSize(_handle.get(), static_cast<int>((*size)[0]), static_cast<int>((*size)[1]));
      SDL_SyncWindow(_handle.get());
      _force = true;
    }
    return;
  }
  if (_layer == nullptr) {
    return;
  }
  if (auto const size = _layer->take_configure(); size && (*size)[0] > 0U && (*size)[1] > 0U) {
    SDL_SetWindowSize(_handle.get(), static_cast<int>((*size)[0]), static_cast<int>((*size)[1]));
    SDL_SyncWindow(_handle.get());
    _force = true;
  }
}
#endif

#if defined(MM_UI_LAYER)
MM_UI_INLINE void native_window::_take_layer_options(layer_options const& options) {
  auto const name_space = std::move(_layer_options.name_space);
  _layer_options = options;
  _layer_options.name_space = name_space;
}
#endif

#if defined(MM_UI_LAYER)
MM_UI_INLINE void native_window::_update_layer(vec2 size, double time) {
  if (_layer == nullptr) {
    return;
  }
  auto const& options = _layer_options;
  _layer->set_anchor(options.anchor);
  _layer->set_level(options.level);
  _layer->set_keyboard(options.keyboard);
  auto const wanted = layer::request_size(options, _ui.content_size());
  _layer->set_size(wanted[0], wanted[1]);
  // A stretched axis has the size the compositor gave.
  auto const given = _layer->configured_size();
  std::array<std::uint32_t, 2> const across{wanted[0] != 0U ? wanted[0] : given[0],
                                            wanted[1] != 0U ? wanted[1] : given[1]};

  // The slide: a spring from hidden (0) to in place (1).
  auto const target = options.visible ? 1.0F : 0.0F;
  if (!_slide_ready) {
    _slide_ready = true;
    _slide.snap(target);
  }
  auto const dt = static_cast<float>(std::clamp(time - _slide_time, 0.0, 0.1));
  _slide_time = time;
  _slide.target = target;
  auto const response = _ui.theme.response.layout * _ui.theme.motion_scale;
  if (response > 0.0F) {
    _slide.step(dt, response);
    _slide.settle(0.002F);
  } else {
    _slide.snap(target);
  }
  _slide_moving = !_slide.resting();
  _layer->set_margin(layer::slid_margin(options.margin, options.anchor, across, _slide.value));
  auto zone = options.exclusive_auto ? layer::auto_zone(options.anchor, across) : options.exclusive_zone;
  _layer->set_exclusive_zone(zone > 0.0F ? zone * _slide.value : zone);

  if (_slide.value < 0.02F && layer::slide_edge(options.anchor) != edge::none) {
    _layer->set_input(false, {});
  } else if (options.input == input_mode::nodes) {
    _ui.host().pointer_regions(_regions);
    _layer->set_input(false, layer::region_of(_regions, size));
  } else {
    _layer->set_input(options.input == input_mode::all, {});
  }
  // Nodes with blur_mode::compositor: the compositor blurs behind them.
  if (_layer->can_blur()) {
    _layer->set_blur(layer::rounded_region_of(_ui.draw_data().compositor_blurs(),
                                              _ui.draw_data().compositor_blur_radii(), size));
  }
  _layer->flush();
}
#endif

MM_UI_INLINE bool native_window::_hints_wanted() const noexcept {
#ifdef MM_UI_HYPRLAND
  return !_is_layer() && !_popup && _config->compositor_hints && (_want_float || _card) && hyprland::available();
#else
  return false;
#endif
}

MM_UI_INLINE void native_window::_send_hints() {
#ifdef MM_UI_HYPRLAND
  if (!_hints_wanted()) {
    return;
  }
  auto const now = now_seconds();
  if (!_hint_timer.due(now)) {
    return;
  }
  if (auto const address = hyprland::hint(_title, _want_float, _card, _ui.theme.panel_radius)) {
    _hint_address = *address;
    _hint_timer.succeeded();
    if (_fit && _want_float) {
      // A floated window gets a size of the compositor's choice: give it
      // its size back (a fixed size one floats by itself). A resizable one
      // may be bigger than its content (a card opened as big as its pane):
      // asking for the content would shrink it, and the pane would keep
      // the small size when docked again.
      auto const keep = _fixed ? vec2{} : _opened;
      auto const [w, h] = sdl_input::whole_size({std::max(_ui.content_size().x, keep.x),
                                                  std::max(_ui.content_size().y, keep.y)});
      hyprland::resize_window(_hint_address, w, h);
    }
  } else {
    _hint_timer.failed(now_seconds());
  }
#endif
}

MM_UI_INLINE double native_window::_timed_wait() const noexcept {
  if (_wake_after < 0.0) {
    return -1.0;
  }
  return std::max(0.0, _wake_after - (now_seconds() - _rendered_at));
}

MM_UI_INLINE bool native_window::_timed_due() const noexcept {
  return _wake_after >= 0.0 && _timed_wait() <= 0.0;
}

MM_UI_INLINE double native_window::_hint_wait() const noexcept {
#ifdef MM_UI_HYPRLAND
  return _hints_wanted() ? _hint_timer.wait(now_seconds()) : -1.0;
#else
  return -1.0;
#endif
}
#endif
#undef MM_UI_TRY
#undef MM_UI_CHECK

class gui {
public:
  explicit gui(gui_config config = {});

  gui(gui const&) = delete;
  gui& operator=(gui const&) = delete;
  gui(gui&&) = delete;
  gui& operator=(gui&&) = delete;

  ~gui();

  // Starts a frame: closes the windows that were not declared in the last
  // frame, handles events, and sleeps while nothing happens. Returns false
  // when the loop should end: the last window is gone, a window without
  // `open` was closed, a limit was reached, or something failed.
  [[nodiscard]] bool frame();

  // A window, declared and drawn now. At the top level it is an OS window;
  // inside another window's body it is a pane (ui.window), unless it asks
  // for placement::native. `declare` gets the context of the window, or
  // takes no argument.
  template <typename body>
  void window(std::string_view id, window_options options, body&& declare) {
    _window(id, options, [&declare](context& ui) {
      if constexpr (std::is_invocable_v<body&, context&>) {
        declare(ui);
      } else {
        declare();
      }
    });
  }

#ifdef MM_UI_LAYER
  // A layer surface (bar, panel, overlay), declared and drawn now like a
  // window. False, with a message once, when there is no layer shell (not on
  // Wayland, or a compositor without wlr-layer-shell): the caller may then
  // use a window instead. `declare` gets the context, or takes no argument.
  template <typename body>
  bool layer(std::string_view id, layer_options options, body&& declare) {
    if (!_layers_available()) {
      return false;
    }
    window_options plain;
    plain.open = options.open;
    layer_request const request{_layer_host.get(), &options};
    _window(id, plain, [&declare](context& ui) {
      if constexpr (std::is_invocable_v<body&, context&>) {
        declare(ui);
      } else {
        declare();
      }
    }, nullptr, &request);
    return true;
  }

  [[nodiscard]] bool layers_available() { return _layers_available(); }

  // Locks the session while it is declared (ext-session-lock-v1): one lock
  // surface per output, each drawing `declare(context&, layer_output const&)`.
  // The compositor shows only these surfaces and gives them the keyboard.
  // Stop declaring it and the session is unlocked (so does the end of the
  // program; a program that dies leaves the session locked). Returns the state:
  // `locked` once the compositor has locked, `refused` when it will not
  // (another lock is active: stop declaring), `unavailable` without the
  // protocol.
  template <typename body>
  lock_state lock_session(std::string_view id, body&& declare) {
    if (!_layers_available()) {
      return lock_state::unavailable;
    }
    if (_lock == nullptr) {
      _lock = session_lock::create(*_layer_host);
      if (_lock == nullptr) {
        return lock_state::unavailable;
      }
    }
    _lock_seen = _frame;
    if (_lock->state() == lock_state::refused) {
      return lock_state::refused;
    }
    auto count = 0;
    auto* const displays = SDL_GetDisplays(&count);
    for (auto i = 0; displays != nullptr && i < count; ++i) {
      auto const* const name = SDL_GetDisplayName(displays[i]);
      layer_output const output{static_cast<std::uint32_t>(i), displays[i], name != nullptr ? name : ""};
      layer_request const request{_layer_host.get(), nullptr, _lock.get(), static_cast<std::uint32_t>(i)};
      _window(std::string{id} + "#lock#" + std::to_string(displays[i]), window_options{},
              [&declare, &output](context& ui) { declare(ui, output); }, nullptr, &request);
    }
    SDL_free(displays);
    return _lock->state();
  }

  // The same layer surface on every output, declared each frame: an output
  // that comes gets a surface in the next frame, one that goes loses it (the
  // compositor closes it; its flag is dropped with the display). `declare`
  // gets the context and the output it is for. Returns the number of
  // surfaces declared; `options.output` and `options.open` are not used.
  template <typename body>
  std::size_t layer_on_outputs(std::string_view id, layer_options options, body&& declare) {
    if (!_layers_available()) {
      return 0;
    }
    auto count = 0;
    auto* const displays = SDL_GetDisplays(&count);
    std::erase_if(_output_open, [&](auto const& entry) {
      return std::find(displays, displays + count, entry.first) == displays + count;
    });
    auto declared = std::size_t{0};
    for (auto i = 0; displays != nullptr && i < count; ++i) {
      auto& open = _output_open.try_emplace(displays[i], true).first->second;
      if (!open) {
        continue;  // the compositor closed it: not again while the display stays
      }
      auto const* const name = SDL_GetDisplayName(displays[i]);
      layer_output const output{static_cast<std::uint32_t>(i), displays[i], name != nullptr ? name : ""};
      auto per_output = options;
      per_output.output = static_cast<std::uint32_t>(i);
      per_output.output_name.reset();
      per_output.open = &open;
      declared += layer(std::string{id} + "#" + std::to_string(displays[i]), std::move(per_output),
                        [&declare, &output](context& ui) { declare(ui, output); })
                    ? 1U
                    : 0U;
    }
    SDL_free(displays);
    return declared;
  }
#endif

  // Makes the next frame() return at once, from any thread. For a change the
  // UI cannot see: a timer, a finished job.
  void wake();

  // System file dialogs (dialog.hpp). A call starts the dialog once; it
  // returns false when the dialog with this id is still open (nothing happens).
  // The answer comes in a later frame: take it with `file_dialog_result`,
  // which gives it once. `options.parent` is the id of a window of this gui.
  bool open_file(std::string const& id, dialog_options options = {});
  bool save_file(std::string const& id, dialog_options options = {});
  bool open_folder(std::string const& id, dialog_options options = {});
  [[nodiscard]] dialog_status file_dialog_status(std::string const& id) const {
    return _dialogs.status(id);
  }
  [[nodiscard]] std::optional<dialog_result> file_dialog_result(std::string const& id) {
    return _dialogs.take(id);
  }
  // For tests and tools: replaces the SDL call (before the first dialog).
  void set_dialog_backend(dialog_backend backend);

  // The dock trees and pane places of the top level windows (not cards or
  // popups) as text (`mm-layouts 1`), and back. A window that is closed keeps
  // what it had. `load_layouts` returns false, and changes nothing, for text
  // that cannot be used; a window that is open takes its part now, another one
  // when it opens.
  [[nodiscard]] std::string layouts_text();
  bool load_layouts_text(std::string_view text);
  bool save_layouts(std::string const& path);
  bool load_layouts(std::string const& path);

  // For tools and tests: the context of a window, or nullptr.
  [[nodiscard]] context* find_context(std::string_view id);

  // For tools: the first frame of window `id` at or after `after` seconds of
  // UI time is given to `callback` (size, BGRA pixels).
  void capture(std::string_view id, double after, capture_callback callback);

  // 0, or 1 after printing the error. Call it after the loop.
  [[nodiscard]] int exit_code();

  [[nodiscard]] std::size_t window_count() const noexcept { return _windows.size(); }

  // The fonts of every window. Add a font before the first frame:
  //   gui.fonts().add(ui::stb_font::from_file(path));   (ui_stb_font.hpp)
  // The first is the text font, later ones fill in the code points it lacks.
  [[nodiscard]] font_library& fonts() noexcept { return _fonts; }
  // The images of all windows: add icons and pictures here, use them by id in node_options::image.
  [[nodiscard]] image_atlas& images() noexcept { return _images; }

private:
  // Reads the events of every window. `wait_ms`: 0 only what is there, -1
  // until something comes, else at most that long.
  void _pump(int wait_ms);

#ifdef MM_UI_DND
  // The drag as SDL tells it (see `dnd_host::own_events`).
  void _sdl_card_drop(SDL_Event const& sdl_event);
#endif

#ifdef MM_UI_LAYER
  [[nodiscard]] bool _layers_available();
#endif

  // Destroys the windows that `dead` selects. The popups go first, the newest
  // first: SDL destroys the children of a window with it.
  template <typename predicate>
  void _sweep(predicate const& dead) {
    std::vector<native_window*> gone;
    for (auto const& entry : _windows) {
      if (dead(*entry.second)) {
        gone.push_back(entry.second.get());
      }
    }
    std::sort(gone.begin(), gone.end(), [](native_window const* a, native_window const* b) {
      return a->_popup != b->_popup ? a->_popup : a->_order > b->_order;
    });
    for (auto* const w : gone) {
      if (_layout_window(*w)) {
        _layouts[w->_key] = w->_ui.save_layout();
      }
      _windows.erase(w->_key);
    }
  }

  // A window with a layout to keep: a top level one (no card, no popup).
  [[nodiscard]] static bool _layout_window(native_window const& w) noexcept;
  template <typename predicate>
  void _keep_layouts(predicate const& chosen) {
    for (auto const& entry : _windows) {
      if (_layout_window(*entry.second) && chosen(*entry.second)) {
        _layouts[entry.first] = entry.second->_ui.save_layout();
      }
    }
  }

  // A popup that does not fit in its window (see `context::set_popup_hook`):
  // an OS popup window of `parent`, drawn now with the body of the request.
  [[nodiscard]] std::optional<os_popup_result> _host_popup(native_window* parent, os_popup_request const& request);

  void _window(std::string_view id, window_options const& options,
               std::function<void(context&)> const& declare,
               native_window* parent = nullptr, layer_request const* layer = nullptr,
               popup_spec const* popup = nullptr);

#ifdef MM_UI_DND
  // The bar of a card was dragged: the window system takes over the drag, and
  // the window the card came from is told where it goes (see dnd.hpp).
  void _start_card_drag(native_window& card, id_type pane);

  void _begin_card_drag(id_type key, id_type pane, gfx::extent2 extent, std::span<std::byte const> bytes);

  // Made when the first card opens, so it has seen the press of its bar.
  void _dnd_prepare();

  [[nodiscard]] native_window* _window_of_surface(wl_surface* surface);

  [[nodiscard]] native_window* _card_parent();

  // The card may go to the window it came from, and to another window that can
  // show the panel (a shared panel, see `shared_state`).
  bool _card_moved(wl_surface* surface, vec2 point);

  bool _card_moved_in(native_window* window, vec2 point);

  void _card_left();

  void _card_dropped();
#endif

  // The parent of a new window: the window it comes from (a torn-off pane),
  // else, for a floating window, the oldest one that is open. A compositor
  // floats a window that has a parent (a tool window of that window).
  [[nodiscard]] SDL_Window* _parent_for(window_options const& options, native_window* from) const;

  bool _start_dialog(std::string const& id, dialog_kind kind, dialog_options options);

  void _fail(char const* what, gfx::error const& reason);

  gui_config _config;
  std::string _failure;
  std::optional<gfx::error> _error;
  bool _sdl_started{false};
  bool _quit{false};
  bool _popups_broken{false};  // an OS popup could not be made: no more tries
  std::atomic<bool> _wake{false};
  file_dialogs _dialogs;
  std::uint64_t _frame{0};
  std::uint64_t _created{0};
  double _started{0.0};
  std::optional<gfx::context<gfx::vulkan_backend>> _ctx;
  shared_renderer_resources _shared;
  font_library _fonts;
  atlas_texture<gfx::vulkan_backend> _atlas;
  image_atlas _images;
  atlas_texture<gfx::vulkan_backend> _image_atlas;
  std::unordered_map<id_type, native_window::capture_request> _captures;
#ifdef MM_UI_LAYER
  std::unique_ptr<layer_host> _layer_host;
  bool _layer_checked{false};
  std::unordered_map<SDL_DisplayID, bool> _output_open;
  std::unique_ptr<session_lock> _lock;
  std::uint64_t _lock_seen{0};
#endif
#ifdef MM_UI_DND
  std::unique_ptr<dnd_host> _dnd;
  bool _dnd_checked{false};
  id_type _dnd_pane{0};
  id_type _dnd_parent{0};
  native_window* _dnd_over{nullptr};  // the window the dragged card is over
#endif
  std::unordered_map<id_type, std::string> _layouts;  // text of save_layout by window key
  shared_state _panel_registry;  // before the windows: they are destroyed first
  std::unordered_map<id_type, std::unique_ptr<native_window>> _windows;
};

#ifdef MM_UI_BODIES
MM_UI_INLINE gui::gui(gui_config config) : _config{config} {
  if (!_config.layout_file.empty()) {
    (void)load_layouts(_config.layout_file);
  }
  SDL_SetHint(SDL_HINT_APP_ID, _config.app_id.c_str());
  SDL_SetHint(SDL_HINT_QUIT_ON_LAST_WINDOW_CLOSE, "0");
  if (!SDL_Init(SDL_INIT_VIDEO)) {
    _failure = std::string{"SDL did not start: "} + SDL_GetError();
    return;
  }
  _sdl_started = true;
  _dialogs.set_backend(sdl_dialog_backend());
  _dialogs.set_wake([this] { wake(); });
  auto cfg = gfx::sdl::vulkan_config();
  cfg.application_name = "mm::ui";
  cfg.preference = _config.low_power_gpu ? gfx::vulkan_backend::device_preference::low_power
                                         : gfx::vulkan_backend::device_preference::high_performance;
  auto created = gfx::context<gfx::vulkan_backend>::create(cfg);
  if (!created) {
    _fail("the GPU did not start", created.error());
    return;
  }
  _ctx.emplace(std::move(*created));
  _ctx->on_error([this](gfx::error const& reason) {
    if (!_error.has_value()) {
      _error = reason;
      _failure = "GPU error";
    }
  });
}

MM_UI_INLINE gui::~gui() {
  if (!_config.layout_file.empty()) {
    (void)save_layouts(_config.layout_file);
  }
  _dialogs.detach();  // a dialog that is still open must not reach us
  _sweep([](native_window const&) { return true; });  // before the GPU context
#ifdef MM_UI_DND
  _dnd.reset();
#endif
#ifdef MM_UI_LAYER
  _lock.reset();        // unlocks the session, before the display goes
  _layer_host.reset();  // its globals live on the display of SDL
#endif
  _ctx.reset();
  if (_sdl_started) {
    SDL_Quit();
  }
}

MM_UI_INLINE bool gui::frame() {
  if (!_failure.empty()) {
    return false;
  }
  if (_frame > 0U) {
    _sweep([this](native_window const& w) { return w._seen != _frame; });
#ifdef MM_UI_LAYER
    if (_lock != nullptr && _lock_seen != _frame) {
      _lock.reset();  // after its surfaces: unlocks the session
    }
#endif
    for (auto& entry : _windows) {
      auto& w = *entry.second;
      if (w.closing()) {
        w.clear_close();
        if (w._open != nullptr) {
          *w._open = false;
        } else {
          _quit = true;
        }
      }
    }
    if (_quit || _windows.empty()) {
      return false;
    }
    if (_config.max_frames != 0U && _frame >= _config.max_frames) {
      return false;
    }
    if (_config.max_seconds > 0.0 &&
        native_window::now_seconds() - _started >=
          _config.max_seconds) {
      return false;
    }
  } else {
    _started = native_window::now_seconds();
  }
  _panel_registry.clear_keys();  // global shortcuts see the key presses of this frame only
  auto const testing = _config.max_frames != 0U || _config.max_seconds > 0.0;
  auto const idle = _frame > 0U && !_wake &&
                    std::all_of(_windows.begin(), _windows.end(),
                                [](auto const& entry) { return entry.second->idle(); });
  // Sleep while nothing moves. Any event wakes the loop. Mailbox does not
  // block, so an animation needs its own pace.
  if (testing || _frame == 0U) {
    _pump(0);
  } else if (idle) {
    auto wait = -1.0;
    for (auto const& entry : _windows) {
      for (auto const w : {entry.second->_hint_wait(), entry.second->_timed_wait()}) {
        wait = wait < 0.0 ? w : (w < 0.0 ? wait : std::min(wait, w));
      }
    }
    _pump(wait < 0.0 ? -1 : std::max(1, static_cast<int>(std::ceil(wait * 1000.0))));
  } else if (_config.mailbox) {
    _pump(8);
  } else {
    _pump(0);
  }
  _wake = false;
  for (auto& entry : _windows) {
    entry.second->_send_hints();
  }
  ++_frame;
  return _failure.empty();
}

MM_UI_INLINE void gui::wake() {
  _wake = true;
  if (_sdl_started) {
    SDL_Event sdl_event{};
    sdl_event.type = SDL_EVENT_USER;
    SDL_PushEvent(&sdl_event);
  }
}

MM_UI_INLINE bool gui::open_file(std::string const& id, dialog_options options) {
  return _start_dialog(id, dialog_kind::open_file, std::move(options));
}

MM_UI_INLINE bool gui::save_file(std::string const& id, dialog_options options) {
  return _start_dialog(id, dialog_kind::save_file, std::move(options));
}

MM_UI_INLINE bool gui::open_folder(std::string const& id, dialog_options options) {
  return _start_dialog(id, dialog_kind::open_folder, std::move(options));
}

MM_UI_INLINE void gui::set_dialog_backend(dialog_backend backend) { _dialogs.set_backend(std::move(backend)); }

MM_UI_INLINE std::string gui::layouts_text() {
  _keep_layouts([](native_window const&) { return true; });
  std::vector<std::pair<std::uint64_t, std::string>> all;
  all.reserve(_layouts.size());
  for (auto const& [key, text] : _layouts) {
    all.emplace_back(key, text);
  }
  return saved::save_windows(std::move(all));
}

MM_UI_INLINE bool gui::load_layouts_text(std::string_view text) {
  auto loaded = saved::load_windows(text);
  if (!loaded) {
    return false;
  }
  for (auto& [key, body] : *loaded) {
    auto const found = _windows.find(key);
    if (found != _windows.end() && _layout_window(*found->second)) {
      (void)found->second->_ui.load_layout(body);
    }
    _layouts[key] = std::move(body);
  }
  return true;
}

MM_UI_INLINE bool gui::save_layouts(std::string const& path) {
  auto const text = layouts_text();
  std::ofstream file{path, std::ios::binary | std::ios::trunc};
  file.write(text.data(), static_cast<std::streamsize>(text.size()));
  return file.good();
}

MM_UI_INLINE bool gui::load_layouts(std::string const& path) {
  std::ifstream file{path, std::ios::binary};
  if (!file) {
    return false;
  }
  std::ostringstream all;
  all << file.rdbuf();
  return load_layouts_text(all.str());
}

MM_UI_INLINE auto gui::find_context(std::string_view id) -> context* {
  auto const found = _windows.find(hash_id(id));
  return found == _windows.end() ? nullptr : &found->second->ui();
}

MM_UI_INLINE void gui::capture(std::string_view id, double after, capture_callback callback) {
  _captures[hash_id(id)] = {after, std::move(callback)};
}

MM_UI_INLINE int gui::exit_code() {
  if (_ctx.has_value()) {
    (void)_ctx->wait_idle();
    if (auto const pending = _ctx->take_error(); pending && _failure.empty()) {
      _fail("a GPU error", *pending);
    }
  }
  if (_failure.empty()) {
    return 0;
  }
  std::fprintf(stderr, "mm::ui: %s", _failure.c_str());
  if (_error.has_value()) {
    std::fprintf(stderr, " (gfx error %d, native %lld)", static_cast<int>(_error->code),
                 static_cast<long long>(_error->native));
  }
  std::fputc('\n', stderr);
  return 1;
}

MM_UI_INLINE void gui::_pump(int wait_ms) {
  SDL_Event sdl_event;
  auto got = wait_ms == 0 ? SDL_PollEvent(&sdl_event)
                          : (wait_ms < 0 ? SDL_WaitEvent(&sdl_event) : SDL_WaitEventTimeout(&sdl_event, wait_ms));
  while (got) {
    if (sdl_event.type == SDL_EVENT_QUIT) {
      _quit = true;
#ifdef MM_UI_DND
    } else if (_dnd != nullptr && _dnd->active() && !_dnd->own_events() &&
               sdl_event.type == SDL_EVENT_DROP_POSITION) {
      _sdl_card_drop(sdl_event);
#endif
    } else if (auto const target = sdl_input::window_of(sdl_event); target != 0) {
      for (auto& entry : _windows) {
        if (entry.second->_input->handle(sdl_event)) {
          break;
        }
      }
    }
    got = SDL_PollEvent(&sdl_event);
  }
#ifdef MM_UI_DND
  if (_dnd != nullptr) {
    _dnd->flush();
  }
#endif
}

#if defined(MM_UI_DND)
MM_UI_INLINE void gui::_sdl_card_drop(SDL_Event const& sdl_event) {
  native_window* window = nullptr;
  for (auto& entry : _windows) {
    if (SDL_GetWindowID(entry.second->_handle.get()) == sdl_event.drop.windowID) {
      window = entry.second.get();
    }
  }
  _card_moved_in(window, {sdl_event.drop.x, sdl_event.drop.y});
}
#endif

#if defined(MM_UI_LAYER)
MM_UI_INLINE bool gui::_layers_available() {
  if (_layer_host == nullptr && !_layer_checked) {
    _layer_checked = true;
    _layer_host = layer_host::create();
    if (_layer_host == nullptr) {
      std::fputs("mm::ui: layer surfaces need Wayland and a compositor with wlr-layer-shell\n", stderr);
    }
  }
  return _layer_host != nullptr;
}
#endif

MM_UI_INLINE bool gui::_layout_window(native_window const& w) noexcept {
  return w._parent_key == 0U && !w._popup;
}

MM_UI_INLINE auto gui::_host_popup(
    native_window* parent,
    os_popup_request const& request) -> std::optional<os_popup_result> {
  if (request.body == nullptr || !_ctx.has_value() || !_failure.empty() || _popups_broken) {
    return std::nullopt;
  }
  auto const id = "mm-popup-" + std::to_string(parent->_key) + "-" + std::to_string(request.id);
  window_options options;
  options.open = request.open;
  options.fit = true;
  options.transparent = true;
  options.size = request.size;
  popup_spec const spec{static_cast<int>(std::lround(request.position.x)),
                        static_cast<int>(std::lround(request.position.y)), request.tooltip,
                        request.style_theme};
  _window(id, options, *request.body, parent, nullptr, &spec);
  auto const found = _windows.find(hash_id(id));
  if (found == _windows.end()) {
    return std::nullopt;
  }
  auto& w = *found->second;
  if (w._popup_chain_frame != _frame) {
    w._popup_chain_frame = _frame;
    w._popup_chain = false;
  }
  w._popup_chain = w._ui.host().take_chain_closed() || w._popup_chain;
  return os_popup_result{w._ui.content_size(), w._popup_chain};
}

MM_UI_INLINE void gui::_window(
    std::string_view id,
    window_options const& options,
    std::function<void(context&)> const& declare,
    native_window* parent,
    layer_request const* layer,
    popup_spec const* popup) {
  if (!_ctx.has_value() || !_failure.empty()) {
    return;
  }
  auto const key = hash_id(id);
  auto found = _windows.find(key);
  if (found == _windows.end()) {
    auto const title = options.title.empty() ? std::string{id} : options.title;
    auto size = options.size.x > 0.0F && options.size.y > 0.0F ? options.size
                                                                 : vec2{900.0F, 650.0F};
    if (options.fit || layer != nullptr) {
      // Declare the window once on the side to learn its size, so it opens
      // at its size and does not change after it is shown.
      context measure;
      measure.set_fonts(&_fonts);
      measure.set_images(&_images);
      measure.frame(0.0, {4096.0F, 4096.0F}, 1.0F, [&] { declare(measure); });
      size = {std::max(1.0F, std::ceil(measure.content_size().x)),
              std::max(1.0F, std::ceil(measure.content_size().y))};
      // A resizable one can start bigger than its content, never smaller.
      if (options.resizable.value_or(false) && options.size.x > 0.0F && options.size.y > 0.0F) {
        size = {std::max(size.x, std::ceil(options.size.x)), std::max(size.y, std::ceil(options.size.y))};
      }
    }
    auto created = native_window::create(*_ctx, _config, _shared, title, size, options.floating,
                                         options.fit, options.fit && !options.resizable.value_or(false),
                                         options.transparent, options.grip.has_value(), _parent_for(options, parent),
                                         layer, popup);
    if (!created) {
      if (popup != nullptr) {
        _popups_broken = true;  // the popup stays in its window
        return;
      }
      _fail("a window did not open", created.error());
      return;
    }
    auto* const parent_window = parent;
    (*created)->_ui.host().set_shared(&_panel_registry);
    (*created)->_ui.host().set_popup_hook([this, self = created->get()](os_popup_request const& request) {
      return _host_popup(self, request);
    });
    (*created)->_ui.host().set_native_window_hook(
      [this, self = created->get()](std::string_view other, window_options const& o,
                                     std::function<void(context&)> body) {
        _window(other, o, body, self);
      });
    auto const can_place = std::string_view{SDL_GetCurrentVideoDriver()} != "wayland";
    // A program cannot place windows on Wayland: the compositor does.
    if (options.placed && can_place && parent_window != nullptr) {
      int px = 0;
      int py = 0;
      SDL_GetWindowPosition(parent_window->_handle.get(), &px, &py);
      SDL_SetWindowPosition((*created)->_handle.get(), px + static_cast<int>(options.from.x),
                            py + static_cast<int>(options.from.y));
    }
    (*created)->_order = ++_created;
    (*created)->_key = key;
#ifdef MM_UI_DND
    if (parent_window != nullptr && popup == nullptr) {
      _dnd_prepare();
    }
#endif
    (*created)->_parent_key = parent_window != nullptr ? parent_window->_key : 0U;
    found = _windows.emplace(key, std::move(*created)).first;
    if (auto const kept = _layouts.find(key); kept != _layouts.end() && _layout_window(*found->second)) {
      (void)found->second->_ui.load_layout(kept->second);
    }
  }
  auto& w = *found->second;
  if (w._seen == _frame) {
    return;  // already declared in this frame
  }
#ifdef MM_UI_LAYER
  if (layer != nullptr && w._layer != nullptr) {
    w._take_layer_options(*layer->options);
  }
#endif
  w._seen = _frame;
  w._open = options.open;
  if (popup != nullptr) {
    if (options.open == nullptr) {
      w._open = &w._popup_sink;
    }
    w._popup_move(*popup);
    if (parent != nullptr) {
      w._ui.theme = popup->style_theme != nullptr ? *popup->style_theme : parent->_ui.theme;
      w._ui.theme.background.a = 0.0F;
    }
  }
  auto capture = _captures.find(key);
  if (auto const drawn = w.render(declare, [this] { _pump(0); }, capture != _captures.end() ? &capture->second : nullptr,
                                  &_fonts, &_atlas, &_images, &_image_atlas);
      !drawn) {
    _fail("a frame failed", drawn.error());
  }
#ifdef MM_UI_DND
  if (auto const pane = w._ui.host().take_card_drag(); pane != 0U) {
    _start_card_drag(w, pane);
  }
#endif
}

#if defined(MM_UI_DND)
MM_UI_INLINE void gui::_start_card_drag(native_window& card, id_type pane) {
  if (_dnd == nullptr || _dnd->active() || card._parent_key == 0U) {
    return;
  }
  // The drag shows the card itself, darkened: its next frame is read back
  // and the drag starts with that picture (the press is still held).
  for (auto& entry : _windows) {
    if (entry.second.get() == &card) {
      auto const key = entry.first;
      _captures[key] = {0.0, [this, key, pane](gfx::extent2 extent, std::span<std::byte const> bytes) {
                          _begin_card_drag(key, pane, extent, bytes);
                        }};
      card._force = true;
      return;
    }
  }
}
#endif

#if defined(MM_UI_DND)
MM_UI_INLINE void gui::_begin_card_drag(
    id_type key,
    id_type pane,
    gfx::extent2 extent,
    std::span<std::byte const> bytes) {
  auto const found = _windows.find(key);
  if (found == _windows.end() || _dnd == nullptr || _dnd->active() || found->second->_parent_key == 0U) {
    return;
  }
  auto& card = *found->second;
  auto const w = static_cast<int>(extent.width);
  auto const h = static_cast<int>(extent.height);
  dnd_host::icon icon;
  if (w > 0 && h > 0 && bytes.size() >= static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4U) {
    // Scaled down to at most 320 x 200 (box average).
    auto const k = std::max({1, (w + 319) / 320, (h + 199) / 200});
    icon.width = std::max(1, w / k);
    icon.height = std::max(1, h / k);
    icon.pixels.resize(static_cast<std::size_t>(icon.width) * static_cast<std::size_t>(icon.height));
    auto const* src = reinterpret_cast<std::uint8_t const*>(bytes.data());
    for (auto y = 0; y < icon.height; ++y) {
      for (auto x = 0; x < icon.width; ++x) {
        std::uint32_t sum[4] = {0, 0, 0, 0};
        for (auto dy = 0; dy < k; ++dy) {
          for (auto dx = 0; dx < k; ++dx) {
            auto const* p = src + (static_cast<std::size_t>(y * k + dy) * static_cast<std::size_t>(w) +
                                   static_cast<std::size_t>(x * k + dx)) * 4U;
            for (auto c = 0; c < 4; ++c) {
              sum[c] += p[c];
            }
          }
        }
        auto const n = static_cast<std::uint32_t>(k * k);
        std::uint32_t out = 0;
        for (auto c = 0; c < 4; ++c) {
          auto v = sum[c] / n;
          out |= std::min<std::uint32_t>(v, 255U) << (8 * c);  // as it was: premultiplied, corners stay clear
        }
        icon.pixels[static_cast<std::size_t>(y) * static_cast<std::size_t>(icon.width) + static_cast<std::size_t>(x)] = out;
      }
    }
  } else {
    auto const size = card._ui.viewport_size();
    auto const side = [](float v, float low, float high) { return static_cast<int>(std::clamp(v, low, high)); };
    icon.width = side(size.x, 64.0F, 320.0F);
    icon.height = side(size.y, 32.0F, 200.0F);
  }
  if (_dnd->start(static_cast<wl_surface*>(card.wayland_surface()), icon)) {
    _dnd_pane = pane;
    _dnd_parent = card._parent_key;
    card._dimmed = true;  // the card stays where it is, darkened, while its picture is dragged
    card._force = true;
  }
}
#endif

#if defined(MM_UI_DND)
MM_UI_INLINE void gui::_dnd_prepare() {
  if (_dnd == nullptr && !_dnd_checked) {
    _dnd_checked = true;
    _dnd = dnd_host::create({
      .moved = [this](wl_surface* surface, vec2 point) { return _card_moved(surface, point); },
      .left = [this] { _card_left(); },
      .dropped = [this] { _card_dropped(); },
      .ended = [this] {
        _card_left();
        _dnd_pane = 0U;
        for (auto& entry : _windows) {
          if (entry.second->_dimmed) {
            entry.second->_dimmed = false;
            entry.second->_force = true;
          }
        }
      },
      .wake = [this] { wake(); }});
  }
}
#endif

#if defined(MM_UI_DND)
MM_UI_INLINE auto gui::_window_of_surface(wl_surface* surface) -> native_window* {
  for (auto& entry : _windows) {
    if (entry.second->wayland_surface() == surface) {
      return entry.second.get();
    }
  }
  return nullptr;
}
#endif

#if defined(MM_UI_DND)
MM_UI_INLINE auto gui::_card_parent() -> native_window* {
  auto const found = _windows.find(_dnd_parent);
  return found == _windows.end() ? nullptr : found->second.get();
}
#endif

#if defined(MM_UI_DND)
MM_UI_INLINE bool gui::_card_moved(wl_surface* surface, vec2 point) {
  return _card_moved_in(_window_of_surface(surface), point);
}
#endif

#if defined(MM_UI_DND)
MM_UI_INLINE bool gui::_card_moved_in(native_window* window, vec2 point) {
  if (window == nullptr || _dnd_pane == 0U) {
    return false;
  }
  if (window != _card_parent() && !_panel_registry.has(_dnd_pane)) {
    return false;
  }
  if (_dnd_over != window) {
    _card_left();
    _dnd_over = window;
  }
  window->_ui.host().foreign_drag(_dnd_pane, point);
  window->_force = true;
  return true;
}
#endif

#if defined(MM_UI_DND)
MM_UI_INLINE void gui::_card_left() {
  if (_dnd_over != nullptr) {
    for (auto const& entry : _windows) {
      if (entry.second.get() == _dnd_over) {
        _dnd_over->_ui.host().foreign_drag_end();
        _dnd_over->_force = true;
      }
    }
    _dnd_over = nullptr;
  }
}
#endif

#if defined(MM_UI_DND)
MM_UI_INLINE void gui::_card_dropped() {
  auto* const target = _dnd_over;
  if (target == nullptr) {
    return;
  }
  auto const docked = target->_ui.host().foreign_drop();
  target->_force = true;
  auto* const parent = _card_parent();
  if (docked && parent != nullptr && parent != target) {
    parent->_ui.host().release_card(_dnd_pane);
    parent->_force = true;
  }
  _dnd_over = nullptr;
}
#endif

MM_UI_INLINE auto gui::_parent_for(window_options const& options, native_window* from) const -> SDL_Window* {
  if (from != nullptr) {
    return from->_handle.get();
  }
  if (!options.floating || !_config.floating_parent) {
    return nullptr;
  }
  native_window const* oldest = nullptr;
  for (auto const& entry : _windows) {
    if (oldest == nullptr || entry.second->_order < oldest->_order) {
      oldest = entry.second.get();
    }
  }
  return oldest != nullptr ? oldest->_handle.get() : nullptr;
}

MM_UI_INLINE bool gui::_start_dialog(std::string const& id, dialog_kind kind, dialog_options options) {
  void* parent = nullptr;
  if (!options.parent.empty()) {
    auto const found = _windows.find(hash_id(options.parent));
    parent = found == _windows.end() ? nullptr : found->second->_handle.get();
  }
  return _dialogs.start(id, dialog_request{.kind = kind, .options = std::move(options), .parent_handle = parent});
}

MM_UI_INLINE void gui::_fail(char const* what, gfx::error const& reason) {
  if (_failure.empty()) {
    _failure = what;
    _error = reason;
  }
}
#endif

}  // namespace mm::ui

#pragma once

// Drag between the windows of one program (opt-in, MM_UI_DND, Wayland only,
// needs libwayland-client). A card (a torn-off pane) cannot see the pointer over
// another window, and a program cannot place its windows on Wayland. So a drag
// of the card bar becomes a drag of the window system (wl_data_device): the
// compositor then tells the window under the pointer where the pointer is, and
// the host passes it on (`context::foreign_drag`). Nothing but a marker travels:
// the data is in the program.
//
// SDL has a data device of its own on the same seat, and for every drag it
// answers "no" to the offer, which cancels our answer. So we accept again on
// every motion. The listeners run on the default queue of SDL's display, inside
// its event pump; `wake` makes an idle loop run.

#include <SDL3/SDL.h>
#include <wayland-client.h>

#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>

#include "math.hpp"

namespace mm::ui {

class dnd_host {
public:
  struct handlers {
    // The drag is over a surface of the program. True: it may drop there.
    std::function<bool(wl_surface*, vec2)> moved;
    std::function<void()> left;
    std::function<void()> dropped;  // released over the last surface
    std::function<void()> ended;    // done or cancelled (after `dropped`, or alone)
    std::function<void()> wake;
  };

  dnd_host(dnd_host const&) = delete;
  dnd_host& operator=(dnd_host const&) = delete;

  // What the user holds while the drag runs: a translucent card, `width` x
  // `height` pixels, with a bar along the top. The colour is premultiplied
  // ARGB8888. No size: no image.
  struct icon {
    int width{0};
    int height{0};
    std::uint32_t argb{0x99'ccccdd};
    // The picture to show (premultiplied ARGB8888, width * height values). Empty: the plain card.
    std::vector<std::uint32_t> pixels;
  };

  ~dnd_host();

  // Null when SDL is not on Wayland or the compositor has no data device.
  [[nodiscard]] static std::unique_ptr<dnd_host> create(handlers on);

  [[nodiscard]] bool active() const noexcept { return _active; }

  // Some compositors (Hyprland) give the enter, motion and drop only to the
  // first data device of the client, which is SDL's. Then SDL's drop events
  // carry the drag (it accepts `text/plain`), and the end waits for them.
  [[nodiscard]] bool own_events() const noexcept { return _own_enter; }
  void flush();

  // Starts the drag from `origin` (the surface that got the press). False when
  // the button is not down, or a drag is running.
  [[nodiscard]] bool start(wl_surface* origin, icon const& image);

private:
  dnd_host() = default;

  static constexpr auto mime = "application/x-mm-ui-card";

  static void _on_global(void* data, wl_registry* registry, std::uint32_t name, char const* interface,
                         std::uint32_t version);

  static void _on_capabilities(void* data, wl_seat* seat, std::uint32_t capabilities);

  // The serial of the press is what `start_drag` needs; SDL does not give it.
  static void _on_button(void* data, wl_pointer*, std::uint32_t serial, std::uint32_t, std::uint32_t,
                         std::uint32_t state);

  static void _on_offer(void*, wl_data_device*, wl_data_offer* offer);
  static void _on_enter(void* data, wl_data_device*, std::uint32_t serial, wl_surface* surface, wl_fixed_t x,
                        wl_fixed_t y, wl_data_offer* offer);
  static void _on_motion(void* data, wl_data_device*, std::uint32_t, wl_fixed_t x, wl_fixed_t y);
  static void _on_leave(void* data, wl_data_device*);
  static void _on_drop(void* data, wl_data_device*);
  static void _on_selection(void*, wl_data_device*, wl_data_offer* offer);

  static void _on_target(void*, wl_data_source*, char const*) {}
  static void _on_send(void*, wl_data_source*, char const*, int fd) { close(fd); }  // nothing travels
  static void _on_performed(void* data, wl_data_source*);
  static void _on_finished(void* data, wl_data_source*);
  static void _on_cancelled(void* data, wl_data_source*);

  // The answer to the offer: SDL's device says no at each enter, so ours is
  // given again at each motion.
  void _answer(wl_surface* surface, vec2 point);

  // A shared memory buffer with the picture; null without a compositor or shm.
  wl_surface* _make_icon(icon const& image);

  // Rounded corners (radius 6) and a darker bar (14 rows) along the top.
  static void _paint_icon(std::uint32_t* pixels, icon const& image);

  void _drop_icon();

  void _end();

  void _drop_offer();

  void _wake() const;

  static constexpr wl_data_offer_listener _offer_listener{
    [](void*, wl_data_offer*, char const*) {}, [](void*, wl_data_offer*, std::uint32_t) {},
    [](void*, wl_data_offer*, std::uint32_t) {}};

  handlers _on;
  wl_data_device_manager* _manager{nullptr};
  wl_seat* _seat{nullptr};
  wl_compositor* _compositor{nullptr};
  wl_shm* _shm{nullptr};
  wl_surface* _icon{nullptr};
  wl_buffer* _icon_buffer{nullptr};
  wl_data_device* _device{nullptr};
  wl_pointer* _pointer{nullptr};
  wl_data_source* _source{nullptr};
  wl_data_offer* _offer{nullptr};
  wl_surface* _surface{nullptr};
  std::uint32_t _serial{0};
  std::uint32_t _press_serial{0};
  bool _pressed{false};
  bool _active{false};
  bool _finished{false};
  bool _own_enter{false};
  bool _performed{false};
  bool _end_pending{false};
  bool _flushing{false};
  bool _accepting{false};
};

#ifdef MM_UI_BODIES
MM_UI_INLINE dnd_host::~dnd_host() {
  _drop_icon();
  if (_shm != nullptr) {
    wl_shm_destroy(_shm);
  }
  if (_compositor != nullptr) {
    wl_compositor_destroy(_compositor);
  }
  _drop_offer();
  if (_source != nullptr) {
    wl_data_source_destroy(_source);
  }
  if (_device != nullptr) {
    wl_data_device_release(_device);
  }
  if (_pointer != nullptr) {
    wl_pointer_release(_pointer);
  }
  if (_seat != nullptr) {
    wl_seat_release(_seat);
  }
  if (_manager != nullptr) {
    wl_data_device_manager_destroy(_manager);
  }
}

MM_UI_INLINE auto dnd_host::create(handlers on) -> std::unique_ptr<dnd_host> {
  auto* const display = static_cast<wl_display*>(
    SDL_GetPointerProperty(SDL_GetGlobalProperties(), SDL_PROP_GLOBAL_VIDEO_WAYLAND_WL_DISPLAY_POINTER, nullptr));
  if (display == nullptr) {
    return nullptr;
  }
  auto host = std::unique_ptr<dnd_host>{new dnd_host};
  host->_on = std::move(on);
  auto* const registry = wl_display_get_registry(display);
  static wl_registry_listener const listener{&dnd_host::_on_global, [](void*, wl_registry*, std::uint32_t) {}};
  wl_registry_add_listener(registry, &listener, host.get());
  wl_display_roundtrip(display);
  wl_registry_destroy(registry);
  if (host->_manager == nullptr || host->_seat == nullptr) {
    return nullptr;
  }
  host->_device = wl_data_device_manager_get_data_device(host->_manager, host->_seat);
  static wl_data_device_listener const device_listener{
    &dnd_host::_on_offer, &dnd_host::_on_enter, &dnd_host::_on_leave,
    &dnd_host::_on_motion, &dnd_host::_on_drop, &dnd_host::_on_selection};
  wl_data_device_add_listener(host->_device, &device_listener, host.get());
  wl_display_roundtrip(display);
  return host;
}

MM_UI_INLINE void dnd_host::flush() {
  if (_end_pending) {
    _end_pending = false;
    if (_performed && _on.dropped) {  // SDL has the events of the drop, but only the source says it was a drop
      _on.dropped();
    }
    _flushing = true;
    _end();
    _flushing = false;
  }
}

MM_UI_INLINE bool dnd_host::start(wl_surface* origin, icon const& image) {
  if (_active || !_pressed || origin == nullptr) {
    return false;
  }
  _source = wl_data_device_manager_create_data_source(_manager);
  static wl_data_source_listener const listener{&dnd_host::_on_target, &dnd_host::_on_send,
                                                &dnd_host::_on_cancelled, &dnd_host::_on_performed,
                                                &dnd_host::_on_finished, [](void*, wl_data_source*, std::uint32_t) {}};
  wl_data_source_add_listener(_source, &listener, this);
  wl_data_source_offer(_source, mime);
  wl_data_source_offer(_source, "text/plain");  // SDL answers this one, so it sees the drag where our device gets nothing
  _own_enter = false;
  _performed = false;
  _end_pending = false;
  wl_data_source_set_actions(_source, WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE);
  auto* const surface = _make_icon(image);
  wl_data_device_start_drag(_device, _source, origin, surface, _press_serial);
  if (surface != nullptr) {
    wl_surface_attach(surface, _icon_buffer, 0, 0);
    wl_surface_damage(surface, 0, 0, image.width, image.height);
    wl_surface_commit(surface);
  }
  _active = true;
  _finished = false;
  return true;
}

MM_UI_INLINE void dnd_host::_on_global(
    void* data,
    wl_registry* registry,
    std::uint32_t name,
    char const* interface,
    std::uint32_t version) {
  auto& self = *static_cast<dnd_host*>(data);
  if (std::strcmp(interface, "wl_data_device_manager") == 0) {
    self._manager = static_cast<wl_data_device_manager*>(
      wl_registry_bind(registry, name, &wl_data_device_manager_interface, std::min(version, 3U)));
  } else if (std::strcmp(interface, "wl_compositor") == 0) {
    self._compositor = static_cast<wl_compositor*>(
      wl_registry_bind(registry, name, &wl_compositor_interface, std::min(version, 4U)));
  } else if (std::strcmp(interface, "wl_shm") == 0) {
    self._shm = static_cast<wl_shm*>(wl_registry_bind(registry, name, &wl_shm_interface, 1U));
  } else if (std::strcmp(interface, "wl_seat") == 0 && self._seat == nullptr) {
    self._seat = static_cast<wl_seat*>(wl_registry_bind(registry, name, &wl_seat_interface, std::min(version, 5U)));
    static wl_seat_listener const seat_listener{&dnd_host::_on_capabilities, [](void*, wl_seat*, char const*) {}};
    wl_seat_add_listener(self._seat, &seat_listener, &self);
  }
}

MM_UI_INLINE void dnd_host::_on_capabilities(void* data, wl_seat* seat, std::uint32_t capabilities) {
  auto& self = *static_cast<dnd_host*>(data);
  auto const has = (capabilities & WL_SEAT_CAPABILITY_POINTER) != 0U;
  if (has && self._pointer == nullptr) {
    static wl_pointer_listener const listener = [] {
      wl_pointer_listener on{};  // the seat is bound at version 5: the later events are never sent
      on.enter = [](void*, wl_pointer*, std::uint32_t, wl_surface*, wl_fixed_t, wl_fixed_t) {};
      on.leave = [](void*, wl_pointer*, std::uint32_t, wl_surface*) {};
      on.motion = [](void*, wl_pointer*, std::uint32_t, wl_fixed_t, wl_fixed_t) {};
      on.button = &dnd_host::_on_button;
      on.axis = [](void*, wl_pointer*, std::uint32_t, std::uint32_t, wl_fixed_t) {};
      on.frame = [](void*, wl_pointer*) {};
      on.axis_source = [](void*, wl_pointer*, std::uint32_t) {};
      on.axis_stop = [](void*, wl_pointer*, std::uint32_t, std::uint32_t) {};
      on.axis_discrete = [](void*, wl_pointer*, std::uint32_t, std::int32_t) {};
      return on;
    }();
    self._pointer = wl_seat_get_pointer(seat);
    wl_pointer_add_listener(self._pointer, &listener, &self);
  } else if (!has && self._pointer != nullptr) {
    wl_pointer_release(self._pointer);
    self._pointer = nullptr;
    self._pressed = false;
  }
}

MM_UI_INLINE void dnd_host::_on_button(
    void* data,
    wl_pointer*,
    std::uint32_t serial,
    std::uint32_t,
    std::uint32_t,
    std::uint32_t state) {
  auto& self = *static_cast<dnd_host*>(data);
  self._pressed = state == WL_POINTER_BUTTON_STATE_PRESSED;
  if (self._pressed) {
    self._press_serial = serial;
  }
}

MM_UI_INLINE void dnd_host::_on_offer(void*, wl_data_device*, wl_data_offer* offer) {
  wl_data_offer_add_listener(offer, &_offer_listener, nullptr);
}

MM_UI_INLINE void dnd_host::_on_enter(
    void* data,
    wl_data_device*,
    std::uint32_t serial,
    wl_surface* surface,
    wl_fixed_t x,
    wl_fixed_t y,
    wl_data_offer* offer) {
  auto& self = *static_cast<dnd_host*>(data);
  self._own_enter = true;
  self._drop_offer();
  self._offer = offer;
  self._serial = serial;
  self._answer(surface, {static_cast<float>(wl_fixed_to_double(x)), static_cast<float>(wl_fixed_to_double(y))});
}

MM_UI_INLINE void dnd_host::_on_motion(void* data, wl_data_device*, std::uint32_t, wl_fixed_t x, wl_fixed_t y) {
  auto& self = *static_cast<dnd_host*>(data);
  self._answer(self._surface, {static_cast<float>(wl_fixed_to_double(x)), static_cast<float>(wl_fixed_to_double(y))});
}

MM_UI_INLINE void dnd_host::_on_leave(void* data, wl_data_device*) {
  auto& self = *static_cast<dnd_host*>(data);
  self._drop_offer();
  self._surface = nullptr;
  if (self._on.left) {
    self._on.left();
  }
  self._wake();
}

MM_UI_INLINE void dnd_host::_on_drop(void* data, wl_data_device*) {
  auto& self = *static_cast<dnd_host*>(data);
  if (self._on.dropped) {
    self._on.dropped();
  }
  if (self._offer != nullptr && self._accepting) {
    wl_data_offer_finish(self._offer);
  }
  self._wake();
}

MM_UI_INLINE void dnd_host::_on_selection(void*, wl_data_device*, wl_data_offer* offer) {
  if (offer != nullptr) {
    wl_data_offer_destroy(offer);  // the clipboard is SDL's
  }
}

MM_UI_INLINE void dnd_host::_on_performed(void* data, wl_data_source*) { static_cast<dnd_host*>(data)->_performed = true; }

MM_UI_INLINE void dnd_host::_on_finished(void* data, wl_data_source*) {
  auto& self = *static_cast<dnd_host*>(data);
  self._finished = true;
  self._end();
}

MM_UI_INLINE void dnd_host::_on_cancelled(void* data, wl_data_source*) {
  auto& self = *static_cast<dnd_host*>(data);
  if (!self._finished) {  // a compositor may cancel after finish
    self._end();
  }
}

MM_UI_INLINE void dnd_host::_answer(wl_surface* surface, vec2 point) {
  _surface = surface;
  _accepting = _on.moved && _on.moved(surface, point);
  if (_offer != nullptr) {
    wl_data_offer_accept(_offer, _serial, _accepting ? mime : nullptr);
    auto const actions = _accepting ? static_cast<std::uint32_t>(WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE) : 0U;
    wl_data_offer_set_actions(_offer, actions, actions);
  }
  _wake();
}

MM_UI_INLINE auto dnd_host::_make_icon(icon const& image) -> wl_surface* {
  constexpr auto max_side = 1024;
  if (image.width <= 0 || image.height <= 0 || image.width > max_side || image.height > max_side ||
      _compositor == nullptr || _shm == nullptr) {
    return nullptr;
  }
  auto const stride = image.width * 4;
  auto const bytes = static_cast<std::size_t>(stride) * static_cast<std::size_t>(image.height);
  auto const fd = memfd_create("mm-ui-drag-icon", MFD_CLOEXEC);
  if (fd < 0) {
    return nullptr;
  }
  void* memory = MAP_FAILED;
  if (ftruncate(fd, static_cast<off_t>(bytes)) == 0) {
    memory = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  }
  if (memory == MAP_FAILED) {
    close(fd);
    return nullptr;
  }
  _paint_icon(static_cast<std::uint32_t*>(memory), image);
  munmap(memory, bytes);
  auto* const pool = wl_shm_create_pool(_shm, fd, static_cast<std::int32_t>(bytes));
  _icon_buffer = wl_shm_pool_create_buffer(pool, 0, image.width, image.height, stride, WL_SHM_FORMAT_ARGB8888);
  wl_shm_pool_destroy(pool);
  close(fd);
  _icon = wl_compositor_create_surface(_compositor);
  return _icon;
}

MM_UI_INLINE void dnd_host::_paint_icon(std::uint32_t* pixels, icon const& image) {
  if (image.pixels.size() == static_cast<std::size_t>(image.width) * static_cast<std::size_t>(image.height)) {
    std::copy(image.pixels.begin(), image.pixels.end(), pixels);
    return;
  }
  constexpr auto radius = 6;
  constexpr auto bar = 14;
  auto const scale = [](std::uint32_t colour, std::uint32_t num, std::uint32_t den) {
    std::uint32_t out = 0;
    for (auto shift = 0U; shift < 32U; shift += 8U) {
      out |= (((colour >> shift) & 0xffU) * num / den) << shift;
    }
    return out;
  };
  auto const bar_colour = scale(image.argb, 3U, 4U);
  for (auto y = 0; y < image.height; ++y) {
    for (auto x = 0; x < image.width; ++x) {
      auto const cx = std::clamp(x, radius, image.width - 1 - radius);
      auto const cy = std::clamp(y, radius, image.height - 1 - radius);
      auto const dx = x - cx;
      auto const dy = y - cy;
      auto const inside = dx * dx + dy * dy <= radius * radius;
      pixels[static_cast<std::size_t>(y) * static_cast<std::size_t>(image.width) + static_cast<std::size_t>(x)] =
        !inside ? 0U : (y < bar ? bar_colour : image.argb);
    }
  }
}

MM_UI_INLINE void dnd_host::_drop_icon() {
  if (_icon != nullptr) {
    wl_surface_destroy(_icon);
    _icon = nullptr;
  }
  if (_icon_buffer != nullptr) {
    wl_buffer_destroy(_icon_buffer);
    _icon_buffer = nullptr;
  }
}

MM_UI_INLINE void dnd_host::_end() {
  if (!_own_enter && !_flushing && _active) {  // SDL's drop events are still in its queue: end after them
    _end_pending = true;
    _wake();
    return;
  }
  if (_source != nullptr) {
    wl_data_source_destroy(_source);
    _source = nullptr;
  }
  _drop_icon();
  _active = false;
  if (_on.ended) {
    _on.ended();
  }
  _wake();
}

MM_UI_INLINE void dnd_host::_drop_offer() {
  if (_offer != nullptr) {
    wl_data_offer_destroy(_offer);
    _offer = nullptr;
  }
  _accepting = false;
}

MM_UI_INLINE void dnd_host::_wake() const {
  if (_on.wake) {
    _on.wake();
  }
}
#endif

}  // namespace mm::ui

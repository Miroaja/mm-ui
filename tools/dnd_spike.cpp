// Spike: does a wl_data_device drag between two windows of one SDL client work
// next to SDL's own data device? Two windows; a press in the left one starts a
// drag; every event of our device is logged.
#include <SDL3/SDL.h>
#include <wayland-client.h>

#include <cstdint>
#include <cstdio>
#include <unistd.h>
#include <cstring>
#include <map>

static wl_data_device_manager* manager;
static wl_seat* seat;
static wl_data_device* device;
static wl_pointer* pointer;
static wl_data_source* source;
static wl_surface* focus_surface;
static std::map<wl_surface*, char const*> names;
static char const* const mime = "application/x-mm-ui-card";
static int accepts = 0;
static wl_data_offer* current;
static std::uint32_t enter_serial;

static char const* name_of(wl_surface* s) { return names.count(s) ? names[s] : "?"; }

static void offer_mime(void*, wl_data_offer*, char const* m) { std::printf("  offer mime %s\n", m); }
static void offer_actions(void*, wl_data_offer*, std::uint32_t a) { std::printf("  offer source_actions %u\n", a); }
static void offer_action(void*, wl_data_offer*, std::uint32_t a) { std::printf("  offer action %u\n", a); }
static wl_data_offer_listener const offer_listener{offer_mime, offer_actions, offer_action};

static void dd_offer(void*, wl_data_device*, wl_data_offer* o) {
  std::printf("dd data_offer\n");
  wl_data_offer_add_listener(o, &offer_listener, nullptr);
}
static void dd_enter(void*, wl_data_device*, std::uint32_t serial, wl_surface* s, wl_fixed_t x, wl_fixed_t y,
                     wl_data_offer* o) {
  std::printf("dd enter %s %.1f %.1f offer=%d\n", name_of(s), wl_fixed_to_double(x), wl_fixed_to_double(y), o != nullptr);
  current = o;
  enter_serial = serial;
  if (o != nullptr) {
    wl_data_offer_accept(o, serial, mime);
    wl_data_offer_set_actions(o, WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE, WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE);
    ++accepts;
  }
}
static void dd_leave(void*, wl_data_device*) { std::printf("dd leave\n"); }
static void dd_motion(void*, wl_data_device*, std::uint32_t, wl_fixed_t x, wl_fixed_t y) {
  std::printf("dd motion %.1f %.1f\n", wl_fixed_to_double(x), wl_fixed_to_double(y));
  if (current != nullptr) {
    wl_data_offer_accept(current, enter_serial, mime);
    wl_data_offer_set_actions(current, WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE, WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE);
  }
}
static void dd_drop(void*, wl_data_device*) {
  std::printf("dd DROP\n");
  if (current != nullptr) { wl_data_offer_finish(current); }
}
static void dd_selection(void*, wl_data_device*, wl_data_offer*) {}
static wl_data_device_listener const device_listener{dd_offer, dd_enter, dd_leave, dd_motion, dd_drop, dd_selection};

static void src_target(void*, wl_data_source*, char const* m) { std::printf("src target %s\n", m ? m : "(none)"); }
static void src_send(void*, wl_data_source*, char const*, int fd) { std::printf("src send\n"); close(fd); }
static void src_cancelled(void*, wl_data_source*) { std::printf("src CANCELLED\n"); }
static void src_performed(void*, wl_data_source*) { std::printf("src drop_performed\n"); }
static void src_finished(void*, wl_data_source*) { std::printf("src FINISHED\n"); }
static void src_action(void*, wl_data_source*, std::uint32_t a) { std::printf("src action %u\n", a); }
static wl_data_source_listener const source_listener{src_target, src_send, src_cancelled, src_performed, src_finished, src_action};

static void p_enter(void*, wl_pointer*, std::uint32_t, wl_surface* s, wl_fixed_t, wl_fixed_t) {
  focus_surface = s;
  std::printf("ptr enter %s\n", name_of(s));
}
static void p_leave(void*, wl_pointer*, std::uint32_t, wl_surface*) { std::printf("ptr leave\n"); }
static void p_motion(void*, wl_pointer*, std::uint32_t, wl_fixed_t, wl_fixed_t) {}
static void p_button(void*, wl_pointer*, std::uint32_t serial, std::uint32_t, std::uint32_t, std::uint32_t state) {
  std::printf("ptr button state=%u serial=%u on %s\n", state, serial, name_of(focus_surface));
  if (state == 1 && focus_surface != nullptr && source == nullptr) {
    source = wl_data_device_manager_create_data_source(manager);
    wl_data_source_add_listener(source, &source_listener, nullptr);
    wl_data_source_offer(source, mime);
    wl_data_source_set_actions(source, WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE);
    wl_data_device_start_drag(device, source, focus_surface, nullptr, serial);
    std::printf("start_drag\n");
  }
}
static void p_axis(void*, wl_pointer*, std::uint32_t, std::uint32_t, wl_fixed_t) {}
static void p_frame(void*, wl_pointer*) {}
static void p_axis_source(void*, wl_pointer*, std::uint32_t) {}
static void p_axis_stop(void*, wl_pointer*, std::uint32_t, std::uint32_t) {}
static void p_axis_discrete(void*, wl_pointer*, std::uint32_t, std::int32_t) {}
static wl_pointer_listener const pointer_listener{p_enter, p_leave, p_motion, p_button, p_axis, p_frame,
                                                  p_axis_source, p_axis_stop, p_axis_discrete, nullptr, nullptr};


static void seat_caps(void*, wl_seat* s, std::uint32_t caps) {
  std::printf("seat caps %u\n", caps);
  if ((caps & WL_SEAT_CAPABILITY_POINTER) != 0U && pointer == nullptr) {
    pointer = wl_seat_get_pointer(s);
    wl_pointer_add_listener(pointer, &pointer_listener, nullptr);
  }
}
static void seat_name(void*, wl_seat*, char const*) {}

static void global(void*, wl_registry* r, std::uint32_t name, char const* i, std::uint32_t v) {
  if (!std::strcmp(i, "wl_data_device_manager")) manager = static_cast<wl_data_device_manager*>(wl_registry_bind(r, name, &wl_data_device_manager_interface, v < 3 ? v : 3));
  else if (!std::strcmp(i, "wl_seat")) seat = static_cast<wl_seat*>(wl_registry_bind(r, name, &wl_seat_interface, v < 5 ? v : 5));
}
static void global_remove(void*, wl_registry*, std::uint32_t) {}

int main() {
  SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "wayland");
  SDL_Init(SDL_INIT_VIDEO);
  SDL_Window* win[2];
  SDL_Renderer* ren[2];
  for (int k = 0; k < 2; ++k) {
    SDL_CreateWindowAndRenderer(k ? "B" : "A", 400, 300, 0, &win[k], &ren[k]);
  }
  auto* display = static_cast<wl_display*>(SDL_GetPointerProperty(SDL_GetGlobalProperties(), SDL_PROP_GLOBAL_VIDEO_WAYLAND_WL_DISPLAY_POINTER, nullptr));
  auto* reg = wl_display_get_registry(display);
  static wl_registry_listener const rl{global, global_remove};
  wl_registry_add_listener(reg, &rl, nullptr);
  wl_display_roundtrip(display);
  device = wl_data_device_manager_get_data_device(manager, seat);
  wl_data_device_add_listener(device, &device_listener, nullptr);
  static wl_seat_listener const sl{seat_caps, seat_name};
  wl_seat_add_listener(seat, &sl, nullptr);
  for (int k = 0; k < 2; ++k) {
    auto* s = static_cast<wl_surface*>(SDL_GetPointerProperty(SDL_GetWindowProperties(win[k]), SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, nullptr));
    names[s] = k ? "B" : "A";
  }
  auto const end = SDL_GetTicks() + 12000;
  while (SDL_GetTicks() < end) {
    SDL_Event e;
    while (SDL_PollEvent(&e)) {}
    for (int k = 0; k < 2; ++k) {
      SDL_SetRenderDrawColor(ren[k], k ? 40 : 200, 80, 120, 255);
      SDL_RenderClear(ren[k]);
      SDL_RenderPresent(ren[k]);
    }
    SDL_Delay(5);
  }
  std::printf("accepts=%d\n", accepts);
  return 0;
}

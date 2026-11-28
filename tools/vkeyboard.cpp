// A test tool: a virtual keyboard for a headless sway (zwp_virtual_keyboard_v1).
//   vkeyboard KEY...     each KEY is pressed and released: a letter, a digit,
//                        Tab, Return, Space, BackSpace or Escape
// The two protocol interfaces are written by hand (no xml needed); the keymap
// comes from libxkbcommon (the default names, a us layout).
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

#include <sys/mman.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace {

wl_interface manager_interface{};
wl_interface keyboard_interface{};
wl_message manager_requests[2]{};
wl_message keyboard_requests[4]{};
wl_interface const* create_types[2]{};
wl_interface const* no_types[4]{};

void build_interfaces() {
  create_types[0] = &wl_seat_interface;
  create_types[1] = &keyboard_interface;
  manager_requests[0] = {"create_virtual_keyboard", "on", create_types};
  manager_requests[1] = {"destroy", "", no_types};
  manager_interface = {"zwp_virtual_keyboard_manager_v1", 1, 1, manager_requests, 0, nullptr};
  keyboard_requests[0] = {"keymap", "uhu", no_types};
  keyboard_requests[1] = {"key", "uuu", no_types};
  keyboard_requests[2] = {"modifiers", "uuuu", no_types};
  keyboard_requests[3] = {"destroy", "", no_types};
  keyboard_interface = {"zwp_virtual_keyboard_v1", 1, 4, keyboard_requests, 0, nullptr};
}

wl_seat* seat = nullptr;
wl_proxy* manager = nullptr;

void on_global(void*, wl_registry* registry, std::uint32_t name, char const* interface, std::uint32_t) {
  if (std::strcmp(interface, "wl_seat") == 0) {
    seat = static_cast<wl_seat*>(wl_registry_bind(registry, name, &wl_seat_interface, 1U));
  } else if (std::strcmp(interface, "zwp_virtual_keyboard_manager_v1") == 0) {
    manager = static_cast<wl_proxy*>(wl_registry_bind(registry, name, &manager_interface, 1U));
  }
}
void on_remove(void*, wl_registry*, std::uint32_t) {}
wl_registry_listener const listener{on_global, on_remove};

// Linux input event codes.
int evdev_code(std::string const& key) {
  static char const row_q[] = "qwertyuiop";
  static char const row_a[] = "asdfghjkl";
  static char const row_z[] = "zxcvbnm";
  if (key.size() == 1) {
    auto const c = key[0];
    for (auto i = 0; row_q[i] != 0; ++i) {
      if (row_q[i] == c) return 16 + i;
    }
    for (auto i = 0; row_a[i] != 0; ++i) {
      if (row_a[i] == c) return 30 + i;
    }
    for (auto i = 0; row_z[i] != 0; ++i) {
      if (row_z[i] == c) return 44 + i;
    }
    if (c >= '1' && c <= '9') return 2 + (c - '1');
    if (c == '0') return 11;
  }
  if (key == "Tab") return 15;
  if (key == "Return") return 28;
  if (key == "Space") return 57;
  if (key == "BackSpace") return 14;
  if (key == "Escape") return 1;
  return -1;
}

}  // namespace

int main(int argc, char** argv) {
  build_interfaces();
  auto* display = wl_display_connect(nullptr);
  if (display == nullptr) {
    std::fputs("vkeyboard: no display\n", stderr);
    return 1;
  }
  auto* registry = wl_display_get_registry(display);
  wl_registry_add_listener(registry, &listener, nullptr);
  wl_display_roundtrip(display);
  if (manager == nullptr || seat == nullptr) {
    std::fputs("vkeyboard: the compositor has no virtual keyboard\n", stderr);
    return 1;
  }
  auto* keyboard = wl_proxy_marshal_flags(manager, 0, &keyboard_interface, 1, 0, seat, nullptr);

  auto* context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
  auto* keymap = xkb_keymap_new_from_names(context, nullptr, XKB_KEYMAP_COMPILE_NO_FLAGS);
  if (keymap == nullptr) {
    std::fputs("vkeyboard: no keymap\n", stderr);
    return 1;
  }
  auto* const text = xkb_keymap_get_as_string(keymap, XKB_KEYMAP_FORMAT_TEXT_V1);
  auto const size = static_cast<std::uint32_t>(std::strlen(text) + 1);
  auto const fd = memfd_create("vkeyboard-keymap", MFD_CLOEXEC);
  if (fd < 0 || ftruncate(fd, size) != 0) {
    std::fputs("vkeyboard: no memory file\n", stderr);
    return 1;
  }
  auto* const map = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  std::memcpy(map, text, size);
  munmap(map, size);
  wl_proxy_marshal_flags(keyboard, 0, nullptr, 1, 0, 1U /* xkb v1 */, fd, size);
  wl_display_roundtrip(display);
  usleep(300000);  // the seat announces the keyboard, the clients bind it and get the keymap
  wl_display_roundtrip(display);

  auto time = 10000U;
  for (auto i = 1; i < argc; ++i) {
    auto const code = evdev_code(argv[i]);
    if (code < 0) {
      std::fprintf(stderr, "vkeyboard: unknown key %s\n", argv[i]);
      return 1;
    }
    wl_proxy_marshal_flags(keyboard, 1, nullptr, 1, 0, time += 20, static_cast<std::uint32_t>(code), 1U);
    wl_display_roundtrip(display);
    usleep(30000);
    wl_proxy_marshal_flags(keyboard, 1, nullptr, 1, 0, time += 20, static_cast<std::uint32_t>(code), 0U);
    wl_display_roundtrip(display);
    usleep(60000);
  }
  usleep(100000);
  wl_proxy_marshal_flags(keyboard, 3, nullptr, 1, WL_MARSHAL_FLAG_DESTROY);
  wl_display_roundtrip(display);
  return 0;
}

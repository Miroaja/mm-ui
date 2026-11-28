// A test tool: a virtual pointer for a headless sway (wlr-virtual-pointer).
//   vpointer move X Y | press | release | drag X0 Y0 X1 Y1
// Coordinates are absolute in a 1280 x 800 output.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wayland-client.h>
#include "wlr-virtual-pointer-unstable-v1-client-protocol.h"

static struct wl_seat* seat;
static struct zwlr_virtual_pointer_manager_v1* manager;

static void global(void* data, struct wl_registry* reg, uint32_t name, const char* iface, uint32_t version) {
  (void)data; (void)version;
  if (strcmp(iface, "wl_seat") == 0) seat = wl_registry_bind(reg, name, &wl_seat_interface, 1);
  else if (strcmp(iface, "zwlr_virtual_pointer_manager_v1") == 0)
    manager = wl_registry_bind(reg, name, &zwlr_virtual_pointer_manager_v1_interface, 1);
}
static void global_remove(void* data, struct wl_registry* reg, uint32_t name) { (void)data; (void)reg; (void)name; }
static const struct wl_registry_listener listener = {global, global_remove};

static void pause_ms(struct wl_display* d, int ms) { wl_display_roundtrip(d); usleep((useconds_t)ms * 1000); }

int main(int argc, char** argv) {
  struct wl_display* d = wl_display_connect(NULL);
  if (!d) { fputs("vpointer: no display\n", stderr); return 1; }
  struct wl_registry* reg = wl_display_get_registry(d);
  wl_registry_add_listener(reg, &listener, NULL);
  wl_display_roundtrip(d);
  if (!manager) { fputs("vpointer: the compositor has no virtual pointer\n", stderr); return 1; }
  struct zwlr_virtual_pointer_v1* p = zwlr_virtual_pointer_manager_v1_create_virtual_pointer(manager, seat);
  unsigned t = 1000;
  #define MOVE(x, y) do { zwlr_virtual_pointer_v1_motion_absolute(p, t += 10, (unsigned)(x), (unsigned)(y), 1280, 800); zwlr_virtual_pointer_v1_frame(p); pause_ms(d, 30); } while (0)
  #define BUTTON(s) do { zwlr_virtual_pointer_v1_button(p, t += 10, 0x110, s); zwlr_virtual_pointer_v1_frame(p); pause_ms(d, 100); } while (0)
  if (argc >= 4 && strcmp(argv[1], "move") == 0) MOVE(atoi(argv[2]), atoi(argv[3]));
  else if (argc >= 2 && strcmp(argv[1], "press") == 0) BUTTON(1);
  else if (argc >= 2 && strcmp(argv[1], "release") == 0) BUTTON(0);
  else if (argc >= 6 && strcmp(argv[1], "drag") == 0) {
    int x0 = atoi(argv[2]), y0 = atoi(argv[3]), x1 = atoi(argv[4]), y1 = atoi(argv[5]);
    pause_ms(d, 500); MOVE(x0, y0); pause_ms(d, 500); MOVE(x0 + 1, y0 + 1); BUTTON(1);
    for (int i = 1; i <= 20; ++i) MOVE(x0 + (x1 - x0) * i / 20, y0 + (y1 - y0) * i / 20);
    pause_ms(d, 200); BUTTON(0);
  } else { fputs("usage: vpointer move X Y | press | release | drag X0 Y0 X1 Y1\n", stderr); return 2; }
  wl_display_roundtrip(d);
  zwlr_virtual_pointer_v1_destroy(p);
  wl_display_roundtrip(d);
  return 0;
}

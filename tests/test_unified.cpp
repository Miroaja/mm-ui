// Built against build/inc/mm/ui.hpp, the way a program includes it. Without
// macros only the core is there; with all of them the font, the renderer and
// the window host must compile too (the host is not started here).

#include <cstdio>
#include <memory>

#include <mm/ui.hpp>

namespace {

int g_failures = 0;

void check(bool condition, char const* what) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++g_failures;
  }
}

}  // namespace

int main() {
  using namespace mm::ui;
  // The core: a context, a layout, a draw list.
  context ui;
  ui.theme.fade_first_frame = false;
  ui.frame(0.0, {200.0F, 100.0F}, 1.0F, [&] {
    ui.panel({.id = "p"}, [&] {
      ui.button("b", {.width = px(80.0F), .height = px(24.0F)});
      ui.grid({.id = "g", .grid = grid_style{.columns = {grow(), grow()}}}, [&] {
        ui.box({.id = "a", .width = grow(), .height = px(10.0F)});
        ui.box({.id = "c", .width = grow(), .height = px(10.0F)});
      });
    });
  });
  check(!ui.draw_data().commands().empty(), "unified: the core draws");
  check(ui.presented_of("p").w > 80.0F, "unified: the layout runs");

#if defined(MM_UI_STB_FONT)
  font_library fonts;
  auto const path = find_system_font("sans");
  if (auto font = path.empty() ? nullptr : stb_font::from_file(path)) {
    fonts.add(std::move(font));
    check(fonts.measure("hello", 14.0F).x > 10.0F, "unified: stb text measures");
    fonts.set_fallback(fontconfig_fallback());
    check(fonts.layout("a\xCC\x81", 14.0F).glyphs.size() >= 1U, "unified: marks and the fallback provider");
  }
  check(!png::decode({}).has_value(), "unified: png rejects nothing");
#endif
#if defined(MM_UI_GUI)
  // The window host and the renderer are there. Nothing is opened.
  static_assert(sizeof(gui) > 0 && sizeof(gfx_renderer<mm::gfx::vulkan_backend>) > 0);
#endif
#if defined(MM_UI_HYPRLAND)
  static_assert(sizeof(hyprland::client) > 0);
#endif
  if (g_failures != 0) {
    return 1;
  }
  std::puts("unified header ok");
  return 0;
}

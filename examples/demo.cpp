#include <string>

#define MM_UI_GUI
#define MM_UI_STB_FONT
#include <mm/ui.hpp>

namespace ui = mm::ui;

int main() {
  ui::gui gui;
  // A text font first, then a Nerd Font for the symbols the first one lacks.
  for (auto const *pattern :
       {"sans", "FiraCode Nerd Font Mono:style=Regular"}) {
    if (auto font = ui::stb_font::from_file(ui::find_system_font(pattern))) {
      gui.fonts().add(std::move(font));
    }
  }

  // Whatever those two lack (emoji, CJK, accents' marks) is looked up through
  // fontconfig, once per code point.
  gui.fonts().set_fallback(ui::fontconfig_fallback());

  bool glass = true;
  bool blur = true;
  bool dark = false;
  bool log_window = false;
  bool notes_open = true;
  float tint[3] = {0.98F, 0.957F, 0.929F}; // the dawn background
  bool tint_is_dark = false;
  std::string name = "mm::ui";
  int clicks = 0;

  auto paint = [&](ui::context &ui) {
    // The default theme is Rose Pine Dawn; the dark toggle takes the dark one.
    ui.theme = dark ? ui::theme::rose_pine() : ui::theme{};
    if (dark != tint_is_dark) {
      tint_is_dark = dark;
      tint[0] = ui.theme.background.r;
      tint[1] = ui.theme.background.g;
      tint[2] = ui.theme.background.b;
    }
    ui.theme.background = {tint[0], tint[1], tint[2], 1.0F};
    // Glass and its blur come with the theme; the toggles turn them off.
    ui.theme.panel_opacity = glass ? ui.theme.panel_opacity : 1.0F;
    ui.theme.panel_blur = glass && blur ? ui.theme.panel_blur : std::nullopt;
  };
  auto squares = [&](ui::context &ui, float size, int most) {
    ui.row({.gap = 4.0F}, [&] {
      for (int i = 0; i < std::min(clicks, most); ++i) {
        ui.box({.width = ui::px(size),
                .height = ui::px(size),
                .fill = ui.theme.accent,
                .radius = 3.0F});
      }
    });
  };
  auto toggle = [&](ui::context &ui, char const *id, bool &value,
                    char const *text) {
    ui.row({.gap = 8.0F, .align_items = ui::alignment::center}, [&] {
      ui.checkbox(id, value, ui::node_options{.radius = 5.0f});
      ui.label(text);
    });
  };

  while (gui.frame()) {
    // A window at the top level is an OS window. Closing it ends the loop.
    gui.window("demo", {.title = "mm::ui demo"}, [&](ui::context &ui) {
      paint(ui);
      ui.column(
          {.width = ui::grow(),
           .height = ui::grow(),
           .padding = 16.0F,
           .gap = 12.0F,
           .limits_window = ui::window_limit{}},
          [&] {
            ui.row({.gap = 20.0F, .align_items = ui::alignment::center}, [&] {
              toggle(ui, "glass", glass, "glass");
              toggle(ui, "blur", blur, "blur");
              toggle(ui, "dark", dark, "dark");
              toggle(ui, "log window", log_window, "card window");
              ui.label(
                  "\xEE\x82\xA0 main \xE2\x80\xA2 h\xC3\xA9llo w\xC3\xB6rld "
                  "e\xCC\x81 \xF0\x9F\x98\x80 "
                  "\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9 "
                  "\xF0\x9F\x87\xA9\xF0\x9F\x87\xAA \xE4\xB8\xAD\xE6\x96\x87");
            });

            // Panels dock into this space: drag a panel by its bar onto it (the
            // middle of a group makes a tab, an edge splits). Drag a tab out to
            // get the pane back; the dividers move.
            ui.dock_space("dock", {}, [&] {
              ui.window("mix",
                        {.at = {24.0F, 24.0F},
                         .dock = ui::dock_style{.title = "mix",
                                                .start_docked = true}},
                        [&](ui::context &p) {
                          p.slider("red", tint[0], 0.0F, 1.0F);
                          p.slider("green", tint[1], 0.0F, 1.0F);
                          p.slider("blue", tint[2], 0.0F, 1.0F);
                        });
              ui.window(
                  "counter",
                  {.at = {60.0F, 60.0F},
                   .dock = ui::dock_style{.title = "counter",
                                          .start_docked = true}},
                  [&](ui::context &p) {
                    p.row({.gap = 8.0F}, [&] {
                      if (p.button("count", {.text = ui::text_style{"count"}}))
                        ++clicks;
                      if (p.button("reset", {.text = ui::text_style{"reset"}}))
                        clicks = 0;
                    });
                    p.label(std::to_string(clicks) + " clicks");
                    squares(p, 12.0F, 14);
                  });
              ui.window("notes",
                        {.at = {360.0F, 40.0F},
                         .dock = ui::dock_style{.title = "notes",
                                                .open = &notes_open}},
                        [&](ui::context &p) {
                          p.label("name");
                          p.text_field("name", name, {.width = ui::px(220.0F)});
                          p.label("hello, " + name);
                        });
            });
          });
    });

    // Another OS window, with the same state. It opens as big as its content
    // (`fit`) and can be made bigger with the grip in its corner.
    if (log_window) {
      gui.window("log",
                 {.title = "clicks",
                  .open = &log_window,
                  .floating = true,
                  .fit = true,
                  .resizable = true,
                  .grip = ui::grip_style{}},
                 [&](ui::context &ui) {
                   paint(ui);
                   ui.panel({.width = ui::grow(), .height = ui::grow()}, [&] {
                     squares(ui, 20.0F, 12);
                     if (ui.button("reset", {.text = ui::text_style{"reset"}}))
                       clicks = 0;
                   });
                 });
    }
  }
  return gui.exit_code();
}

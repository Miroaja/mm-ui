#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <algorithm>
#include <string>
#include <unordered_set>
#include <vector>

#define MM_UI_GUI
#define MM_UI_STB_FONT
#define MM_UI_HYPRLAND
#define MM_UI_LAYER
#define MM_UI_DND
#define MM_UI_DIALOG
#include <mm/ui.hpp>

namespace ui = mm::ui;

namespace {
// Pictures made in code, so the demo needs no files: a gradient, a frame for
// nine-slice and three icons (white masks, the tint of the node colours them).
struct pictures {
  ui::image_id gradient{};
  ui::image_id frame{};
  ui::image_id circle{};
  ui::image_id plus{};
  ui::image_id check{};
};

pictures make_pictures(ui::image_atlas &atlas) {
  pictures out;
  {
    constexpr int w = 64;
    constexpr int h = 32;
    std::vector<std::uint8_t> px(w * h * 4);
    for (int y = 0; y < h; ++y) {
      for (int x = 0; x < w; ++x) {
        auto *p = &px[(static_cast<std::size_t>(y) * w +
                       static_cast<std::size_t>(x)) *
                      4U];
        p[0] = static_cast<std::uint8_t>(x * 255 / (w - 1));
        p[1] = static_cast<std::uint8_t>(y * 255 / (h - 1));
        p[2] = 200;
        p[3] = 255;
      }
    }
    out.gradient = atlas.add(w, h, px);
  }
  {
    constexpr int n = 24;
    std::vector<std::uint8_t> px(n * n * 4, 0);
    for (int y = 0; y < n; ++y) {
      for (int x = 0; x < n; ++x) {
        auto const dx = std::max({8 - x, x - (n - 9), 0});
        auto const dy = std::max({8 - y, y - (n - 9), 0});
        auto const d = std::sqrt(static_cast<float>(dx * dx + dy * dy));
        auto const inside = d <= 7.5F;
        auto const edge = d > 5.5F;
        auto *p = &px[(static_cast<std::size_t>(y) * n +
                       static_cast<std::size_t>(x)) *
                      4U];
        if (inside) {
          p[0] = edge ? 90 : 30;
          p[1] = edge ? 60 : 20;
          p[2] = edge ? 160 : 60;
          p[3] = edge ? 255 : 70;
        }
      }
    }
    out.frame = atlas.add(n, n, px);
  }
  constexpr int s = 16;
  auto mask = [&](auto shape) {
    std::vector<std::uint8_t> cov(s * s);
    for (int y = 0; y < s; ++y) {
      for (int x = 0; x < s; ++x) {
        cov[static_cast<std::size_t>(y) * s + static_cast<std::size_t>(x)] =
            shape(static_cast<float>(x) + 0.5F - 8.0F,
                  static_cast<float>(y) + 0.5F - 8.0F)
                ? 255
                : 0;
      }
    }
    return atlas.add_mask(s, s, cov);
  };
  out.circle = mask([](float x, float y) { return x * x + y * y <= 49.0F; });
  out.plus = mask([](float x, float y) {
    return (std::fabs(x) <= 1.5F && std::fabs(y) <= 6.0F) ||
           (std::fabs(y) <= 1.5F && std::fabs(x) <= 6.0F);
  });
  out.check = mask([](float x, float y) {
    auto const near_line = [](float px, float py, float ax, float ay, float bx,
                              float by) {
      auto const vx = bx - ax;
      auto const vy = by - ay;
      auto const t = std::clamp(
          ((px - ax) * vx + (py - ay) * vy) / (vx * vx + vy * vy), 0.0F, 1.0F);
      auto const dx = px - (ax + t * vx);
      auto const dy = py - (ay + t * vy);
      return dx * dx + dy * dy <= 2.0F;
    };
    return near_line(x, y, -5.0F, 0.0F, -1.5F, 4.0F) ||
           near_line(x, y, -1.5F, 4.0F, 6.0F, -5.0F);
  });
  return out;
}

// The scene of the property inspector: a tree of objects that the application
// owns (the key of an object is its index plus one), and the properties of the
// selected one in a table.
struct scene_object {
  std::string name;
  std::vector<std::size_t> kids;
  float x{0.0F};
  float y{0.0F};
  bool visible{true};
};

struct property {
  std::string name;
  std::string value;
  std::string kind;
};

std::vector<scene_object> make_scene(std::size_t count) {
  std::vector<scene_object> out(count);
  for (std::size_t i = 0; i < count; ++i) {
    out[i].name = i == 0 ? "world" : "object " + std::to_string(i);
    out[i].x = static_cast<float>(i % 17) * 3.5F;
    out[i].y = static_cast<float>(i % 29) * 1.25F;
    out[i].visible = i % 5 != 0;
    if (i > 0) {
      out[(i - 1) / 5].kids.push_back(i);
    }
  }
  return out;
}

std::vector<property> properties_of(scene_object const &object, std::size_t index) {
  return {{"name", object.name, "text"},
          {"id", std::to_string(index + 1), "integer"},
          {"x", std::to_string(object.x), "number"},
          {"y", std::to_string(object.y), "number"},
          {"visible", object.visible ? "true" : "false", "boolean"},
          {"children", std::to_string(object.kids.size()), "integer"},
          {"layer", index % 3 == 0 ? "back" : "front", "text"},
          {"opacity", "1.0", "number"}};
}
} // namespace

int main(int argc, char **argv) {
  ui::gui_config config;
  for (int i = 1; i + 1 < argc; ++i) {
    if (std::strcmp(argv[i], "--layout") == 0) {
      config.layout_file = argv[i + 1];
    }
  }
  ui::gui gui{config};
  auto const pics = make_pictures(gui.images());
  bool bar = false;
  for (int i = 1; i < argc; ++i) {
    bar = bar || std::strcmp(argv[i], "--bar") == 0;
  }
  std::vector<double> plot_x, plot_a, plot_b, plot_c, bar_x, bar_y, noise;
  for (int i = 0; i < 400; ++i) {
    auto const x = static_cast<double>(i) * 0.05;
    plot_x.push_back(x);
    plot_a.push_back(std::sin(x) * 2.0 + std::sin(x * 7.0) * 0.3);
    plot_b.push_back(std::cos(x * 0.8) * 1.5);
    plot_c.push_back(std::exp(x * 0.15));
    noise.push_back(std::fmod(static_cast<double>(i) * 7919.0, 97.0) / 97.0 + std::sin(x));
  }
  for (int i = 1; i <= 8; ++i) {
    bar_x.push_back(i);
    bar_y.push_back(static_cast<double>((i * 5) % 9) + 1.0);
  }
  // candles, a heat grid and a time series for the second plot panel
  std::vector<double> candle_x, candle_open, candle_high, candle_low, candle_close;
  {
    auto price = 100.0;
    for (int i = 0; i < 40; ++i) {
      auto const open = price;
      auto const close = price + std::sin(static_cast<double>(i) * 0.7) * 3.0 + std::cos(static_cast<double>(i) * 2.3) * 2.0;
      candle_x.push_back(static_cast<double>(i));
      candle_open.push_back(open);
      candle_close.push_back(close);
      candle_high.push_back(std::max(open, close) + 1.5 + std::fabs(std::sin(static_cast<double>(i))) * 2.0);
      candle_low.push_back(std::min(open, close) - 1.5 - std::fabs(std::cos(static_cast<double>(i) * 1.3)) * 2.0);
      price = close;
    }
  }
  std::vector<double> heat;
  for (int j = 0; j < 128; ++j) {
    for (int i = 0; i < 128; ++i) {
      auto const x = (i - 64) / 20.0;
      auto const y = (j - 64) / 20.0;
      heat.push_back(std::sin(x * x + y * y) / (1.0 + 0.3 * (x * x + y * y)));
    }
  }
  std::vector<double> time_x, time_y;
  for (int i = 0; i < 200; ++i) {
    time_x.push_back(1796040000.0 + i * 1800.0);
    time_y.push_back(std::sin(i * 0.1) * 5.0 + i * 0.05);
  }
  std::vector<double> spark;
  for (int i = 0; i < 60; ++i) {
    spark.push_back(std::sin(i * 0.3) + std::sin(i * 0.11) * 0.5);
  }
  auto const start_time = std::chrono::steady_clock::now();
  auto last_sample = 0.0;
  auto live_value = 0.0;
  std::string picked = "no file chosen";
  bool popup_open = false;
  bool os_popup_open = false;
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
  bool settings_open = false;
  bool confirm_open = false;
  bool settings_wifi = true;
  std::string settings_name = "mm::ui";
  std::string last_answer = "";
  bool notes_open = true;
  bool inertia_on = false;
  float tint[3] = {0.98F, 0.957F, 0.929F}; // the dawn background
  bool tint_is_dark = false;
  std::string name = "mm::ui";
  std::string note = "A text area.\nSeveral lines, soft wrap,\nselection, undo.";
  std::size_t sent = 0;
  int clicks = 0;
  // The basic controls.
  int size_choice = 1;
  int view_tab = 0;
  bool wifi = true;
  bool section_open = true;
  bool tag_open = true;
  float progress_value = 0.35F;
  float range_low = 20.0F;
  float range_high = 70.0F;
  double amount = 12.0;
  double gain = 0.5;
  double copies = 3.0;
  // Mixer, input rules and disabled.
  float mix_a = 0.6F;
  float mix_b = 0.2F;
  float mix_range_low = 20.0F;
  float mix_range_high = 70.0F;
  int arrow_choice = 0;
  std::string search_text;
  std::string password_text;
  std::string pin_text;
  bool locked = false;
  // Menus and hover text.
  std::string action = "nothing yet";
  bool word_wrap = true;
  bool show_ruler = false;
  ui::context_menu_state area_menu;
  // The property inspector: a tree of 4000 objects and a table of the properties
  // of the selected one (sorted by a click on a header; the table does not sort).
  auto const scene = make_scene(4000);
  std::unordered_set<std::uint64_t> scene_selected;
  std::unordered_set<std::uint64_t> property_selected;
  ui::table_sort property_sort;
  std::vector<ui::table_column> property_columns{
      {.key = 1, .title = "property", .width = 110.0F, .min_width = 60.0F},
      {.key = 2, .title = "value", .width = 130.0F, .min_width = 60.0F},
      {.key = 3, .title = "type", .width = 80.0F, .min_width = 50.0F}};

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
      // Chords: window shortcuts (they work with the menu closed; the menu
      // items show the same chords) and the debug overlay on F12.
      if (ui.shortcut("Ctrl+N")) {
        action = "file / new (shortcut)";
      }
      if (ui.shortcut("Ctrl+O")) {
        action = "file / open (shortcut)";
      }
      (void)ui.debug_overlay();
      ui.column(
          {.width = ui::grow(),
           .height = ui::grow(),
           .padding = 16.0F,
           .gap = 12.0F,
           .limits_window = ui::window_limit{}},
          [&] {
            // A menu bar (hover another header while one is open to switch;
            // Left and Right in an open menu do the same), and a context menu
            // on a right click. Items of a menu: Up, Down, Home, End, a letter,
            // Enter; Right opens a submenu, Left or Escape closes it.
            ui.menu_bar("menus", [&] {
              ui.menu_header("File", [&] {
                if (ui.menu_item("new", {.accelerator = ui::chord{ui::key::n, {.control = true}}})) {
                  action = "file / new";
                }
                if (ui.menu_item("open", {.accelerator = ui::chord{ui::key::o, {.control = true}}})) {
                  action = "file / open";
                }
                ui.submenu("recent", {}, [&] {
                  if (ui.menu_item("notes.txt")) {
                    action = "file / recent / notes.txt";
                  }
                  if (ui.menu_item("todo.md")) {
                    action = "file / recent / todo.md";
                  }
                  (void)ui.menu_item("older", {.enabled = false});
                });
                ui.menu_separator();
                if (ui.menu_item("save", {.shortcut = "Ctrl+S",
                                          .enabled = clicks > 0})) {
                  action = "file / save";
                }
                if (ui.menu_item("quit", {.shortcut = "Ctrl+Q"})) {
                  action = "file / quit (not really)";
                }
              });
              ui.menu_header("View", [&] {
                if (ui.menu_item("word wrap",
                                 {.checked = word_wrap, .keep_open = true})) {
                  word_wrap = !word_wrap;
                }
                if (ui.menu_item("ruler",
                                 {.checked = show_ruler, .keep_open = true})) {
                  show_ruler = !show_ruler;
                }
                ui.menu_separator();
                if (ui.menu_item("reset counter", {.icon = "x"})) {
                  clicks = 0;
                  action = "view / reset counter";
                }
              });
            });
            ui.row({.gap = 12.0F, .align_items = ui::alignment::center}, [&] {
              area_menu.open_from(ui.interaction_of("area"));
              ui.box({.id = "area",
                      .width = ui::px(220.0F),
                      .height = ui::px(36.0F),
                      .fill = ui.theme.widget,
                      .radius = 6.0F,
                      .interactive = true,
                      .text = ui::text_style{"right click here"},
                      .hover_text = ui::hover_text_style{
                          "a context menu opens at the pointer"}});
              ui.label("last action: " + action);
            });
            ui.context_menu("area menu", area_menu, [&] {
              if (ui.menu_item("copy", {.shortcut = "Ctrl+C"})) {
                action = "context / copy";
              }
              if (ui.menu_item("paste",
                               {.shortcut = "Ctrl+V", .enabled = false})) {
                action = "context / paste";
              }
              ui.menu_separator();
              if (ui.menu_item("wrap", {.checked = word_wrap})) {
                word_wrap = !word_wrap;
              }
            });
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

            // A modal window over a scrim: a small form, and a question.
            // Escape, the close button or a click on the scrim closes it.
            ui.row({.gap = 12.0F, .align_items = ui::alignment::center}, [&] {
              if (ui.button("settings", {.text = ui::text_style{"settings..."}}))
                settings_open = true;
              if (ui.button("ask", {.text = ui::text_style{"ask..."}}))
                confirm_open = true;
              ui.label(last_answer);
            });
            ui.modal("settings", {.open = &settings_open, .title = "Settings"},
                     [&] {
                       (void)ui.text_field("name", settings_name);
                       (void)ui.checkbox("wifi", settings_wifi);
                       ui.label("Tab stays in the dialog; Escape closes it.");
                       ui.row({.gap = 8.0F}, [&] {
                         if (ui.button("save", {.text = ui::text_style{"save"}})) {
                           name = settings_name;
                           last_answer = "saved";
                           settings_open = false;
                         }
                       });
                     });
            switch (ui.confirm("sure", &confirm_open, "Confirm",
                               "Delete everything?", "Delete", "Keep")) {
            case ui::confirm_result::ok: last_answer = "deleted"; break;
            case ui::confirm_result::cancel: last_answer = "kept"; break;
            case ui::confirm_result::pending: break;
            }

            // Panels dock into this space: drag a panel by its bar onto it (the
            // middle of a group makes a tab, an edge splits). Drag a tab out to
            // get the pane back; the dividers move. Drag a tab out with Shift
            // held to get a floating group (a small window with its own tabs):
            // drop a pane on it to add a tab, drag its bar to move it.
            ui.dock_space("dock", {}, [&] {
              ui.window(
                  "mix",
                  {.at = {24.0F, 24.0F},
                   .dock =
                       ui::dock_style{.title = "mix", .start_docked = true}},
                  [&](ui::context &p) {
                    auto const shown = ui::slider_options{.value_label = ui::value_label_style{.decimals = 2}};
                    p.slider("red", tint[0], 0.0F, 1.0F, shown,
                             {.accent = ui::color{tint[0], 0.0F, 0.0F}});
                    p.slider("green", tint[1], 0.0F, 1.0F, shown,
                             {.accent = ui::color{0.0F, tint[1], 0.0F}});
                    p.slider("blue", tint[2], 0.0F, 1.0F, shown,
                             {.accent = ui::color{0.0F, 0.0F, tint[2]}});
                  });
              ui.window(
                  "counter",
                  {.at = {60.0F, 60.0F},
                   .dock = ui::dock_style{.title = "counter",
                                          .start_docked = true}},
                  [&](ui::context &p) {
                    p.row({.gap = 8.0F}, [&] {
                      if (p.button("count",
                                   {.text = ui::text_style{"count"},
                                    .hover_text = ui::hover_text_style{
                                        "adds one", 0.4F,
                                        ui::anchor_side::bottom, true}}))
                        ++clicks;
                      if (p.button("reset", {.text = ui::text_style{"reset"}}))
                        clicks = 0;
                    });
                    p.label(std::to_string(clicks) + " clicks");
                    squares(p, 12.0F, 14);
                  });
              ui.window(
                  "controls",
                  {.at = {380.0F, 150.0F},
                   .dock = ui::dock_style{.title = "controls"}},
                  [&](ui::context &p) {
                    p.column({}, [&] {
                      p.column({.padding = 4.0F, .gap = 8.0F}, [&] {
                        p.tabs("view", view_tab, {"radio", "toggle", "numbers", "mixer"});
                        p.separator();
                        if (view_tab == 0) {
                          p.radio_group("size", size_choice,
                                        {"small", "medium", "large"});
                        } else if (view_tab == 1) {
                          toggle(p, "wifi", wifi, "wifi");
                          p.row({.gap = 8.0F,
                                 .align_items = ui::alignment::center},
                                [&] {
                                  p.toggle("wifi switch", wifi);
                                  p.label(wifi ? "on" : "off");
                                });
                        } else if (view_tab == 3) {
                          p.toggle("lock", locked);
                          p.label(locked ? "locked: nothing below reacts" : "unlocked");
                          p.disabled(locked, [&] {
                            p.row({.gap = 12.0F}, [&] {
                              p.slider("mix a", mix_a, 0.0F, 1.0F, ui::axis::column, {.width = ui::px(24.0F)});
                              p.slider("mix b", mix_b, 0.0F, 1.0F, ui::axis::column, {.width = ui::px(24.0F)});
                              p.range_slider("mix range", mix_range_low, mix_range_high, 0.0F, 100.0F, ui::axis::column, {.width = ui::px(24.0F)});
                            });
                            p.radio_group("arrows", arrow_choice, {"one", "two", "three"}, ui::axis::row);
                            p.label("all four arrows move in the group");
                          });
                        } else {
                          p.row({.gap = 8.0F,
                                 .align_items = ui::alignment::center},
                                [&] {
                                  p.label("amount");
                                  p.number_input("amount", amount,
                                                 {.low = 0.0,
                                                  .high = 100.0,
                                                  .step = 1.0,
                                                  .decimals = 1},
                                                 {.width = ui::px(90.0F)});
                                });
                          p.row({.gap = 8.0F,
                                 .align_items = ui::alignment::center},
                                [&] {
                                  p.label("gain");
                                  p.drag_value("gain", gain,
                                               {.low = 0.0,
                                                .high = 1.0,
                                                .step = 0.01,
                                                .decimals = 2},
                                               {.width = ui::px(90.0F)});
                                });
                          p.row({.gap = 8.0F,
                                 .align_items = ui::alignment::center},
                                [&] {
                                  p.label("copies");
                                  p.stepper("copies", copies,
                                            {.low = 1.0, .high = 20.0});
                                });
                        }
                        p.separator();
                        p.slider("progress", progress_value, 0.0F, 1.0F);
                        p.progress("bar", progress_value);
                        p.progress_busy("busy");
                        p.range_slider("range", range_low, range_high, 0.0F,
                                       100.0F,
                                       ui::slider_options{.value_label = ui::value_label_style{.decimals = 0, .suffix = "%"}});
                        p.row(
                            {.gap = 6.0F, .align_items = ui::alignment::center},
                            [&] {
                              p.badge("new");
                              p.badge("3",
                                      {.fill = p.theme.border,
                                       .text = ui::text_style{.content = "3",
                                                              .size = 12.0F}});
                              if (tag_open) {
                                auto const tag = p.chip("tag", "removable",
                                                        {.closable = true});
                                if (tag.closed) {
                                  tag_open = false;
                                }
                              } else if (p.button("restore",
                                                  {.text = ui::text_style{
                                                       "restore"}})) {
                                tag_open = true;
                              }
                            });
                        p.accordion("more", section_open, "more", {}, [&] {
                          p.label("a section that opens");
                          p.label("and closes");
                        });
                      });
                    });
                  });
              ui.window(
                  "media",
                  {.at = {420.0F, 90.0F},
                   .dock = ui::dock_style{.title = "media"}},
                  [&](ui::context &p) {
                    p.column({}, [&] {
                      p.row(
                          {.gap = 8.0F, .align_items = ui::alignment::center},
                          [&] {
                            auto const lit = p.theme.accent;
                            p.box({.width = ui::px(16.0F),
                                   .height = ui::px(16.0F),
                                   .image = ui::image_style{.id = pics.circle,
                                                            .tint = lit}});
                            p.box({.width = ui::px(16.0F),
                                   .height = ui::px(16.0F),
                                   .image = ui::image_style{
                                       .id = pics.plus, .tint = p.theme.text}});
                            p.box({.width = ui::px(16.0F),
                                   .height = ui::px(16.0F),
                                   .image = ui::image_style{
                                       .id = pics.check,
                                       .tint =
                                           ui::color{0.2F, 0.7F, 0.4F, 1.0F}}});
                            p.label("icons (masks, tinted)");
                          });
                      p.row({.gap = 8.0F}, [&] {
                        for (auto fit :
                             {ui::image_fit::stretch, ui::image_fit::contain,
                              ui::image_fit::cover, ui::image_fit::none}) {
                          auto g = p.scoped_id(static_cast<int>(fit));
                          p.box({.width = ui::px(56.0F),
                                 .height = ui::px(56.0F),
                                 .clip = true,
                                 .fill = {0.0F, 0.0F, 0.0F, 0.08F},
                                 .radius = 4.0F,
                                 .image = ui::image_style{.id = pics.gradient,
                                                          .fit = fit}});
                        }
                      });
                      p.label("stretch, contain, cover, none");
                      p.box({.width = ui::px(180.0F),
                             .height = ui::px(70.0F),
                             .image = ui::image_style{
                                 .id = pics.frame, .slice = ui::edges{8.0F}}});
                      p.label("nine-slice frame");
                      p.row({.gap = 8.0F, .align_items = ui::alignment::center},
                            [&] {
                              // A picture bigger than its holder: the
                              // rounded clip cuts its corners.
                              p.column({.id = "rounded_picture",
                                        .width = ui::px(96.0F),
                                        .height = ui::px(56.0F),
                                        .clip = true,
                                        .radius = 16.0F},
                                       [&] {
                                         p.box({.width = ui::px(140.0F),
                                                .height = ui::px(90.0F),
                                                .image = ui::image_style{
                                                    .id = pics.gradient,
                                                    .fit = ui::image_fit::cover}});
                                       });
                              p.button(
                                  "gradient_button",
                                  {.width = ui::px(96.0F),
                                   .height = ui::px(32.0F),
                                   .fill_gradient = ui::gradient_style{
                                       .from = {0.35F, 0.45F, 0.95F, 1.0F},
                                       .to = {0.75F, 0.35F, 0.85F, 1.0F},
                                       .angle = 0.6F},
                                   .radius = 8.0F,
                                   .text = ui::text_style{"gradient"}});
                            });
                      p.label("rounded clip, gradient button");
                      p.separator();
                      p.row({.gap = 8.0F, .align_items = ui::alignment::center},
                            [&] {
                              if (p.button("pick", {.text = ui::text_style{
                                                        "open file..."}})) {
                                gui.open_file(
                                    "demo file",
                                    {.many = true, .title = "pick files"});
                              }
                              if (p.button("popup",
                                           {.text = ui::text_style{"popup"}})) {
                                popup_open = !popup_open;
                              }
                              // Too big for the corner of the window: it
                              // becomes an OS popup window.
                              if (p.button("os popup", {.text = ui::text_style{
                                                            "os popup"}})) {
                                os_popup_open = !os_popup_open;
                              }
                            });
                      if (auto r = gui.file_dialog_result("demo file")) {
                        picked = r->status == ui::dialog_status::chosen
                                     ? std::to_string(r->paths.size()) +
                                           " chosen: " +
                                           (r->paths.empty() ? "" : r->paths[0])
                                     : "cancelled or failed";
                      }
                      p.label(picked);
                      if (os_popup_open) {
                        auto const corner = p.viewport_size();
                        p.popup("demo os popup",
                                {.anchor =
                                     ui::anchor_style{
                                         .area = ui::rect{corner.x - 2.0F,
                                                          corner.y - 2.0F, 0.0F,
                                                          0.0F},
                                         .side = ui::anchor_side::bottom},
                                 .open = &os_popup_open,
                                 .width = ui::px(260.0F)},
                                [&](ui::context &q) {
                                  q.label("an OS popup window");
                                  q.label("it does not fit in the window,");
                                  q.label("so the compositor shows it outside");
                                });
                      }
                      if (popup_open) {
                        p.popup(
                            "demo popup",
                            {.anchor =
                                 ui::anchor_style{.target = p.id_of("popup"),
                                                  .side =
                                                      ui::anchor_side::bottom},
                             .open = &popup_open},
                            [&] {
                              p.label("a popup at the button");
                              p.label("Escape or a click outside closes it");
                            });
                      }
                    });
                  });
              ui.window(
                  "inspector",
                  {.at = {300.0F, 100.0F}, .dock = ui::dock_style{.title = "inspector"}},
                  [&](ui::context &p) {
                    p.column({.gap = 8.0F}, [&] {
                      p.tree(
                          "scene", {.width = ui::px(420.0F), .height = ui::px(170.0F)},
                          ui::tree_style{.select = ui::select_mode::single,
                                         .label = [&](std::uint64_t key) { return scene[key - 1U].name; }},
                          scene_selected,
                          [&](std::uint64_t key) { return key == 0U ? std::size_t{1} : scene[key - 1U].kids.size(); },
                          [&](std::uint64_t key, std::size_t i) { return key == 0U ? std::uint64_t{1} : scene[key - 1U].kids[i] + 1U; },
                          [&](std::uint64_t key, ui::tree_row const &) { p.label(scene[key - 1U].name); });
                      auto const chosen = scene_selected.empty() ? std::size_t{0} : *scene_selected.begin() - 1U;
                      auto rows = properties_of(scene[chosen], chosen);
                      std::stable_sort(rows.begin(), rows.end(), [&](property const &a, property const &b) {
                        auto const &l = property_sort.column == 2 ? a.value : (property_sort.column == 3 ? a.kind : a.name);
                        auto const &r = property_sort.column == 2 ? b.value : (property_sort.column == 3 ? b.kind : b.name);
                        return property_sort.direction == ui::sort_direction::descending ? r < l : l < r;
                      });
                      if (property_sort.direction == ui::sort_direction::none) {
                        rows = properties_of(scene[chosen], chosen);
                      }
                      p.table("properties", {.width = ui::px(420.0F), .height = ui::px(170.0F)}, property_columns,
                              rows.size(), {}, property_sort, property_selected,
                              [&](std::size_t row, std::size_t column) {
                                auto const &item = rows[row];
                                p.label(column == 0 ? item.name : (column == 1 ? item.value : item.kind));
                              });
                    });
                  });
              ui.window(
                  "plots",
                  {.at = {40.0F, 120.0F}, .dock = ui::dock_style{.title = "plots"}},
                  [&](ui::context &p) {
                    p.plot("signals", {.title = "signals"}, {.width = ui::px(380.0F), .height = ui::px(200.0F)}, [&](ui::plot_frame &f) {
                             f.line(plot_x, plot_a, {.label = "sin"});
                             f.line(plot_x, plot_b, {.label = "cos"});
                             f.area(plot_x, plot_c, {.label = "exp"});
                             f.point(1.57, 2.0, {.label = "peak"});
                           });
                    p.row({.gap = 8.0F}, [&] {
                      p.plot("bars", {.title = "bars"}, {.width = ui::px(180.0F), .height = ui::px(140.0F)}, [&](ui::plot_frame &f) { f.bars(bar_x, bar_y, {.label = "count"}); });
                      p.plot("hist", {.title = "histogram"}, {.width = ui::px(180.0F), .height = ui::px(140.0F)}, [&](ui::plot_frame &f) { f.histogram(noise, 12, {.label = "noise"}); });
                    });
                    p.plot("log", {.log_x = true, .log_y = true, .title = "log-log"}, {.width = ui::px(380.0F), .height = ui::px(140.0F)}, [&](ui::plot_frame &f) { f.scatter(plot_x, plot_c); f.line(plot_x, plot_c); });
                  });
              ui.window(
                  "more plots",
                  {.at = {60.0F, 140.0F}, .dock = ui::dock_style{.title = "more plots"}},
                  [&](ui::context &p) {
                    auto const now = std::chrono::duration<double>(std::chrono::steady_clock::now() - start_time).count();
                    p.plot("candles", {.title = "candles"}, {.width = ui::px(380.0F), .height = ui::px(170.0F)}, [&](ui::plot_frame &f) { f.candles(candle_x, candle_open, candle_high, candle_low, candle_close, {.label = "price"}); });
                    p.row({.gap = 8.0F}, [&] {
                      p.plot("heat", {.title = "heat"}, {.width = ui::px(210.0F), .height = ui::px(170.0F)}, [&](ui::plot_frame &f) { f.heatmap(heat, 128, 128, -3.2, 3.2, -3.2, 3.2); });
                      p.column({.gap = 6.0F}, [&] {
                        p.label("sparkline");
                        p.sparkline(spark, {}, {.width = ui::px(150.0F), .height = ui::px(36.0F)});
                        p.gauge(live_value, -1.0, 1.0, {.size = 84.0F, .label = "live"});
                      });
                    });
                    // a live series: a new sample 30 times a second, the plot scrolls with it
                    if (now - last_sample >= 1.0 / 30.0) {
                      last_sample = now;
                      live_value = std::sin(now * 2.0) * 0.7 + std::sin(now * 5.3) * 0.3;
                    }
                    p.plot("live", {.title = "live, 8 s", .window = 8.0}, {.width = ui::px(380.0F), .height = ui::px(130.0F)}, [&](ui::plot_frame &f) {
                             auto &ring = f.ring("signal", 4096, {.thickness = 2.0F});
                             if (ring.size() == 0U || ring.xs()[ring.size() - 1U] + 1.0 / 30.0 <= now) {
                               ring.push(now, live_value);
                             }
                           });
                    p.redraw_in(1.0 / 30.0);
                    p.plot("time", {.title = "time axis (linked)", .time_x = true, .link = "pair"}, {.width = ui::px(380.0F), .height = ui::px(130.0F)}, [&](ui::plot_frame &f) { f.line(time_x, time_y, {.label = "temperature"}); });
                    p.plot("time2", {.title = "same x range", .time_x = true, .link = "pair"}, {.width = ui::px(380.0F), .height = ui::px(110.0F)}, [&](ui::plot_frame &f) { f.area(time_x, time_y); });
                  });
              // `.scroll = false`: the pane does not wrap its body in a scroll region, so the
              // body has the size of the pane and `grow()` fills it (the region below).
              ui.window("grid_scroll",
                        {.size = {560.0F, 360.0F}, .at = {80.0F, 160.0F}, .scroll = false, .dock = ui::dock_style{.title = "scroll"}},
                        [&](ui::context &p) {
                          p.column({.width = ui::grow(), .height = ui::grow(), .gap = 6.0F}, [&] {
                            p.label("wheel, Shift + wheel, bars, arrows (click, then Tab)");
                            if (p.checkbox("inertia", inertia_on)) {
                              p.theme.scroll_inertia = inertia_on ? std::optional<ui::scroll_inertia_style>{ui::scroll_inertia_style{}}
                                                                  : std::nullopt;
                            }
                            p.scroll("both", ui::scroll_options{.horizontal = true},
                                     {.width = ui::grow(), .height = ui::grow(), .focusable = true}, [&] {
                                       for (auto row = 0; row < 14; ++row) {
                                         p.row({.gap = 4.0F}, [&] {
                                           for (auto col = 0; col < 12; ++col) {
                                             (void)p.button("cell" + std::to_string(row) + "_" + std::to_string(col),
                                                            {.width = ui::px(72.0F), .height = ui::px(28.0F),
                                                             .text = ui::text_style{std::to_string(row) + "," + std::to_string(col)}});
                                           }
                                         });
                                       }
                                     });
                          });
                        });
              ui.window("notes",
                        {.at = {360.0F, 40.0F},
                         .dock = ui::dock_style{.title = "notes",
                                                .open = &notes_open}},
                        [&](ui::context &p) {
                          p.label("name");
                          p.text_field("name", name, {.width = ui::px(220.0F)});
                          p.label("hello, " + name);
                          p.label("search");
                          p.search_field("search", search_text, {.width = ui::px(220.0F)});
                          p.label("password (no copy)");
                          p.password_field("password", password_text, {.width = ui::px(220.0F)});
                          p.label("pin: four digits");
                          p.text_field("pin", pin_text, {.max_length = 4, .filter = ui::text_filter::digits},
                                       {.width = ui::px(100.0F)});
                          p.label("text area (Ctrl+Enter sends)");
                          if (p.text_area_edit("text_area", note,
                                               {.tab = ui::tab_mode::spaces,
                                                .max_length = 2000},
                                               {.width = ui::grow(),
                                                .height = ui::px(120.0F),
                                                .placeholder = ui::placeholder_style{"write here"}})
                                  .submitted)
                            sent = note.size();
                          p.label(std::to_string(sent) + " bytes sent");
                        });
            });
          });
    });

    // A bar on the top of the output (--bar; Wayland with layer shell only).
    if (bar) {
      gui.layer(
          "demo bar",
          {.level = ui::layer_level::top,
           .anchor = ui::edge::top | ui::edge::left | ui::edge::right,
           .exclusive_auto = true},
          [&](ui::context &ui) {
            paint(ui);
            ui.row(
                {.padding = 6.0F,
                 .gap = 12.0F,
                 .align_items = ui::alignment::center},
                [&] {
                  ui.box({.width = ui::px(16.0F),
                          .height = ui::px(16.0F),
                          .image = ui::image_style{.id = pics.circle,
                                                   .tint = ui.theme.accent}});
                  ui.label("mm::ui bar: " + std::to_string(clicks) + " clicks");
                });
          });
    }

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

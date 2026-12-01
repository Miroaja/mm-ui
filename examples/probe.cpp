// Diagnostics for mm::ui on a real window: checks, frame dumps and logs.
// Not an example. The example is demo.cpp.
//
//   probe --verify            90 frames on a fixed clock, checks one pixel
//   probe --dump F --dump-after S   writes a frame (raw BGRA after "W H\n")
//   probe --seconds S         runs for S seconds without sleeping
//   probe --log-frames        one line per frame
//   probe --windows N         N windows
//   probe --spawn             at frame 5 the loop declares a child window, which
//                             closes itself 10 frames later (the loop must go
//                             on with the first window)
//   probe --windows 2 --close-second N   the loop stops declaring the second window
//                             at frame N; prints how long the loop took per
//                             frame before, at and after the close (the other
//                             window must not stall)
//   probe --file-dialog       a fake file dialog (answers from a thread after 100 ms,
//                             never a real one): started at frame 3, a second start
//                             must be refused, the answer must come once in a later
//                             frame (use --seconds 1 to end it). A real system
//                             dialog is for a person to try by hand (gui.open_file)
//   probe --pane              a pane in every window
//   probe --pane-at X Y       the pane at X, Y (overlap the panels to look at it)
//   probe --layout-file PATH  keep the pane places and dock trees in PATH (read at the start,
//                             written at the end: gui_config::layout_file)
//   probe --glass             glass panels (theme.panel_opacity)
//   probe --glass-blur        glass panels with theme.panel_blur (use --pane-at
//                             to put the pane over a panel)
//   probe --fit               every window is one button, as big as the button
//                             (fit, floating)
//   probe --floating          the windows ask to float (resizable, normal UI)
//   probe --layer [LEVEL]     a 28 high bar (red) as a layer surface at the top of the
//                             output, with an exclusive zone, next to the normal window
//                             (LEVEL: background, bottom, top, overlay)
//   probe --layer-output N|NAME the bar on that output (an index or a name of SDL's displays); --layer-keyboard
//                             MODE (none, exclusive, on_demand); --layer-grow-after S (the bar
//                             gets 56 high); --layer-auto-zone (the exclusive zone follows the
//                             height). Prints "layer: closed" when the compositor closes it.
//   probe --lock S            locks the session for S seconds: one blue lock surface per output
//                             (headless sway only; prints "lock: locked" and "lock: refused")
//   probe --layer-text        a text field in the bar (Tab focuses it); prints what was typed
//   probe --layer-blur        the bar has a node with blur_mode::compositor (the compositor
//                             blurs behind it where it has ext-background-effect-v1)
//   probe --no-panel-blur     the theme has no panel blur
//   probe --damage / --no-damage  redraw only what changed in every window, or in none
//                             (default: in layer surfaces)
//   probe --layer-all         the bar on every output (hotplug follows)
//   probe --layer-hide-after S  the bar slides off the screen at S seconds and back 2 s later
//   probe --layer-nodes       a layer surface over the whole output (overlay), with the pointer
//                             only on one button at 100, 100 (80 x 30): its input region
//   probe --popup-os         a context menu 4 units from the corner of the window: it does
//                             not fit, so it is an OS popup window. Prints "popup: ..." lines
//                             (window count while open and after it closes, the items)
//   probe --sliders [--dark-theme]  sliders at 0, 0.25, 0.5, 0.75, 1 and three range sliders
//   probe --text              labels in three sizes, accents, CJK and colour emoji (needs
//                             system fonts; the textured quads of the renderer)
//   probe --card              the windows are transparent cards
//   probe --grip              a fit window with a resize grip; drags it by events
//   probe --grip-hold         the same window, no events pushed: something outside (swaymsg
//                             seat cursor) presses the grip, the compositor resizes
//   probe --tear              drags the pane out of the first window (events
//                             are pushed into its context), then closes the new
//                             window: the pane must dock again
//   probe --tear --redock     docks it again by a double click on the bar of
//                             the new window instead
//   probe --expand-after S    opens the section of the UI at time S
//   probe --wide-after S      the panel gets wider at time S (the sliders in it
//                             follow the animation: dump a frame in the middle)
//   probe --rounded-clip      a clipping pane with a radius and a child that is
//                             bigger than it: with --verify the corners of the
//                             pane stay empty (the child does not poke out)
//   probe --gradient          boxes with gradient fills (two stops, premultiplied
//                             to transparent, three stops down); --verify checks
//                             pixels
//   probe --blur[=z|mask]     backdrop blur test scene: stripes under a glass box.
//                             With --verify it checks that a pixel inside the
//                             glass is blurred (grey) and one outside is sharp.
//                             --blur-off draws the same scene without blur (the
//                             check must fail: a mutation check of the test)
//                             --blur-radius R
//                             --blur-cover: the glass box is 1200 x 700 (cost
//                             measurement: probe --blur --blur-cover --seconds
//                             5 --log-frames, count the lines)
//                             --blur-mixed: mask correctness scene (content declared after
//                             the first masked node, a node with a child); with --blur=mask
//                             --blur-alpha: translucent stripes on a transparent window
//                             (use with --card): the glass must replace what is under it
//                             --blur-kawase: the dual filter instead of the gaussian
//                             --rss: print the resident memory at exit (leak check)
//                             --blur-stack: a second glass box over a tinted
//                             first one (z order blurs the tint, mask does not)
//   probe --fifo --gpu-high   other present mode, other GPU

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <numbers>
#include <optional>
#include <thread>
#include <string>
#include <vector>

#define MM_UI_GUI
#define MM_UI_STB_FONT
#define MM_UI_LAYER
#define MM_UI_DND
#include <mm/ui.hpp>

namespace ui = mm::ui;

namespace {

struct state {
  bool no_panel_blur{false};  // --no-panel-blur: the theme has no panel blur (a frame with a blur is drawn whole)
  std::string layer_output;       // --layer-output NAME
  int layer_keyboard{0};          // --layer-keyboard none|exclusive|on_demand
  double layer_hide_after{-1.0};  // --layer-hide-after S: the bar slides off at S seconds, back at S + 2
  double layer_grow_after{-1.0};  // --layer-grow-after S: the bar gets 56 high at S seconds
  bool layer_auto_zone{false};    // --layer-auto-zone: the exclusive zone follows the height
  bool layer_open{true};
  double lock_seconds{-1.0};  // --lock S: the session is locked for S seconds (a blue lock surface)
  bool layer_text{false};  // --layer-text: a text field in the bar; prints "layer: typed 'x'" on change
  std::string layer_value;
  bool layer_blur{false};  // --layer-blur: a node with blur_mode::compositor in the bar
  bool layer_all{false};  // --layer-all: the bar on every output
  bool layer_nodes{false};  // --layer-nodes: a full output overlay that takes the pointer only on its button
  int layer{-1};  // --layer: the level of a layer surface (0 background .. 3 overlay)
  bool text{false};
  bool popup_os{false};  // --popup-os: a context menu in the corner, an OS popup window
  bool popup_open{true};
  std::string popup_item;
  bool sliders{false};  // --sliders [--dark-theme]: sliders at 0, 0.5, 1 and range sliders
  bool dark_theme{false};
  float slider_values[5]{0.0F, 0.25F, 0.5F, 0.75F, 1.0F};
  float range_values[3][2]{{0.0F, 10.0F}, {2.0F, 8.0F}, {5.0F, 5.0F}};
  bool expanded{false};
  bool dark{true};
  int clicks{0};
  float red{0.5F};
  float green{0.5F};
  float blue{0.5F};
  double expand_after{0.0};
  double wide_after{0.0};
  bool pane{false};
  bool card_share{false};  // --card-share: with --windows 2, the panel can dock in the second window
  bool second_window{false};
  bool card_dock{false};  // --card-dock: a dock space with one panel (tear it off with --tear)
  ui::vec2 pane_at{330.0F, 24.0F};
  bool glass{false};
  bool glass_blur{false};
  bool fit{false};
  bool floating{false};
  bool card{false};
  int blur{0};  // 0 off, 1 z order, 2 mask
  bool blur_off{false};
  bool blur_stack{false};
  bool blur_cover{false};
  bool blur_mixed{false};
  bool blur_alpha{false};
  bool blur_kawase{false};
  bool rounded_clip{false};
  bool gradient{false};
  float blur_radius{10.0F};
};

// Stripes of 10 units, black and white (the first is black), under a glass box that covers x from
// 100 to 300 and y from 100 to 300. Inside the box the stripes are blurred.
void declare_blur(ui::context& ui, state const& s) {
  ui.theme.fade_first_frame = false;
  ui.theme.background = {0.0F, 0.0F, 0.0F, s.blur_alpha ? 0.0F : 1.0F};
  auto const stripe_alpha = s.blur_alpha ? 0.5F : 1.0F;
  ui.row({.gap = 0.0F}, [&] {
    for (int i = 0; i < (s.blur_mixed ? 80 : 40); ++i) {
      auto const white = i % 2 == 1;
      ui.box({.width = ui::px(10.0F), .height = ui::px(400.0F),
              .fill = white ? ui::color{1.0F, 1.0F, 1.0F, stripe_alpha} : ui::color{0.0F, 0.0F, 0.0F, stripe_alpha}});
    }
  });
  std::optional<ui::blur_style> blur;
  if (!s.blur_off) {
    blur = ui::blur_style{.radius = s.blur_radius,
                          .mode = s.blur == 2 ? ui::blur_mode::mask : ui::blur_mode::z_order,
                          .algorithm = s.blur_kawase ? ui::blur_algorithm::kawase : ui::blur_algorithm::gaussian};
  }
  if (s.blur_stack && blur) {
    blur->tint = {1.0F, 0.0F, 0.0F, 0.5F};
  }
  if (s.blur_mixed) {
    // A: a glass column with a green child. Then a red box (after A), a second glass B over it,
    // and a blue box after B. A at x 100 to 300, B at x 400 to 600, y 100 to 300 both.
    ui.column({.id = "glassA", .width = ui::px(200.0F), .height = ui::px(200.0F), .padding = 50.0F, .floating = true,
               .offset = {100.0F, 100.0F}, .radius = 20.0F, .shadow = std::nullopt, .blur = blur}, [&] {
      ui.box({.width = ui::px(30.0F), .height = ui::px(30.0F), .fill = {0.0F, 1.0F, 0.0F, 1.0F}});
    });
    ui.box({.id = "red", .width = ui::px(40.0F), .height = ui::px(40.0F), .floating = true,
            .offset = {480.0F, 180.0F}, .fill = {1.0F, 0.0F, 0.0F, 1.0F}, .shadow = std::nullopt});
    ui.box({.id = "glassB", .width = ui::px(200.0F), .height = ui::px(200.0F), .floating = true,
            .offset = {400.0F, 100.0F}, .radius = 20.0F, .shadow = std::nullopt, .blur = blur});
    ui.box({.id = "blue", .width = ui::px(20.0F), .height = ui::px(20.0F), .floating = true,
            .offset = {560.0F, 120.0F}, .fill = {0.0F, 0.0F, 1.0F, 1.0F}, .shadow = std::nullopt});
    return;
  }
  auto const side = s.blur_cover ? ui::vec2{1200.0F, 700.0F} : ui::vec2{200.0F, 200.0F};
  ui.box({.id = "glass", .width = ui::px(side.x), .height = ui::px(side.y), .floating = true,
          .offset = {100.0F, 100.0F}, .radius = 20.0F, .shadow = std::nullopt, .blur = blur});
  if (s.blur_stack) {
    // Glass over glass: the second box sits over the right half of the first.
    if (blur) {
      blur->tint = {0.0F, 0.0F, 0.0F, 0.0F};
    }
    ui.box({.id = "glass2", .width = ui::px(200.0F), .height = ui::px(200.0F), .floating = true,
            .offset = {200.0F, 100.0F}, .radius = 20.0F, .shadow = std::nullopt, .blur = blur, .z = 1});
  }
}

// Black window. A white pane at (100, 100), 200 x 200, radius 40, with a red child of 400 x 400 (the
// child is clipped by the rounded shape, so the corners of the pane stay black). A second pane holds a
// column of rows in a scroll region.
void declare_rounded_clip(ui::context& ui) {
  ui.theme.fade_first_frame = false;
  ui.theme.background = {0.0F, 0.0F, 0.0F, 1.0F};
  ui.column({.id = "pane", .width = ui::px(200.0F), .height = ui::px(200.0F), .clip = true, .floating = true,
             .offset = {100.0F, 100.0F}, .fill = {1.0F, 1.0F, 1.0F, 1.0F}, .radius = 40.0F, .shadow = std::nullopt}, [&] {
    ui.box({.id = "child", .width = ui::px(400.0F), .height = ui::px(400.0F), .fill = {1.0F, 0.0F, 0.0F, 1.0F}});
  });
  ui.column({.id = "scroll_pane", .width = ui::px(200.0F), .height = ui::px(200.0F), .clip = true, .floating = true,
             .offset = {400.0F, 100.0F}, .fill = {1.0F, 1.0F, 1.0F, 1.0F}, .radius = 40.0F, .shadow = std::nullopt}, [&] {
    ui.scroll("list", {.width = ui::grow(), .height = ui::grow()}, [&] {
      for (int i = 0; i < 20; ++i) {
        ui.box({.id = "row" + std::to_string(i), .width = ui::grow(), .height = ui::px(40.0F), .fill = {0.0F, 0.0F, 1.0F, 1.0F}});
      }
    });
  });
}

void declare_gradient(ui::context& ui) {
  ui.theme.fade_first_frame = false;
  ui.theme.background = {0.0F, 0.0F, 0.0F, 1.0F};
  ui.box({.id = "lr", .width = ui::px(200.0F), .height = ui::px(100.0F), .floating = true, .offset = {100.0F, 100.0F},
          .fill_gradient = ui::gradient_style{.from = {1.0F, 0.0F, 0.0F, 1.0F}, .to = {0.0F, 0.0F, 1.0F, 1.0F}, .angle = 0.0F},
          .shadow = std::nullopt});
  ui.box({.id = "fade", .width = ui::px(200.0F), .height = ui::px(100.0F), .floating = true, .offset = {100.0F, 250.0F},
          .fill_gradient = ui::gradient_style{.from = {1.0F, 0.0F, 0.0F, 1.0F}, .to = {0.0F, 0.0F, 1.0F, 0.0F}, .angle = 0.0F},
          .shadow = std::nullopt});
  ui.box({.id = "three", .width = ui::px(100.0F), .height = ui::px(200.0F), .floating = true, .offset = {400.0F, 100.0F},
          .fill_gradient = ui::gradient_style{.from = {1.0F, 1.0F, 1.0F, 1.0F}, .to = {0.0F, 0.0F, 0.0F, 1.0F},
                                               .angle = std::numbers::pi_v<float> * 0.5F, .mid = ui::color{0.0F, 1.0F, 0.0F, 1.0F}},
          .radius = 20.0F, .shadow = std::nullopt});
}

void declare(ui::context& ui, state& s) {
  if (s.rounded_clip) {
    declare_rounded_clip(ui);
    return;
  }
  if (s.gradient) {
    declare_gradient(ui);
    return;
  }
  if (s.card_share) {
    ui.dock_space("dock", {.width = ui::grow(), .height = ui::grow()}, [&] {
      if (!s.second_window) {
        ui.window("tools", {.at = s.pane_at, .dock = ui::dock_style{.title = "Tools"}},
                  [&](ui::context& in) { in.button("p", {.width = ui::px(80.0F)}); });
      }
    });
    return;
  }
  if (s.card_dock) {
    ui.dock_space("dock", {.width = ui::grow(), .height = ui::grow()}, [&] {
      ui.window("tools", {.at = s.pane_at, .dock = ui::dock_style{.title = "Tools"}},
                [&](ui::context& in) { in.button("p", {.width = ui::px(80.0F)}); });
    });
    return;
  }
  if (s.popup_os) {
    auto const view = ui.viewport_size();
    ui.box({.id = "area", .width = ui::grow(), .height = ui::grow()});
    ui.menu("ctx", {.anchor = {.area = ui::rect{view.x - 4.0F, view.y - 4.0F, 0.0F, 0.0F}, .side = ui::anchor_side::over},
                    .open = &s.popup_open},
            [&](ui::context& menu) {
              for (auto const* name : {"one", "two", "three"}) {
                if (menu.menu_item(name)) {
                  s.popup_item = name;
                }
              }
            });
    return;
  }
  if (s.sliders) {
    if (s.dark_theme) {
      ui.theme = ui::theme::rose_pine();
    }
    ui.panel({.id = "sliders", .width = ui::px(300.0F), .gap = 10.0F}, [&] {
      for (auto i = 0; i < 5; ++i) {
        ui.slider(std::string{"v"} + std::to_string(i), s.slider_values[i], 0.0F, 1.0F, {.width = ui::grow()});
      }
      for (auto i = 0; i < 3; ++i) {
        ui.range_slider(std::string{"r"} + std::to_string(i), s.range_values[i][0], s.range_values[i][1], 0.0F, 10.0F,
                        {.width = ui::grow()});
      }
    });
    return;
  }
  if (s.text) {
    ui.panel({.id = "text", .width = ui::px(520.0F)}, [&] {
      ui.label("The quick brown fox jumps over the lazy dog 0123456789");
      ui.label("h\xC3\xA9llo w\xC3\xB6rld e\xCC\x81 \xE4\xB8\xAD\xE6\x96\x87 \xF0\x9F\x98\x80 \xF0\x9F\x87\xA9\xF0\x9F\x87\xAA \xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9");
      ui.box({.text = ui::text_style{"small text", 9.0F}});
      ui.box({.text = ui::text_style{"large text", 30.0F}});
      ui.button("b", {.text = ui::text_style{"a button"}});
    });
    return;
  }
  if (s.blur != 0) {
    declare_blur(ui, s);
    return;
  }
  if (s.expand_after > 0.0 && ui.time() >= s.expand_after) {
    s.expanded = true;
  }
  auto const wide = s.wide_after > 0.0 && ui.time() >= s.wide_after;
  ui.theme.panel_opacity = s.glass ? 0.4F : 1.0F;
  if (s.no_panel_blur) {
    ui.theme.panel_blur = std::nullopt;
  }
  if (s.glass_blur) {
    ui.theme.panel_blur = ui::blur_style{.radius = 10.0F};
  }
  ui.column({.padding = 24.0F, .gap = 16.0F, .limits_window = ui::window_limit{}}, [&] {
    ui.panel({.id = "controls", .width = ui::px(wide ? 460.0F : 280.0F)}, [&] {
      ui.row({.width = ui::grow(), .gap = 8.0F}, [&] {
        ui.button("a", {.width = ui::grow()});
        ui.button("b", {.width = ui::grow()});
        if (ui.button("c", {.width = ui::grow()})) {
          ++s.clicks;
        }
      });
      ui.checkbox("expand", s.expanded);
      ui.column({.id = "section", .width = ui::grow(), .height = ui::px(s.expanded ? 100.0F : 0.0F),
                 .gap = 8.0F, .clip = true},
                [&] {
                  ui.slider("red", s.red, 0.0F, 1.0F, {.width = ui::grow()});
                  ui.slider("green", s.green, 0.0F, 1.0F, {.width = ui::grow()});
                  ui.slider("blue", s.blue, 0.0F, 1.0F, {.width = ui::grow()});
                });
      ui.checkbox("dark", s.dark);
    });
    ui.panel({.id = "counter", .width = ui::px(280.0F)}, [&] {
      ui.row({.gap = 4.0F}, [&] {
        for (int i = 0; i < std::min(s.clicks, 12); ++i) {
          ui.box({.width = ui::px(12.0F), .height = ui::px(12.0F), .fill = ui.theme.accent, .radius = 3.0F});
        }
      });
    });
  });
  if (s.pane) {
    // The body takes the context, so the pane can leave the window.
    ui.window("pane", {.at = s.pane_at}, [&](ui::context& in) { in.button("p", {.width = ui::px(80.0F)}); });
  }
}

}  // namespace

int main(int argc, char** argv) {
  ui::gui_config config;
  bool verify = false;
  bool spawn = false;
  bool tear = false;
  bool grip = false;  // --grip: a fit window with a resize grip, dragged by events
  bool grip_hold = false;  // --grip-hold: the same, no events; the button moves the window
  bool rss = false;  // --rss: resident memory at exit
  bool keep = false;  // with --tear: leave the new window open
  bool redock = false;
  char const* dump = nullptr;
  double dump_after = 0.0;
  int windows = 1;
  int close_second = 0;
  bool file_dialog = false;
  state shared;
  for (int i = 1; i < argc; ++i) {
    auto const is = [&](char const* name) { return std::strcmp(argv[i], name) == 0; };
    auto const has_value = i + 1 < argc;
    if (is("--verify")) {
      verify = true;
    } else if (is("--dump") && has_value) {
      dump = argv[++i];
    } else if (is("--dump-after") && has_value) {
      dump_after = std::strtod(argv[++i], nullptr);
    } else if (is("--seconds") && has_value) {
      config.max_seconds = std::strtod(argv[++i], nullptr);
    } else if (is("--frames") && has_value) {
      config.max_frames = static_cast<std::uint32_t>(std::strtoul(argv[++i], nullptr, 10));
    } else if (is("--windows") && has_value) {
      windows = std::atoi(argv[++i]);
    } else if (is("--close-second") && has_value) {
      close_second = std::atoi(argv[++i]);
    } else if (is("--expand-after") && has_value) {
      shared.expand_after = std::strtod(argv[++i], nullptr);
    } else if (is("--wide-after") && has_value) {
      shared.wide_after = std::strtod(argv[++i], nullptr);
    } else if (is("--spawn")) {
      spawn = true;
    } else if (is("--pane")) {
      shared.pane = true;
    } else if (is("--layout-file") && has_value) {
      config.layout_file = argv[++i];
    } else if (is("--pane-at") && i + 2 < argc) {
      shared.pane = true;
      shared.pane_at = {std::strtof(argv[i + 1], nullptr), std::strtof(argv[i + 2], nullptr)};
      i += 2;
    } else if (is("--blur") || is("--blur=z")) {
      shared.blur = 1;
    } else if (is("--blur=mask")) {
      shared.blur = 2;
    } else if (is("--blur-stack")) {
      shared.blur_stack = true;
    } else if (is("--blur-mixed")) {
      shared.blur_mixed = true;
    } else if (is("--blur-kawase")) {
      shared.blur_kawase = true;
    } else if (is("--rounded-clip")) {
      shared.rounded_clip = true;
    } else if (is("--gradient")) {
      shared.gradient = true;
    } else if (is("--blur-alpha")) {
      shared.blur_alpha = true;
    } else if (is("--rss")) {
      rss = true;
    } else if (is("--blur-cover")) {
      shared.blur_cover = true;
    } else if (is("--blur-off")) {
      shared.blur_off = true;
    } else if (is("--blur-radius") && has_value) {
      shared.blur_radius = std::strtof(argv[++i], nullptr);
    } else if (is("--glass-blur")) {
      shared.glass = true;
      shared.glass_blur = true;
    } else if (is("--glass")) {
      shared.glass = true;
    } else if (is("--fit")) {
      shared.fit = true;
    } else if (is("--floating")) {
      shared.floating = true;
    } else if (is("--lock") && has_value) {
      shared.lock_seconds = std::strtod(argv[++i], nullptr);
    } else if (is("--layer-text")) {
      shared.layer_text = true;
      shared.layer = 2;
    } else if (is("--layer-blur")) {
      shared.layer_blur = true;
      shared.layer = 2;
    } else if (is("--no-panel-blur")) {
      shared.no_panel_blur = true;
    } else if (is("--damage")) {
      config.damage = ui::damage_mode::all;
    } else if (is("--no-damage")) {
      config.damage = ui::damage_mode::off;
    } else if (is("--layer-all")) {
      shared.layer_all = true;
      shared.layer = 2;
    } else if (is("--layer-output") && has_value) {
      shared.layer_output = argv[++i];
    } else if (is("--layer-keyboard") && has_value) {
      auto const mode = std::string{argv[++i]};
      shared.layer_keyboard = mode == "exclusive" ? 1 : mode == "on_demand" ? 2 : 0;
    } else if (is("--layer-hide-after") && has_value) {
      shared.layer_hide_after = std::strtod(argv[++i], nullptr);
    } else if (is("--layer-grow-after") && has_value) {
      shared.layer_grow_after = std::strtod(argv[++i], nullptr);
    } else if (is("--layer-auto-zone")) {
      shared.layer_auto_zone = true;
    } else if (is("--layer-nodes")) {
      shared.layer_nodes = true;
      shared.layer = 3;
    } else if (is("--layer")) {
      shared.layer = 2;
      if (has_value && argv[i + 1][0] != '-') {
        auto const name = std::string{argv[++i]};
        shared.layer = name == "background" ? 0 : name == "bottom" ? 1 : name == "overlay" ? 3 : 2;
      }
    } else if (is("--popup-os")) {
      shared.popup_os = true;
    } else if (is("--sliders")) {
      shared.sliders = true;
    } else if (is("--dark-theme")) {
      shared.dark_theme = true;
    } else if (is("--text")) {
      shared.text = true;
    } else if (is("--card")) {
      shared.card = true;
    } else if (is("--file-dialog")) {
      file_dialog = true;
    } else if (is("--card-share")) {
      shared.card_share = true;
      tear = true;
      keep = true;
    } else if (is("--card-dock")) {
      shared.card_dock = true;
      tear = true;
      keep = true;
    } else if (is("--tear")) {
      tear = true;
      shared.pane = true;
    } else if (is("--grip-hold")) {
      grip = true;
      grip_hold = true;
    } else if (is("--grip")) {
      grip = true;
    } else if (is("--keep")) {
      keep = true;
    } else if (is("--redock")) {
      redock = true;
    } else if (is("--log-frames")) {
      config.log_frames = true;
    } else if (is("--fifo")) {
      config.mailbox = false;
    } else if (is("--gpu-high")) {
      config.low_power_gpu = false;
    }
  }
  if (verify) {
    config.max_frames = 90;
  }
  if (verify || dump != nullptr) {
    config.fixed_time_step = 1.0 / 60.0;  // the result does not depend on speed
  }

  config.compositor_move = grip_hold;
  ui::gui gui{config};
  if (dump != nullptr && shared.layer >= 0) {
    // The frame of the layer surface goes next to the one of the window.
    std::string const layer_path = std::string{dump} + ".layer";
    gui.capture("layer", dump_after, [layer_path](mm::gfx::extent2 extent, std::span<std::byte const> pixels) {
      if (auto* const file = std::fopen(layer_path.c_str(), "wb")) {
        std::fprintf(file, "%u %u\n", extent.width, extent.height);
        std::fwrite(pixels.data(), 1, pixels.size(), file);
        std::fclose(file);
      }
    });
  }
  if (shared.text) {
    for (auto const* pattern : {"sans", "Lilex Nerd Font Mono:style=Regular"}) {
      if (auto font = ui::stb_font::from_file(ui::find_system_font(pattern))) {
        gui.fonts().add(std::move(font));
      }
    }
    gui.fonts().set_fallback(ui::fontconfig_fallback());
  }
  auto verify_failed = false;
  auto const blur_scene = shared.blur != 0;
  auto const stack = shared.blur_stack;
  auto const blur_mode = shared.blur;
  auto const shape_scene = shared.rounded_clip ? 1 : (shared.gradient ? 2 : 0);
  auto const scene_kind = shared.blur_mixed ? 2 : (shared.blur_alpha ? 3 : 0);
  for (int n = 0; n < windows && (verify || dump != nullptr); ++n) {
    auto const path = dump != nullptr ? std::string{dump} + (windows > 1 ? "." + std::to_string(n) : "") : std::string{};
    auto const first = n == 0;
    auto const after = verify ? static_cast<double>(config.max_frames - 1U) / 60.0 - 1.0e-6 : dump_after;
    gui.capture("probe " + std::to_string(n + 1), after,
                [&verify_failed, path, first, verify, blur_scene, stack, blur_mode, scene_kind, shape_scene](mm::gfx::extent2 extent, std::span<std::byte const> pixels) {
                  if (!path.empty()) {
                    if (auto* const file = std::fopen(path.c_str(), "wb")) {
                      std::fprintf(file, "%u %u\n", extent.width, extent.height);
                      std::fwrite(pixels.data(), 1, pixels.size(), file);
                      std::fclose(file);
                    }
                  }
                  auto const px = [&](std::uint32_t x, std::uint32_t y, std::size_t channel) {
                    return std::to_integer<int>(pixels[(std::size_t{y} * extent.width + x) * 4U + channel]);
                  };
                  if (verify && first && shape_scene == 1) {
                    // BGRA. The corner of the pane is 40 units round: the point (108, 108) is 45 from the
                    // centre of the corner circle (outside), (115, 115) is 35 (inside). Without a rounded
                    // clip the red child shows in both.
                    auto const out_r = px(108, 108, 2);
                    auto const out_all = out_r + px(108, 108, 1) + px(108, 108, 0);
                    auto const in_r = px(115, 115, 2);
                    auto const in_g = px(115, 115, 1);
                    auto const mid_r = px(200, 200, 2);
                    auto const far_all = px(310, 150, 2) + px(310, 150, 1) + px(310, 150, 0);
                    // The scroll pane (x 400 to 600): its corner is black, its rows blue.
                    auto const s_out = px(408, 108, 2) + px(408, 108, 1) + px(408, 108, 0);
                    auto const s_in_b = px(500, 200, 0);
                    auto const s_in_r = px(500, 200, 2);
                    // The edge is anti-aliased: on the circle (distance 40 from (140, 140) at 45 degrees:
                    // (111.72, 111.72)) the pixel is about half.
                    auto const edge = px(111, 111, 2);
                    std::printf("rounded clip: outside corner=%d inside corner r=%d g=%d middle r=%d far=%d scroll corner=%d "
                                "scroll row b=%d r=%d edge r=%d\n",
                                out_all, in_r, in_g, mid_r, far_all, s_out, s_in_b, s_in_r, edge);
                    auto const ok = out_all < 12 && in_r > 240 && in_g < 20 && mid_r > 240 && far_all < 12 && s_out < 12 &&
                                    s_in_b > 240 && s_in_r < 20 && edge > 20 && edge < 235;
                    if (!ok) {
                      std::fputs("verify failed\n", stderr);
                      verify_failed = true;
                    }
                  } else if (verify && first && shape_scene == 2) {
                    // BGRA, on black. Left to right, red to blue: x 101 is red, 299 is blue, the middle is
                    // purple. The second box goes from opaque red to transparent: halfway it is half red
                    // (premultiplied mix), not a dim purple. The third: white, green at the middle, black.
                    auto const start_r = px(101, 150, 2);
                    auto const start_b = px(101, 150, 0);
                    auto const end_b = px(298, 150, 0);
                    auto const end_r = px(298, 150, 2);
                    auto const mid_r = px(200, 150, 2);
                    auto const mid_b = px(200, 150, 0);
                    auto const fade_r = px(200, 300, 2);
                    auto const fade_b = px(200, 300, 0);
                    auto const top_g = px(450, 112, 1);
                    auto const top_r = px(450, 112, 2);
                    auto const centre_g = px(450, 200, 1);
                    auto const centre_r = px(450, 200, 2);
                    auto const bottom_g = px(450, 288, 1);
                    auto const corner_all = px(401, 101, 2) + px(401, 101, 1) + px(401, 101, 0);
                    std::printf("gradient: start r=%d b=%d end b=%d r=%d middle r=%d b=%d fade r=%d b=%d top g=%d r=%d "
                                "centre g=%d r=%d bottom g=%d corner=%d\n",
                                start_r, start_b, end_b, end_r, mid_r, mid_b, fade_r, fade_b, top_g, top_r, centre_g,
                                centre_r, bottom_g, corner_all);
                    auto const ok = start_r > 240 && start_b < 15 && end_b > 240 && end_r < 15 && mid_r > 110 && mid_r < 145 &&
                                    mid_b > 110 && mid_b < 145 && fade_r > 110 && fade_r < 145 && fade_b < 8 && top_g > 200 &&
                                    top_r > 130 && centre_g > 240 && centre_r < 20 && bottom_g < 40 && corner_all < 12;
                    if (!ok) {
                      std::fputs("verify failed\n", stderr);
                      verify_failed = true;
                    }
                  } else if (verify && first && blur_scene && scene_kind == 2) {
                    // BGRA. See declare_blur: the red box is under B only.
                    auto const red_r = px(500, 200, 2);
                    auto const red_g = px(500, 200, 1);
                    auto const green_g = px(165, 165, 1);
                    auto const green_r = px(165, 165, 2);
                    auto const halo = std::abs(px(140, 165, 2) - px(140, 165, 1));
                    auto const blue_b = px(570, 130, 0);
                    auto const blue_r = px(570, 130, 2);
                    auto const hidden = px(524, 200, 2) - px(524, 200, 1);
                    std::printf("blur mixed: red under B r-g=%d, child of A sharp g=%d r=%d, halo around it=%d, "
                                "blue after B b=%d r=%d, just outside the red box=%d\n",
                                red_r - red_g, green_g, green_r, halo, blue_b, blue_r, hidden);
                    // The red box is in the copy under B and blurred (reddish at the middle, half a red just outside its edge), the child of A is sharp and not in
                    // the copy under A (no halo), the box declared after B is on top.
                    auto const ok = red_r - red_g > 150 && hidden > 40 && hidden < 150 && green_g > 240 && green_r < 20 &&
                                    halo < 25 && blue_b > 240 && blue_r < 20;
                    if (!ok) {
                      std::fputs("verify failed\n", stderr);
                      verify_failed = true;
                    }
                  } else if (verify && first && blur_scene && scene_kind == 3) {
                    // Stripes of alpha 0.5 on a transparent window: the glass has the blurred alpha (0.5),
                    // not the sharp scene under it on top of it (that gives 0.75).
                    auto const inside = px(155, 200, 3);
                    auto const outside = px(155, 50, 3);
                    auto const grey = px(155, 200, 2);
                    std::printf("blur alpha: inside=%d outside=%d grey=%d\n", inside, outside, grey);
                    if (inside < 120 || inside > 136 || outside < 120 || outside > 136 || grey < 54 || grey > 74) {
                      std::fputs("verify failed\n", stderr);
                      verify_failed = true;
                    }
                  } else if (verify && first && blur_scene && stack) {
                    // The tinted first box is red and grey. The second one, over its right
                    // half, blurs it in z order (red) and does not with mask (the stripes).
                    auto const at = (std::size_t{200} * extent.width + 250U) * 4U;
                    auto const r = std::to_integer<int>(pixels[at + 2U]);
                    auto const g = std::to_integer<int>(pixels[at + 1U]);
                    std::printf("blur stack pixel: r=%d g=%d\n", r, g);
                    auto const red = r - g > 80;
                    if (red != (blur_mode == 1)) {
                      std::fputs("verify failed\n", stderr);
                      verify_failed = true;
                    }
                  } else if (verify && first && blur_scene) {
                    // BGRA. Stripes of 10 starting black: x 150 to 159 is white. The glass
                    // is x 100 to 300 (corners cut by 20), y 100 to 300.
                    auto const grey = [&](std::uint32_t x, std::uint32_t y) {
                      return std::to_integer<int>(pixels[(std::size_t{y} * extent.width + x) * 4U + 2U]);
                    };
                    auto const inside = grey(155, 200);
                    auto const outside = grey(55, 200);   // white stripe
                    auto const corner = grey(101, 101);   // cut off by the radius: sharp, black
                    std::printf("blur pixels: inside=%d outside=%d corner=%d\n", inside, outside, corner);
                    if (inside < 90 || inside > 170 || outside < 250 || corner > 5) {
                      std::fputs("verify failed\n", stderr);
                      verify_failed = true;
                    }
                  } else if (verify && first) {
                    // A pixel inside the panel, left of the first widget. BGRA.
                    auto const at = (std::size_t{30} * extent.width + 30U) * 4U;
                    auto const r = std::to_integer<int>(pixels[at + 2U]);
                    auto const b = std::to_integer<int>(pixels[at]);
                    // The panel is glass over a blurred background: near the colour of the panel.
                    auto const panel = ui::theme{}.panel;
                    auto const near_panel = std::abs(r - static_cast<int>(panel.r * 255.0F + 0.5F)) <= 6 &&
                                            std::abs(b - static_cast<int>(panel.b * 255.0F + 0.5F)) <= 6;
                    std::printf("panel pixel: r=%d b=%d%s\n", r, b, near_panel ? " matches the theme" : "");
                    if (!near_panel) {
                      std::fputs("verify failed\n", stderr);
                      verify_failed = true;
                    }
                  }
                });
  }

  auto child_open = false;
  auto child_spawned = false;
  auto child_frames = 0;
  auto frames = 0;
  std::size_t windows_torn = 0;
  ui::rect grip_before;
  ui::rect grip_after;
  std::size_t windows_docked = 0;
  using clock = std::chrono::steady_clock;
  auto grip_start = 0;
  auto const started = clock::now();
  auto last = clock::now();
  auto before_max = 0.0;
  auto closing = 0.0;
  auto after_max = 0.0;
  std::vector<std::thread> dialog_threads;
  bool dialog_ended = false;
  auto popup_closed_frame = 0;
  int dialog_started_frame = 0;
  if (file_dialog) {
    gui.set_dialog_backend([&dialog_threads](ui::dialog_request const& request, ui::dialog_done done) {
      auto const count = request.options.filters.size();
      dialog_threads.emplace_back([done = std::move(done), count] {
        std::this_thread::sleep_for(std::chrono::milliseconds{100});
        done({.status = ui::dialog_status::chosen, .paths = {"/fake/a.png", "/fake/b.jpg"},
              .filter = static_cast<int>(count) - 1, .error = {}});
      });
    });
  }
  while (gui.frame()) {
    ++frames;
    if (file_dialog && !dialog_ended) {
      if (frames == 3) {
        bool const first = gui.open_file("probe_open", {.filters = {{"Images", "png;jpg"}, {"All", "*"}}, .many = true});
        bool const second = gui.open_file("probe_open", {});
        dialog_started_frame = frames;
        std::printf("dialog: started=%d duplicate refused=%d\n", first ? 1 : 0, second ? 0 : 1);
      }
      if (auto const result = gui.file_dialog_result("probe_open"); result.has_value()) {
        dialog_ended = true;
        std::printf("dialog: status=%d paths=%zu first=%s filter=%d after %d frames\n", static_cast<int>(result->status),
                    result->paths.size(), result->paths.empty() ? "" : result->paths[0].c_str(), result->filter,
                    frames - dialog_started_frame);
      }
    }
    if (shared.popup_os) {
      if (frames == 30) {
        std::printf("popup: windows while open=%zu\n", gui.window_count());
      }
      if (!shared.popup_open && popup_closed_frame == 0) {
        popup_closed_frame = frames;
        std::printf("popup: closed item='%s'\n", shared.popup_item.c_str());
      }
      if (popup_closed_frame > 0 && frames == popup_closed_frame + 5) {
        std::printf("popup: windows after close=%zu\n", gui.window_count());
        std::fflush(stdout);
      }
    }
    if (close_second > 0) {
      auto const now = clock::now();
      auto const ms = std::chrono::duration<double, std::milli>(now - last).count();
      last = now;
      if (frames > 5 && frames < close_second) before_max = std::max(before_max, ms);
      if (frames == close_second || frames == close_second + 1) closing = std::max(closing, ms);
      if (frames > close_second + 1) after_max = std::max(after_max, ms);
    }
    if (tear) {
      // The pane is at (330, 24) with 12 of padding: its bar is near (360, 42).
      auto* const first = gui.find_context("probe 1");
      auto const at = [&](float x, float y) { first->push(ui::pointer_moved{{x, y}}, 0.0); };
      if (first != nullptr) {
        if (frames == 8) at(360.0F, 42.0F);
        if (frames == 9) first->push(ui::pointer_button_changed{ui::pointer_button::left, true}, 0.0);
        if (frames == 10) at(-300.0F, 300.0F);
        if (frames == 14) first->push(ui::pointer_button_changed{ui::pointer_button::left, false}, 0.0);
        if (frames == 13) windows_torn = gui.window_count();
        if (frames == 20 && !keep && !redock) {
          if (auto* const torn = gui.find_context("pane")) torn->close_window();
        }
        if (redock) {
          // The bar of the new window: first child of a panel with 12 of padding.
          auto* const torn = gui.find_context("pane");
          if (torn != nullptr && frames == 18) torn->push(ui::pointer_moved{{30.0F, 18.0F}}, 0.0);
          if (torn != nullptr && frames == 20) {
            for (auto n = 0; n < 2; ++n) {
              torn->push(ui::pointer_button_changed{ui::pointer_button::left, true}, 0.0);
              torn->push(ui::pointer_button_changed{ui::pointer_button::left, false}, 0.0);
            }
          }
        }
        if (frames == 26) windows_docked = gui.window_count();
      }
    }
    if (grip) {
      // The grip is the corner of the window: its right and bottom edge are the size.
      gui.window("grip", {.floating = true, .fit = true, .resizable = true, .grip = ui::grip_style{}},
                 [&](ui::context& ui) {
                   ui.panel({.width = ui::grow(), .height = ui::grow()}, [&] {
                     ui.button("x", {.width = ui::px(96.0F), .height = ui::px(28.0F)});
                     if (grip_hold) ui.host().window_drag("x");  // the compositor moves the window by it
                   });
                 });
      if (auto* const win = gui.find_context("grip")) {
        auto const corner = win->presented_of("window_grip");
        auto const at = [&](float x, float y) { win->push(ui::pointer_moved{{x, y}}, 0.0); };
        // The compositor needs a moment to float and to know the window.
        if (grip_hold) {
          grip_after = corner;
          if (!(grip_before.w > 0.0F)) grip_before = corner;
        } else if (grip_start == 0 && std::chrono::duration<double>(clock::now() - started).count() > 1.5) {
          grip_start = frames;
        }
        auto const step = grip_start > 0 && !grip_hold ? frames - grip_start : -1;
        if (step == 0) grip_before = corner;
        if (step == 1) at(corner.x + 6.0F, corner.y + 6.0F);
        if (step == 3) win->push(ui::pointer_button_changed{ui::pointer_button::left, true}, 0.0);
        if (step == 5) at(corner.x + 6.0F + 90.0F, corner.y + 6.0F + 50.0F);
        if (step == 40) win->push(ui::pointer_button_changed{ui::pointer_button::left, false}, 0.0);
        if (step == 400) grip_after = corner;
      }
    }
    for (int n = 0; n < windows && !grip && !(close_second > 0 && n == 1 && frames >= close_second); ++n) {
      gui.window("probe " + std::to_string(n + 1),
                 {.floating = shared.fit || shared.floating, .fit = shared.fit, .transparent = shared.card},
                 [&](ui::context& ui) {
                   if (shared.fit) {
                     ui.button("x", {.width = ui::px(96.0F), .height = ui::px(28.0F)});
                   } else {
                     shared.second_window = n == 1;
                     declare(ui, shared);
                   }
                 });
    }
    if (shared.lock_seconds >= 0.0 &&
        std::chrono::duration<double>(clock::now() - started).count() < shared.lock_seconds) {
      static auto lock_reported = ui::lock_state::unavailable;
      auto const state = gui.lock_session("lock", [&](ui::context& lui, ui::layer_output const&) {
        lui.box({.width = ui::grow(), .height = ui::grow(), .fill = {0.0F, 0.0F, 1.0F, 1.0F}});
      });
      if (state != lock_reported) {
        lock_reported = state;
        std::printf("lock: %s\n", state == ui::lock_state::locked      ? "locked"
                                   : state == ui::lock_state::refused   ? "refused"
                                   : state == ui::lock_state::requested ? "requested"
                                                                        : "unavailable");
        std::fflush(stdout);
      }
    }
    if (shared.layer >= 0 && !shared.layer_open) {
      std::fputs("layer: closed\n", stdout);
      shared.layer = -1;
    }
    if (shared.layer >= 0) {
      ui::layer_options bar;
      bar.level = static_cast<ui::layer_level>(shared.layer);
      bar.exclusive_zone = 28.0F;
      bar.name_space = "mm-ui-probe";
      if (!shared.layer_output.empty()) {
        // A number is the index of the display, else its name in SDL.
        if (std::all_of(shared.layer_output.begin(), shared.layer_output.end(), [](char c) { return c >= '0' && c <= '9'; })) {
          bar.output = static_cast<std::uint32_t>(std::stoul(shared.layer_output));
        } else {
          bar.output_name = shared.layer_output;
        }
      }
      bar.keyboard = static_cast<ui::keyboard_mode>(shared.layer_keyboard);
      if (shared.layer_hide_after >= 0.0) {
        auto const seen = std::chrono::duration<double>(clock::now() - started).count();
        bar.visible = seen < shared.layer_hide_after || seen >= shared.layer_hide_after + 2.0;
      }
      bar.exclusive_auto = shared.layer_auto_zone;
      bar.open = &shared.layer_open;
      auto const bar_height =
        shared.layer_grow_after >= 0.0 &&
            std::chrono::duration<double>(clock::now() - started).count() >= shared.layer_grow_after
          ? 56.0F
          : 28.0F;
      if (shared.layer_nodes) {
        bar.anchor = ui::edge::top | ui::edge::bottom | ui::edge::left | ui::edge::right;
        bar.exclusive_zone = 0.0F;
        bar.input = ui::input_mode::nodes;
      }
      if (shared.layer_all) {
        bar.exclusive_zone = 28.0F;
        if (gui.layer_on_outputs("layer", bar, [&](ui::context& lui, ui::layer_output const& output) {
              lui.row({.width = ui::grow(), .height = ui::px(28.0F), .fill = {1.0F, 0.0F, 0.0F, 1.0F}}, [&] {
                lui.label(output.name);
              });
            }) == 0U) {
          std::fputs("layer: not available\n", stdout);
          shared.layer = -1;
        }
      } else if (!gui.layer("layer", bar, [&](ui::context& lui) {
            if (shared.layer_nodes) {
              lui.button("popup", {.width = ui::px(80.0F), .height = ui::px(30.0F), .floating = true,
                                   .offset = {100.0F, 100.0F}});
              return;
            }
            lui.row({.width = ui::grow(), .height = ui::px(bar_height), .fill = {1.0F, 0.0F, 0.0F, 1.0F}}, [&] {
              lui.label("layer");
              if (shared.layer_text && lui.text_field("t", shared.layer_value, {.width = ui::px(200.0F)})) {
                std::printf("layer: typed '%s'\n", shared.layer_value.c_str());
                std::fflush(stdout);
              }
              if (shared.layer_blur) {
                lui.box({.width = ui::px(200.0F), .height = ui::px(20.0F), .fill = {1.0F, 1.0F, 1.0F, 0.3F},
                         .blur = ui::blur_style{.mode = ui::blur_mode::compositor}});
              }
            });
          })) {
        std::fputs("layer: not available\n", stdout);
        shared.layer = -1;
      }
    }
    if (spawn && !child_spawned && frames >= 5) {
      child_spawned = true;
      child_open = true;
    }
    if (child_open) {
      gui.window("child", {.size = {300.0F, 200.0F}, .open = &child_open}, [&](ui::context& child) {
        child.panel({.width = ui::px(100.0F)}, [&] { child.button("x"); });
        if (++child_frames >= 10) {
          child.close_window();
        }
      });
    }
  }
  for (auto& worker : dialog_threads) {
    worker.join();
  }
  if (close_second > 0) {
    std::printf("close: loop ms per frame, before max=%.2f, closing frame=%.2f, after max=%.2f, windows left=%zu\n",
                before_max, closing, after_max, gui.window_count());
  }
  if (grip) {
    std::printf("grip: window %gx%g before, %gx%g after the drag\n", static_cast<double>(grip_before.right()),
                static_cast<double>(grip_before.bottom()), static_cast<double>(grip_after.right()),
                static_cast<double>(grip_after.bottom()));
  }
  if (shared.card_dock) {
    auto* const first = gui.find_context("probe 1");
    auto const* tree = first != nullptr ? first->dock_tree("dock") : nullptr;
    std::printf("card: windows=%zu panels in the tree=%d\n", gui.window_count(),
                tree != nullptr ? static_cast<int>(tree->panel_count()) : -1);
  }
  if (shared.card_share) {
    auto const count = [&gui](char const* name) {
      auto* const found = gui.find_context(name);
      auto const* tree = found != nullptr ? found->dock_tree("dock") : nullptr;
      return tree != nullptr ? static_cast<int>(tree->panel_count()) : -1;
    };
    std::printf("share: windows=%zu panels in the first=%d in the second=%d\n", gui.window_count(),
                count("probe 1"), count("probe 2"));
  }
  if (tear) {
    std::printf("tear: windows after the drag=%zu, after closing the new window=%zu\n", windows_torn,
                windows_docked);
  }
  if (spawn) {
    std::printf("spawned=%d child frames=%d child open=%d windows left=%zu\n", child_spawned ? 1 : 0,
                child_frames, child_open ? 1 : 0, gui.window_count());
  }
  if (rss) {
    long pages = 0;
    long resident = 0;
    if (auto* const file = std::fopen("/proc/self/statm", "r")) {
      if (std::fscanf(file, "%ld %ld", &pages, &resident) != 2) {
        resident = 0;
      }
      std::fclose(file);
    }
    std::printf("rss: %ld kB\n", resident * 4);
  }
  auto const code = gui.exit_code();
  return code != 0 ? code : (verify_failed ? 1 : 0);
}

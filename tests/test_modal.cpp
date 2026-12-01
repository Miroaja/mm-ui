// Modal windows: scrim, focus trap, dismissal, stacking, popups inside, confirm.
#include <cmath>
#include <cstdio>
#include <string>

#include <mm/ui.hpp>

namespace {

int g_failures = 0;

void check(bool condition, char const* what) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++g_failures;
  }
}

using namespace mm::ui;

constexpr float dt = 1.0F / 60.0F;
constexpr vec2 window_size{400.0F, 300.0F};

struct rig {
  context ui;
  double now{0.0};
  double tick() {
    now += static_cast<double>(dt);
    return now;
  }
  template <typename body>
  void frame(body&& declare) {
    ui.frame(tick(), window_size, 1.0F, std::forward<body>(declare));
  }
  void move(float x, float y) { ui.push(pointer_moved{{x, y}}, now); }
  void press() { ui.push(pointer_button_changed{pointer_button::left, true}, now); }
  void release() { ui.push(pointer_button_changed{pointer_button::left, false}, now); }
  void tap(key code, bool shift = false) {
    ui.push(key_changed{code, true, false, {shift, false, false, false}}, now);
    ui.push(key_changed{code, false, false, {shift, false, false, false}}, now);
  }
};

bool near(float a, float b) { return std::abs(a - b) < 0.01F; }

auto const modal_id = hash_id("modal", root_id);
auto const panel_id = hash_id("panel", modal_id);
auto const bar_id = hash_id("bar", panel_id);
auto const close_id = hash_id("close", bar_id);

// A page with an opener button and one modal.
struct page {
  rig r;
  bool open{false};
  bool dismiss{true};
  int behind_clicks{0};
  int inner_clicks{0};
  vec2 size{};
  bool with_open_flag{true};
  std::string title{"Settings"};
  bool closable{true};

  void frame() {
    r.frame([&] {
      if (r.ui.button("opener", {.width = px(80.0F), .height = px(28.0F), .floating = true, .offset = {20.0F, 20.0F},
                                 .layout_motion = motion::none})) {
        ++behind_clicks;
      }
      r.ui.modal("modal", {.open = with_open_flag ? &open : nullptr, .title = title, .closable = closable, .size = size,
                           .dismiss_on_scrim = dismiss},
                 [&] {
                   if (r.ui.button("ok", {.width = px(60.0F), .height = px(24.0F)})) {
                     ++inner_clicks;
                   }
                   (void)r.ui.button("other", {.width = px(60.0F), .height = px(24.0F)});
                 });
    });
  }
  void run(int n = 4) {
    for (auto i = 0; i < n; ++i) {
      frame();
    }
  }
  void click(float x, float y) {
    r.move(x, y);
    frame();
    r.press();
    r.release();
    frame();
  }
};

void test_modal_basics() {
  page p;
  p.run();
  check(p.r.ui.active_focus_scope() == 0U, "modal: closed: no scope");
  check(p.r.ui.hit_test_at({30.0F, 30.0F}) == hash_id("opener", root_id), "modal: closed: nothing blocks");
  p.open = true;
  p.run();
  check(p.r.ui.active_focus_scope() == modal_id, "modal: focus scope while open");
  auto const scrim = p.r.ui.presented_of(modal_id);
  check(near(scrim.x, 0.0F) && near(scrim.y, 0.0F) && near(scrim.w, window_size.x) && near(scrim.h, window_size.y),
        "modal: the scrim is the window");
  auto const panel = p.r.ui.presented_of(panel_id);
  check(panel.w > 0.0F && panel.w < window_size.x, "modal: the panel has a size");
  check(std::abs(panel.x + panel.w * 0.5F - 200.0F) < 1.0F && std::abs(panel.y + panel.h * 0.5F - 150.0F) < 1.0F,
        "modal: the panel is centred");
  check(p.r.ui.hit_test_at({30.0F, 30.0F}) == modal_id, "modal: the scrim blocks the button behind it");
  check(p.r.ui.hit_test_at({panel.x + 2.0F, panel.y + 2.0F}) == panel_id, "modal: the panel is on top of the scrim");
  check(p.r.ui.focused_id() != 0U, "modal: autofocus puts the focus inside");
  p.click(30.0F, 30.0F);
  check(p.behind_clicks == 0, "modal: a click behind does not reach the page");
  check(!p.open, "modal: but it closes on the scrim click");
  p.run(80);
  check(p.r.ui.debug().ghost_count() == 0U, "modal: no ghosts after the fade out");
  check(p.r.ui.hit_test_at({30.0F, 30.0F}) == hash_id("opener", root_id), "modal: closed: the page takes the pointer again");
}

void test_modal_fade() {
  page p;
  p.open = true;
  p.run(1);
  p.run(60);
  p.open = false;
  p.frame();
  check(p.r.ui.debug().ghost_count() > 0U, "modal fade: the scrim and the panel fade out as ghosts");
  check(p.r.ui.hit_test_at({30.0F, 30.0F}) == hash_id("opener", root_id), "modal fade: a ghost takes no pointer");
}

void test_modal_dismiss() {
  {
    page p;
    p.dismiss = false;
    p.open = true;
    p.run();
    p.click(30.0F, 30.0F);
    check(p.open, "modal dismiss: a click on the scrim does nothing when dismiss_on_scrim is false");
  }
  {
    page p;
    p.open = true;
    p.run();
    auto const panel = p.r.ui.presented_of(panel_id);
    p.click(panel.x + 3.0F, panel.bottom() - 3.0F);
    check(p.open, "modal dismiss: a click on the panel padding does not close it");
    auto const ok = p.r.ui.presented_of(hash_id("ok", panel_id));
    p.click(ok.x + 3.0F, ok.y + 3.0F);
    check(p.open && p.inner_clicks == 1, "modal dismiss: a click on a button inside reaches it");
  }
  {
    page p;
    p.open = true;
    p.run();
    p.r.tap(key::escape);
    p.frame();
    check(!p.open, "modal dismiss: Escape closes it");
  }
  {
    page p;
    p.open = true;
    p.run();
    auto const close = p.r.ui.presented_of(close_id);
    check(close.w > 0.0F, "modal dismiss: there is a close button");
    p.click(close.x + 3.0F, close.y + 3.0F);
    check(!p.open, "modal dismiss: the close button closes it");
  }
  {
    page p;
    p.open = true;
    p.run();
    check(p.r.ui.focused_id() == close_id, "modal dismiss: autofocus is on the close button");
    p.r.tap(key::enter);
    p.frame();
    check(!p.open, "modal dismiss: Enter on the close button closes it");
  }
  {
    page p;
    p.closable = false;
    p.title = {};
    p.open = true;
    p.run();
    check(p.r.ui.presented_of(close_id).w < 0.5F, "modal dismiss: no close button when it is off");
    check(p.r.ui.focused_id() == hash_id("ok", panel_id), "modal dismiss: then the first widget has the focus");
  }
  {
    page p;
    p.with_open_flag = false;
    p.open = true;
    p.run();
    p.r.tap(key::escape);
    p.click(30.0F, 30.0F);
    p.run();
    check(p.r.ui.active_focus_scope() == modal_id, "modal dismiss: with no flag it cannot be dismissed");
    check(p.r.ui.presented_of(close_id).w < 0.5F, "modal dismiss: and has no close button");
  }
}

void test_modal_focus() {
  page p;
  p.open = true;
  p.run();
  auto const in_modal = [&](id_type id) {
    return id == close_id || id == hash_id("ok", panel_id) || id == hash_id("other", panel_id);
  };
  for (auto i = 0; i < 9; ++i) {
    p.r.tap(key::tab);
    p.frame();
    check(in_modal(p.r.ui.focused_id()), "modal focus: Tab stays inside");
  }
  for (auto i = 0; i < 4; ++i) {
    p.r.tap(key::tab, true);
    p.frame();
    check(in_modal(p.r.ui.focused_id()), "modal focus: Shift+Tab stays inside");
  }
  p.r.tap(key::right);
  p.frame();
  check(in_modal(p.r.ui.focused_id()), "modal focus: arrows stay inside");
  p.click(30.0F, 30.0F);
  check(p.r.ui.focused_id() == 0U || in_modal(p.r.ui.focused_id()), "modal focus: a click behind does not take the focus");
}

void test_modal_restore() {
  rig r;
  auto open = false;
  auto frame = [&] {
    r.frame([&] {
      (void)r.ui.button("opener", {.width = px(80.0F), .height = px(28.0F), .floating = true, .offset = {20.0F, 20.0F},
                                   .layout_motion = motion::none});
      r.ui.modal("modal", {.open = &open}, [&] { (void)r.ui.button("ok", {.width = px(60.0F), .height = px(24.0F)}); });
    });
  };
  for (auto i = 0; i < 3; ++i) {
    frame();
  }
  r.move(30.0F, 30.0F);
  frame();
  r.press();
  r.release();
  frame();
  auto const opener = hash_id("opener", root_id);
  check(r.ui.focused_id() == opener, "modal restore: the opener has the focus");
  open = true;
  for (auto i = 0; i < 4; ++i) {
    frame();
  }
  check(r.ui.focused_id() != opener, "modal restore: the focus moved into the modal");
  r.tap(key::escape);
  frame();
  for (auto i = 0; i < 4; ++i) {
    frame();
  }
  check(!open && r.ui.focused_id() == opener, "modal restore: Escape gives the focus back");
}

void test_modal_stack() {
  rig r;
  auto first = true;
  auto second = true;
  auto frame = [&] {
    r.frame([&] {
      (void)r.ui.button("page", {.width = px(80.0F), .height = px(28.0F), .floating = true, .offset = {20.0F, 20.0F},
                                 .layout_motion = motion::none});
      r.ui.modal("a", {.open = &first, .title = "A"}, [&] {
        (void)r.ui.button("a_button", {.width = px(60.0F), .height = px(24.0F)});
        r.ui.modal("b", {.open = &second, .title = "B"},
                   [&] { (void)r.ui.button("b_button", {.width = px(60.0F), .height = px(24.0F)}); });
      });
    });
  };
  for (auto i = 0; i < 6; ++i) {
    frame();
  }
  auto const a = hash_id("a", root_id);
  auto const a_panel = hash_id("panel", a);
  auto const b = hash_id("b", a_panel);
  check(r.ui.active_focus_scope() == b, "modal stack: the last is active");
  check(r.ui.hit_test_at({30.0F, 30.0F}) == b, "modal stack: the top scrim takes the pointer");
  check(r.ui.presented_of(hash_id("panel", b)).w > 0.0F, "modal stack: the inner panel is shown");
  r.tap(key::escape);
  frame();
  check(first && !second, "modal stack: Escape closes the last modal only");
  for (auto i = 0; i < 6; ++i) {
    frame();
  }
  check(r.ui.active_focus_scope() == a, "modal stack: the first is active again");
  r.tap(key::escape);
  frame();
  check(!first, "modal stack: the next Escape closes the first");
  first = true;
  second = true;
  for (auto i = 0; i < 6; ++i) {
    frame();
  }
  r.move(30.0F, 30.0F);
  frame();
  r.press();
  r.release();
  frame();
  check(first && !second, "modal stack: a scrim click closes the top modal only");
}

void test_modal_siblings() {
  rig r;
  auto first = true;
  auto second = true;
  auto frame = [&] {
    r.frame([&] {
      r.ui.modal("a", {.open = &first, .title = "A"}, [&] { (void)r.ui.button("a_button", {}); });
      r.ui.modal("b", {.open = &second, .title = "B"}, [&] { (void)r.ui.button("b_button", {}); });
    });
  };
  for (auto i = 0; i < 6; ++i) {
    frame();
  }
  auto const b = hash_id("b", root_id);
  check(r.ui.active_focus_scope() == b, "modal siblings: the last declared is active");
  check(r.ui.hit_test_at({5.0F, 5.0F}) == b, "modal siblings: and on top");
  r.tap(key::escape);
  frame();
  check(first && !second, "modal siblings: Escape closes the last one");
}

void test_modal_popup_inside() {
  rig r;
  auto open = true;
  auto menu = false;
  auto picks = 0;
  auto frame = [&] {
    r.frame([&] {
      r.ui.modal("modal", {.open = &open, .title = "M"}, [&] {
        (void)r.ui.button("menu_button", {.width = px(100.0F), .height = px(24.0F)});
        r.ui.popup("menu", {.anchor = {.target = hash_id("menu_button", panel_id), .side = anchor_side::bottom},
                            .open = &menu},
                   [&] {
                     if (r.ui.button("pick", {.width = px(60.0F), .height = px(24.0F)})) {
                       ++picks;
                     }
                   });
      });
    });
  };
  for (auto i = 0; i < 6; ++i) {
    frame();
  }
  menu = true;
  for (auto i = 0; i < 6; ++i) {
    frame();
  }
  auto const menu_id = hash_id("menu", panel_id);
  check(r.ui.active_focus_scope() == menu_id, "modal popup: the popup scope is the active one");
  auto const pick = r.ui.presented_of(hash_id("pick", menu_id));
  check(pick.w > 0.0F, "modal popup: the popup is shown");
  check(r.ui.hit_test_at({pick.x + 3.0F, pick.y + 3.0F}) == hash_id("pick", menu_id), "modal popup: above the modal");
  r.move(pick.x + 3.0F, pick.y + 3.0F);
  frame();
  r.press();
  r.release();
  frame();
  check(picks == 1 && open, "modal popup: an item works and the modal stays");
  r.tap(key::escape);
  frame();
  check(!menu && open, "modal popup: Escape closes the popup first");
  for (auto i = 0; i < 6; ++i) {
    frame();
  }
  r.tap(key::escape);
  frame();
  check(!open, "modal popup: the next Escape closes the modal");
  open = true;
  menu = true;
  for (auto i = 0; i < 8; ++i) {
    frame();
  }
  r.move(5.0F, 5.0F);
  frame();
  r.press();
  r.release();
  frame();
  check(!menu && open, "modal popup: a scrim click closes the popup, not the modal");
}

std::size_t tiny_body_instances(bool cull, bool with_menu) {
  rig r;
  r.ui.theme.cull = cull;
  auto open = true;
  auto menu = with_menu;
  for (auto i = 0; i < 30; ++i) {
    r.frame([&] {
      r.ui.modal("modal", {.open = &open, .size = {177.0F, 22.0F}}, [&] {
        (void)r.ui.button("menu_button", {.width = px(90.0F), .height = px(24.0F)});
        r.ui.popup("menu", {.anchor = {.target = hash_id("menu_button", panel_id),
                                       .side = anchor_side::bottom},
                            .open = &menu},
                   [&] { (void)r.ui.button("pick", {.width = px(60.0F), .height = px(24.0F)}); });
      });
    });
  }
  return r.ui.draw_data().instances().size();
}

// The body scrolls in a region that is almost empty: a popup in it is still
// drawn (an overlay is not clipped by the node that declared it), so culling
// changes nothing.
void test_modal_popup_in_tiny_body() {
  auto const with = tiny_body_instances(true, true);
  auto const without = tiny_body_instances(false, true);
  check(with == without, "modal tiny body: culling does not drop the popup");
  check(with > tiny_body_instances(true, false), "modal tiny body: the popup is drawn");
}

void test_modal_over_page_popup() {
  rig r;
  auto open = true;
  auto menu = true;
  auto frame = [&] {
    r.frame([&] {
      (void)r.ui.button("opener", {.width = px(80.0F), .height = px(28.0F), .floating = true, .offset = {20.0F, 20.0F},
                                   .layout_motion = motion::none});
      r.ui.popup("page_menu", {.anchor = {.area = rect{200.0F, 20.0F, 1.0F, 1.0F}}, .open = &menu},
                 [&] { (void)r.ui.button("page_pick", {.width = px(80.0F), .height = px(40.0F)}); });
      r.ui.modal("modal", {.open = &open}, [&] { (void)r.ui.button("ok", {.width = px(60.0F), .height = px(24.0F)}); });
    });
  };
  open = false;
  for (auto i = 0; i < 6; ++i) {
    frame();
  }
  auto const pick = r.ui.presented_of(hash_id("page_pick", hash_id("page_menu", root_id)));
  check(pick.w > 0.0F, "modal over popup: the page popup is shown");
  auto const point = vec2{pick.x + 4.0F, pick.y + 4.0F};
  check(r.ui.hit_test_at(point) == hash_id("page_pick", hash_id("page_menu", root_id)), "modal over popup: the popup takes the pointer before");
  open = true;
  for (auto i = 0; i < 6; ++i) {
    frame();
  }
  check(r.ui.hit_test_at(point) == hash_id("modal", root_id), "modal over popup: the scrim is above a popup of the page");
}

void test_modal_panel_keeps_focus() {
  page p;
  p.open = true;
  p.run();
  p.r.tap(key::tab);
  p.frame();
  auto const focus = p.r.ui.focused_id();
  check(focus != 0U, "modal keeps focus: a widget has the focus");
  auto const panel = p.r.ui.presented_of(panel_id);
  p.click(panel.x + 3.0F, panel.bottom() - 3.0F);
  check(p.r.ui.focused_id() == focus, "modal keeps focus: a press on the panel padding does not take it");
}

void test_modal_sized_and_disabled() {
  {
    page p;
    p.size = {200.0F, 120.0F};
    p.open = true;
    p.run();
    auto const panel = p.r.ui.presented_of(panel_id);
    check(std::abs(panel.w - 200.0F) < 0.6F && std::abs(panel.h - 120.0F) < 0.6F, "modal size: the panel has the size");
    check(p.r.ui.focused_id() != 0U, "modal size: the body is declared and has the focus");
  }
  {
    page p;
    p.size = {5000.0F, 5000.0F};
    p.open = true;
    p.run();
    auto const panel = p.r.ui.presented_of(panel_id);
    check(panel.w <= window_size.x + 0.5F && panel.h <= window_size.y + 0.5F, "modal size: cut to the window");
  }
  {
    rig r;
    auto open = true;
    auto frame = [&] {
      r.frame([&] {
        r.ui.disabled(true, [&] { r.ui.modal("modal", {.open = &open}, [&] { (void)r.ui.button("ok", {}); }); });
      });
    };
    for (auto i = 0; i < 4; ++i) {
      frame();
    }
    r.tap(key::escape);
    r.move(5.0F, 5.0F);
    frame();
    r.press();
    r.release();
    frame();
    check(open, "modal disabled: a disabled modal does not close");
  }
}

std::size_t count_fill(context const& ui, color c) {
  auto const packed = pack_premultiplied(c);
  std::size_t n = 0;
  for (auto const& item : ui.draw_data().instances()) {
    if (ui.draw_data().style_of(item).fill == packed) {
      ++n;
    }
  }
  return n;
}

void test_modal_style() {
  auto const mark = color{0.9F, 0.2F, 0.4F, 1.0F};
  auto const tint = color{0.1F, 0.7F, 0.3F, 1.0F};
  rig r;
  auto open = true;
  auto frame = [&] {
    r.frame([&] {
      r.ui.style({.text_color = mark, .panel = tint}, [&] {
        r.ui.modal("modal", {.open = &open, .title = "S", .scrim = 0.5F}, [&] { r.ui.label("x"); });
      });
    });
  };
  for (auto i = 0; i < 80; ++i) {
    frame();
  }
  check(count_fill(r.ui, with_alpha_scaled(mark, 0.5F)) == 1U, "modal style: the scrim uses the text colour in force");
  check(count_fill(r.ui, with_alpha_scaled(tint, r.ui.theme.panel_opacity)) == 1U, "modal style: the panel uses the panel colour in force");
  rig plain;
  auto plain_open = true;
  for (auto i = 0; i < 80; ++i) {
    plain.frame([&] { plain.ui.modal("modal", {.open = &plain_open}, [&] { plain.ui.label("x"); }); });
  }
  check(count_fill(plain.ui, with_alpha_scaled(plain.ui.theme.text, 0.35F)) == 1U, "modal style: the default scrim is the theme text at 0.35");
}

void test_confirm() {
  rig r;
  auto open = false;
  auto result = confirm_result::pending;
  auto count = 0;
  auto frame = [&] {
    r.frame([&] {
      auto const got = r.ui.confirm("sure", &open, "Delete", "Really?");
      if (got != confirm_result::pending) {
        result = got;
        ++count;
      }
    });
  };
  auto const sure = hash_id("sure", root_id);
  auto const panel = hash_id("panel", sure);
  for (auto i = 0; i < 3; ++i) {
    frame();
  }
  check(count == 0, "confirm: nothing while closed");
  auto ask = [&] {
    open = true;
    count = 0;
    result = confirm_result::pending;
    for (auto i = 0; i < 6; ++i) {
      frame();
    }
  };
  auto press_at = [&](rect where) {
    r.move(where.x + 3.0F, where.y + 3.0F);
    frame();
    r.press();
    r.release();
    frame();
  };
  ask();
  check(open && count == 0, "confirm: open and pending");
  press_at(r.ui.presented_of(hash_id("ok", hash_id("buttons", panel))));
  check(count == 1 && result == confirm_result::ok && !open, "confirm: ok once");
  for (auto i = 0; i < 4; ++i) {
    frame();
  }
  check(count == 1, "confirm: the answer is not repeated");
  ask();
  press_at(r.ui.presented_of(hash_id("cancel", hash_id("buttons", panel))));
  check(count == 1 && result == confirm_result::cancel && !open, "confirm: cancel button");
  ask();
  r.tap(key::escape);
  frame();
  check(count == 1 && result == confirm_result::cancel && !open, "confirm: Escape is cancel");
  ask();
  press_at({2.0F, 2.0F, 1.0F, 1.0F});
  check(count == 1 && result == confirm_result::cancel && !open, "confirm: the scrim is cancel");
  ask();
  press_at(r.ui.presented_of(hash_id("close", hash_id("bar", panel))));
  check(count == 1 && result == confirm_result::cancel && !open, "confirm: the close button is cancel");
}

}  // namespace

int main() {
  test_modal_basics();
  test_modal_fade();
  test_modal_dismiss();
  test_modal_focus();
  test_modal_restore();
  test_modal_stack();
  test_modal_siblings();
  test_modal_popup_inside();
  test_modal_popup_in_tiny_body();
  test_modal_over_page_popup();
  test_modal_panel_keeps_focus();
  test_modal_sized_and_disabled();
  test_modal_style();
  test_confirm();
  if (g_failures == 0) {
    std::puts("modal tests passed");
  }
  return g_failures == 0 ? 0 : 1;
}

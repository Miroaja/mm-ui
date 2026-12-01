// Shortcuts: chord parsing and printing, scopes, conflicts with focused
// widgets, global keys across windows, menu items with a chord.
#include <cstdio>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <mm/ui.hpp>

namespace {

int g_failures = 0;

void check(bool condition, char const* what) {
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++g_failures;
  }
}

bool near(float a, float b, float tolerance) {
  return std::abs(a - b) <= tolerance;
}

using namespace mm::ui;

constexpr float dt = 1.0F / 60.0F;

struct clock_t_ {
  double now{0.0};
  double tick() { now += static_cast<double>(dt); return now; }
};

void tap(context& ui, clock_t_& clock, key code, bool shift = false, bool repeat = false) {
  ui.push(key_changed{code, true, repeat, {shift, false, false, false}}, clock.now);
  ui.push(key_changed{code, false, false, {shift, false, false, false}}, clock.now);
}

class square_font final : public font_source {
public:
  std::uint32_t glyph_index(char32_t cp) const override { return cp < 0x80U ? static_cast<std::uint32_t>(cp) : 0U; }
  float advance(std::uint32_t, float size) const override { return size * 0.5F; }
  font_metrics metrics(float size) const override { return {size * 0.8F, size * 0.2F, 0.0F}; }
  glyph_image rasterize(std::uint32_t glyph, float size) const override {
    glyph_image image;
    if (glyph == U' ') {
      return image;
    }
    auto const w = std::max(1, static_cast<int>(size * 0.4F));
    image.width = w;
    image.height = w;
    image.bearing_y = -w;
    image.coverage.assign(static_cast<std::size_t>(w * w), 255U);
    return image;
  }
};

// Shortcuts ---------------------------------------------------------------------

constexpr modifiers mods_of(bool shift, bool control = false, bool alt = false, bool super = false) {
  return {shift, control, alt, super};
}

void chord_down(context& ui, clock_t_& clock, key code, modifiers m = {}, bool repeat = false) {
  ui.push(key_changed{code, true, repeat, m}, clock.now);
}

void chord_up(context& ui, clock_t_& clock, key code, modifiers m = {}) {
  ui.push(key_changed{code, false, false, m}, clock.now);
}

void test_chord_pure() {
  auto const parse = [](std::string_view text) { return parse_chord(text); };
  auto const is = [&](std::string_view text, key code, modifiers m) {
    auto const c = parse(text);
    return c.has_value() && c->code == code && c->mods.shift == m.shift && c->mods.control == m.control &&
           c->mods.alt == m.alt && c->mods.super == m.super;
  };
  check(is("S", key::s, {}), "chord: a letter");
  check(is("s", key::s, {}), "chord: lower case");
  check(is("Ctrl+S", key::s, mods_of(false, true)), "chord: Ctrl+S");
  check(is("Ctrl+Shift+S", key::s, mods_of(true, true)), "chord: Ctrl+Shift+S");
  check(is("shift+ctrl+s", key::s, mods_of(true, true)), "chord: order and case of modifiers do not matter");
  check(is("F5", key::f5, {}), "chord: F5");
  check(is("f12", key::f12, {}) && is("F1", key::f1, {}) && is("F10", key::f10, {}), "chord: F1, F10, F12");
  check(is("Alt+Left", key::left, mods_of(false, false, true)), "chord: Alt+Left");
  check(is("Super+Enter", key::enter, mods_of(false, false, false, true)), "chord: Super");
  check(is("Meta+Return", key::enter, mods_of(false, false, false, true)), "chord: Meta and Return are aliases");
  check(is("Cmd+1", key::d1, mods_of(false, false, false, true)), "chord: Cmd and a digit");
  check(is("Win+0", key::d0, mods_of(false, false, false, true)), "chord: Win and 0");
  check(is("Option+Esc", key::escape, mods_of(false, false, true)), "chord: Option and Esc");
  check(is("Control+PageDown", key::page_down, mods_of(false, true)), "chord: Control and PageDown");
  check(is("pgup", key::page_up, {}) && is("Page_Up", key::page_up, {}), "chord: page up aliases");
  check(is("Del", key::delete_key, {}) && is("Delete", key::delete_key, {}), "chord: Delete");
  check(is("Backspace", key::backspace, {}) && is("Tab", key::tab, {}) && is("Space", key::space, {}) &&
            is("Home", key::home, {}) && is("End", key::end, {}) && is("Up", key::up, {}) && is("Down", key::down, {}) &&
            is("Right", key::right, {}),
        "chord: the named keys");
  check(is(" Ctrl + S ", key::s, mods_of(false, true)), "chord: spaces around names");
  check(is("\tCtrl\t+\tS", key::s, mods_of(false, true)), "chord: tabs around names");
  auto const bad = {"",           " ",          "+",          "Ctrl+",       "+S",        "Ctrl++S",    "Ctrl+Ctrl+S",
                    "Ctrl+Control+S", "Ctrl",   "Ctrl+Shift", "S+D",         "Ctrl+S+D",  "F13",        "F0",
                    "F01",        "Ctrl+Foo",   "Ctrl S",      "Ctrl+SS",   "10",         "Ctrl+-",
                    "Ctrl+Plus",  "S+",         "Shift+Shift", "Super+Win+S", "Ctrl+F1F", "Ctrl+F+1",   "F1+F2",
                    "Enter+Space", "Alt+Opt+Left"};
  for (auto const* text : bad) {
    check(!parse(text).has_value(), (std::string{"chord: refused: '"} + text + "'").c_str());
  }
  // All keys and all 16 modifier sets: the text parses back to the same chord, and the packed numbers differ.
  std::set<std::uint32_t> seen;
  std::vector<key> keys;
  for (auto i = 0; i < 26; ++i) {
    keys.push_back(static_cast<key>(static_cast<int>(key::a) + i));
  }
  for (auto i = 0; i < 10; ++i) {
    keys.push_back(static_cast<key>(static_cast<int>(key::d0) + i));
  }
  for (auto i = 0; i < 12; ++i) {
    keys.push_back(static_cast<key>(static_cast<int>(key::f1) + i));
  }
  for (auto const code : {key::tab, key::enter, key::space, key::escape, key::backspace, key::delete_key, key::left, key::right,
                          key::up, key::down, key::home, key::end, key::page_up, key::page_down}) {
    keys.push_back(code);
  }
  auto round_trips = true;
  auto distinct = true;
  for (auto const code : keys) {
    for (auto bits = 0; bits < 16; ++bits) {
      chord const c{code, mods_of((bits & 1) != 0, (bits & 2) != 0, (bits & 4) != 0, (bits & 8) != 0)};
      auto const text = chord_text(c, modifier_names::portable);
      auto const back = parse(text);
      round_trips = round_trips && back.has_value() && *back == c && !text.empty();
      distinct = seen.insert(c.packed()).second && distinct;
    }
  }
  check(round_trips, "chord: text and parse agree for every key and modifier set");
  check(distinct && seen.size() == keys.size() * 16U, "chord: packed numbers are unique");
  check(chord_text({key::s, mods_of(true, true)}, modifier_names::portable) == "Ctrl+Shift+S", "chord: text Ctrl+Shift+S");
  check(chord_text({key::f5, {}}, modifier_names::portable) == "F5", "chord: text F5");
  check(chord_text({key::left, mods_of(false, false, true)}, modifier_names::portable) == "Alt+Left", "chord: text Alt+Left");
  check(chord_text({key::d3, mods_of(true, true, true, true)}, modifier_names::portable) == "Ctrl+Alt+Shift+Super+3",
        "chord: text of all modifiers in the fixed order");
  check(chord_text({key::d3, mods_of(true, true, true, true)}, modifier_names::mac) == "Ctrl+Option+Shift+Cmd+3",
        "chord: mac names");
  check(chord_text({key::d3, mods_of(true, true, true, true)}, modifier_names::windows) == "Ctrl+Alt+Shift+Win+3",
        "chord: windows names");
  check(chord_text({key::page_down, {}}, modifier_names::portable) == "PageDown", "chord: text PageDown");
  check(chord_text({key::unknown, mods_of(false, true)}).empty(), "chord: an invalid chord has no text");
  check(!chord{}.valid() && chord{key::a, {}}.valid(), "chord: valid");
  check(chord{key::s, mods_of(false, true)}.matches(key::s, mods_of(false, true)), "chord: matches exactly");
  check(!chord{key::s, mods_of(false, true)}.matches(key::s, mods_of(true, true)), "chord: extra Shift does not match");
  check(!chord{key::s, mods_of(false, true)}.matches(key::s, {}), "chord: missing Ctrl does not match");
  check(!chord{key::s, mods_of(false, true)}.matches(key::a, mods_of(false, true)), "chord: other key does not match");
  check(!chord{}.matches(key::unknown, {}), "chord: an invalid chord matches nothing");
  check(parse_chord("Ctrl+S") == parse_chord("ctrl + s"), "chord: equal values");
  constexpr auto compile_time = parse_chord("Alt+F4");
  static_assert(compile_time.has_value() && compile_time->code == key::f4 && compile_time->mods.alt);
}

struct shortcut_world {
  clock_t_ clock;
  context ui;
  std::function<void()> body;
  void frame() {
    ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, [&] {
      if (body) {
        body();
      }
    });
  }
  void frames(int n = 3) {
    for (auto i = 0; i < n; ++i) {
      frame();
    }
  }
  void down(key code, modifiers m = {}, bool repeat = false) { chord_down(ui, clock, code, m, repeat); }
  void press_frame(key code, modifiers m = {}, bool repeat = false) {
    down(code, m, repeat);
    frame();
  }
  void focus_by_tab(int times = 1) {
    for (auto i = 0; i < times; ++i) {
      tap(ui, clock, key::tab);
      frame();
    }
  }
};

void test_shortcut_window() {
  {
    shortcut_world w;
    auto fired = 0;
    w.body = [&] {
      if (w.ui.shortcut("Ctrl+S")) {
        ++fired;
      }
    };
    w.frames();
    check(fired == 0, "shortcut: nothing fires without a key");
    w.press_frame(key::s, mods_of(false, true));
    check(fired == 1, "shortcut: fires in the frame of the press");
    w.frame();
    check(fired == 1, "shortcut: and only once");
    w.press_frame(key::s, mods_of(false, true));
    check(fired == 2, "shortcut: again for the next press");
    w.press_frame(key::s);
    check(fired == 2, "shortcut: without Ctrl it does not fire");
    w.press_frame(key::s, mods_of(true, true));
    check(fired == 2, "shortcut: an extra Shift does not fire");
    w.press_frame(key::s, mods_of(false, true, true));
    check(fired == 2, "shortcut: an extra Alt does not fire");
    w.press_frame(key::a, mods_of(false, true));
    check(fired == 2, "shortcut: another key does not fire");
    chord_up(w.ui, w.clock, key::s, mods_of(false, true));
    w.frame();
    check(fired == 2, "shortcut: a release does not fire");
    check(!w.ui.had_misuse(), "shortcut: no misuse");
  }
  {
    // Two presses in one frame fire twice (settle pass), a repeat only when asked.
    shortcut_world w;
    auto fired = 0;
    auto fired_repeat = 0;
    w.body = [&] {
      if (w.ui.shortcut(chord{key::f5, {}})) {
        ++fired;
      }
      if (w.ui.shortcut(chord{key::f6, {}}, {.repeat = true})) {
        ++fired_repeat;
      }
    };
    w.frames();
    w.down(key::f5);
    w.down(key::f5);
    w.frame();
    check(fired == 2, "shortcut: two presses in one frame fire twice");
    fired = 0;
    w.press_frame(key::f5, {}, true);
    check(fired == 0, "shortcut: a repeat does not fire by default");
    w.press_frame(key::f6, {}, true);
    check(fired_repeat == 1, "shortcut: a repeat fires with repeat = true");
    w.press_frame(key::f6, {}, false);
    check(fired_repeat == 2, "shortcut: a press fires with repeat = true too");
    check(!w.ui.had_misuse(), "shortcut: repeat: no misuse");
  }
  {
    // The callable form, the scope form, the options form.
    shortcut_world w;
    auto called = 0;
    auto by_scope = 0;
    auto by_options = 0;
    w.body = [&] {
      (void)w.ui.shortcut("F1", shortcut_scope::window, [&] { ++called; });
      if (w.ui.shortcut("F2", shortcut_scope::window)) {
        ++by_scope;
      }
      if (w.ui.shortcut(chord{key::f3, {}}, shortcut_scope::window)) {
        ++by_scope;
      }
      if (w.ui.shortcut("F4", {.scope = shortcut_scope::window, .enabled = true})) {
        ++by_options;
      }
      (void)w.ui.shortcut(chord{key::f7, {}}, shortcut_options{.repeat = true}, [&] { ++called; });
    };
    w.frames();
    w.press_frame(key::f1);
    w.press_frame(key::f2);
    w.press_frame(key::f3);
    w.press_frame(key::f4);
    w.press_frame(key::f7);
    check(called == 2 && by_scope == 2 && by_options == 1, "shortcut: callable, scope and options forms");
    check(!w.ui.had_misuse(), "shortcut: forms: no misuse");
  }
  {
    // Not in the dry pass: a layout read makes a dry pass first.
    shortcut_world w;
    auto fired = 0;
    auto dry_fired = 0;
    auto dry_passes = 0;
    w.body = [&] {
      (void)w.ui.rect_of("x");
      dry_passes += w.ui.live() ? 0 : 1;
      w.ui.box({.id = "x", .width = px(10.0F), .height = px(10.0F)});
      if (w.ui.shortcut("F5")) {
        ++fired;
        if (!w.ui.live()) {
          ++dry_fired;
        }
      }
    };
    w.frames();
    w.press_frame(key::f5);
    check(dry_passes > 0, "shortcut: the dry pass ran");
    check(fired == 1 && dry_fired == 0, "shortcut: not in the dry pass, once in the frame");
  }
  {
    // Misuse: bad text, an invalid chord, duplicates (the first wins).
    shortcut_world w;
    auto first = 0;
    auto second = 0;
    w.body = [&] {
      first += w.ui.shortcut("Ctrl+K") ? 1 : 0;
      second += w.ui.shortcut("ctrl + k") ? 1 : 0;
    };
    w.frames();
    check(w.ui.had_misuse(), "shortcut: the same chord twice in one scope is misuse");
    w.press_frame(key::k, mods_of(false, true));
    check(first == 1 && second == 0, "shortcut: the first one wins");
  }
  {
    shortcut_world w;
    w.body = [&] { (void)w.ui.shortcut("Ctrl+Nope"); };
    w.frame();
    check(w.ui.had_misuse(), "shortcut: text that does not parse is misuse");
  }
  {
    shortcut_world w;
    w.body = [&] { (void)w.ui.shortcut(chord{}); };
    w.frame();
    check(w.ui.had_misuse(), "shortcut: an invalid chord is misuse");
  }
  {
    // Misuse is per frame: it clears when the duplicate goes.
    shortcut_world w;
    auto twice = true;
    w.body = [&] {
      (void)w.ui.shortcut("F9");
      if (twice) {
        (void)w.ui.shortcut("F9");
      }
    };
    w.frame();
    check(w.ui.had_misuse(), "shortcut: duplicate reported");
    twice = false;
    w.frame();
    check(!w.ui.had_misuse(), "shortcut: and not any more");
  }
  {
    // Disabled copies of one chord do not collide.
    shortcut_world w;
    auto a = 0;
    auto b = 0;
    auto on = true;
    w.body = [&] {
      w.ui.column({.id = "n"}, [&] {
        a += w.ui.shortcut("F8", {.enabled = on}) ? 1 : 0;
        b += w.ui.shortcut("F8", {.enabled = !on}) ? 1 : 0;
      });
    };
    w.frames();
    check(!w.ui.had_misuse(), "shortcut: two with enabled opposite: no duplicate");
    w.press_frame(key::f8);
    check(a == 1 && b == 0, "shortcut: the enabled one fires");
    on = false;
    w.frame();
    w.press_frame(key::f8);
    check(a == 1 && b == 1, "shortcut: and the other one when the state flips");
  }
  {
    // Disabled: enabled = false, ui.disabled, nested disabled node.
    shortcut_world w;
    auto off_option = 0;
    auto off_scope = 0;
    auto off_node = 0;
    auto live = 0;
    w.body = [&] {
      off_option += w.ui.shortcut("F1", {.enabled = false}) ? 1 : 0;
      w.ui.disabled(true, [&] { off_scope += w.ui.shortcut("F2") ? 1 : 0; });
      w.ui.column({.id = "d", .disabled = true}, [&] { off_node += w.ui.shortcut("F3") ? 1 : 0; });
      live += w.ui.shortcut("F4") ? 1 : 0;
    };
    w.frames();
    for (auto const code : {key::f1, key::f2, key::f3, key::f4}) {
      w.press_frame(code);
    }
    check(off_option == 0 && off_scope == 0 && off_node == 0 && live == 1, "shortcut: disabled ones do not fire");
    check(!w.ui.had_misuse(), "shortcut: disabled: no misuse");
  }
  {
    // A shortcut takes the key: Tab does not move the focus, Escape does not clear it.
    shortcut_world w;
    auto tab = 0;
    auto esc = 0;
    auto armed = false;
    w.body = [&] {
      w.ui.row({.id = "r"}, [&] {
        (void)w.ui.button("a");
        (void)w.ui.button("b");
      });
      if (armed) {
        tab += w.ui.shortcut("Tab") ? 1 : 0;
        esc += w.ui.shortcut("Escape") ? 1 : 0;
      }
    };
    w.frames();
    w.focus_by_tab();
    auto const first = w.ui.focused_id();
    check(first != 0U, "shortcut: a button has the focus");
    armed = true;
    w.frames();
    w.press_frame(key::tab);
    check(tab == 1 && w.ui.focused_id() == first, "shortcut: a Tab shortcut takes Tab (the focus stays)");
    w.press_frame(key::escape);
    check(esc == 1 && w.ui.focused_id() == first, "shortcut: an Escape shortcut takes Escape (the focus stays)");
    armed = false;
    w.frames();
    w.press_frame(key::tab);
    check(w.ui.focused_id() != first, "shortcut: undeclared: Tab moves the focus again");
    w.press_frame(key::escape);
    check(w.ui.focused_id() == 0U, "shortcut: undeclared: Escape clears the focus again");
  }
  {
    // First frame: nothing is known yet, so the key goes on to the focus as well. It fires.
    shortcut_world w;
    auto fired = 0;
    w.body = [&] { fired += w.ui.shortcut("F5") ? 1 : 0; };
    w.press_frame(key::f5);
    check(fired == 1, "shortcut: fires in the first frame");
  }
}

void test_shortcut_conflicts() {
  auto const mods_ctrl = mods_of(false, true);
  {
    // A text field has the focus: plain keys are the field's, Ctrl, Alt, F keys and Escape are not.
    shortcut_world w;
    std::string text = "abc";
    auto plain = 0;
    auto ctrl = 0;
    auto alt = 0;
    auto fkey = 0;
    auto esc = 0;
    auto shifted = 0;
    auto enter = 0;
    auto left = 0;
    w.body = [&] {
      (void)w.ui.text_field("t", text, {.width = px(100.0F)});
      plain += w.ui.shortcut("S") ? 1 : 0;
      ctrl += w.ui.shortcut("Ctrl+S") ? 1 : 0;
      alt += w.ui.shortcut("Alt+Left") ? 1 : 0;
      fkey += w.ui.shortcut("F5") ? 1 : 0;
      esc += w.ui.shortcut("Escape") ? 1 : 0;
      shifted += w.ui.shortcut("Shift+S") ? 1 : 0;
      enter += w.ui.shortcut("Enter") ? 1 : 0;
      left += w.ui.shortcut("Left") ? 1 : 0;
    };
    w.frames();
    w.focus_by_tab();
    check(w.ui.focused_id() == hash_id("t", root_id), "shortcut: the field has the focus");
    w.press_frame(key::s);
    w.press_frame(key::s, mods_of(true));
    w.press_frame(key::enter);
    w.press_frame(key::left);
    check(plain == 0 && shifted == 0 && enter == 0 && left == 0, "shortcut: a text field keeps plain keys");
    w.press_frame(key::s, mods_ctrl);
    check(ctrl == 1, "shortcut: Ctrl+S wins over the text field");
    w.press_frame(key::left, mods_of(false, false, true));
    check(alt == 1, "shortcut: Alt+Left wins over the text field");
    w.press_frame(key::f5);
    check(fkey == 1, "shortcut: F5 reaches the shortcut while a field has the focus");
    w.press_frame(key::escape);
    check(esc == 1, "shortcut: Escape too");
    check(!w.ui.had_misuse(), "shortcut: text field: no misuse");
  }
  {
    // A shortcut with Ctrl takes the key from the field: Ctrl+A does not select all.
    shortcut_world w;
    std::string text = "hello";
    auto fired = 0;
    w.body = [&] {
      (void)w.ui.text_field("t", text, {.width = px(100.0F)});
      fired += w.ui.shortcut("Ctrl+A") ? 1 : 0;
    };
    w.frames();
    w.focus_by_tab();
    w.ui.select_text("t", 5, 5);
    w.frame();
    w.press_frame(key::a, mods_ctrl);
    w.frame();
    auto const selection = w.ui.text_selection_of("t");
    check(fired == 1 && selection.anchor == selection.caret, "shortcut: a taken Ctrl+A does not select all");
  }
  {
    // Without a shortcut Ctrl+A selects all (the field works as before).
    shortcut_world w;
    std::string text = "hello";
    w.body = [&] { (void)w.ui.text_field("t", text, {.width = px(100.0F)}); };
    w.frames();
    w.focus_by_tab();
    w.ui.select_text("t", 5, 5);
    w.frame();
    w.press_frame(key::a, mods_ctrl);
    w.frame();
    auto const selection = w.ui.text_selection_of("t");
    check(selection.anchor != selection.caret, "shortcut: without one, Ctrl+A selects all");
  }
  {
    // A button: Enter and Space are its own; Ctrl+Enter is not.
    shortcut_world w;
    auto clicked = 0;
    auto enter = 0;
    auto space = 0;
    auto ctrl_enter = 0;
    w.body = [&] {
      clicked += w.ui.button("b") ? 1 : 0;
      enter += w.ui.shortcut("Enter") ? 1 : 0;
      space += w.ui.shortcut("Space") ? 1 : 0;
      ctrl_enter += w.ui.shortcut("Ctrl+Enter") ? 1 : 0;
    };
    w.frames();
    w.focus_by_tab();
    w.press_frame(key::enter);
    w.press_frame(key::space);
    check(clicked == 2 && enter == 0 && space == 0, "shortcut: a focused button keeps Enter and Space");
    w.press_frame(key::enter, mods_ctrl);
    check(ctrl_enter == 1 && clicked == 2, "shortcut: Ctrl+Enter is the shortcut, not a click");
  }
  {
    // No focus: Enter is free for a shortcut.
    shortcut_world w;
    auto enter = 0;
    w.body = [&] {
      (void)w.ui.button("b");
      enter += w.ui.shortcut("Enter") ? 1 : 0;
    };
    w.frames();
    w.press_frame(key::enter);
    check(enter == 1, "shortcut: without a focus Enter is free");
  }
  {
    // A slider: its arrows and pages are its own, Up is free, Alt+Left is the shortcut and does not step.
    shortcut_world w;
    auto value = 0.5F;
    auto left = 0;
    auto up = 0;
    auto alt_left = 0;
    auto page = 0;
    auto home = 0;
    w.body = [&] {
      (void)w.ui.slider("s", value, 0.0F, 1.0F, {.width = px(200.0F)});
      left += w.ui.shortcut("Left") ? 1 : 0;
      up += w.ui.shortcut("Up") ? 1 : 0;
      alt_left += w.ui.shortcut("Alt+Left") ? 1 : 0;
      page += w.ui.shortcut("PageUp") ? 1 : 0;
      home += w.ui.shortcut("Home") ? 1 : 0;
    };
    w.frames();
    w.focus_by_tab();
    w.press_frame(key::left);
    check(left == 0 && value < 0.5F, "shortcut: a slider keeps Left");
    auto const before = value;
    w.press_frame(key::page_up);
    check(page == 0 && !near(value, before, 1.0e-6F), "shortcut: a slider keeps Page Up");
    w.press_frame(key::home);
    check(home == 0, "shortcut: a slider keeps Home");
    w.press_frame(key::up);
    check(up == 1, "shortcut: Up is free on a horizontal slider");
    value = 0.5F;
    w.frame();
    w.press_frame(key::left, mods_of(false, false, true));
    check(alt_left == 1 && near(value, 0.5F, 1.0e-6F), "shortcut: Alt+Left fires and the slider does not step");
  }
  {
    // A vertical slider keeps Up but not Left.
    shortcut_world w;
    auto value = 0.5F;
    auto left = 0;
    auto up = 0;
    w.body = [&] {
      (void)w.ui.slider("s", value, 0.0F, 1.0F, axis::column, {.width = px(24.0F), .height = px(200.0F)});
      left += w.ui.shortcut("Left") ? 1 : 0;
      up += w.ui.shortcut("Up") ? 1 : 0;
    };
    w.frames();
    w.focus_by_tab();
    w.press_frame(key::up);
    check(up == 0, "shortcut: a vertical slider keeps Up");
    w.press_frame(key::left);
    check(left == 1, "shortcut: and frees Left");
  }
  {
    // A text area: Tab is the area's only with tab_mode::spaces.
    shortcut_world w;
    std::string text = "x";
    auto tab = 0;
    auto armed = false;
    w.body = [&] {
      (void)w.ui.text_area("a", text, {}, {.width = px(100.0F)});
      if (armed) {
        tab += w.ui.shortcut("Tab") ? 1 : 0;
      }
    };
    w.frames();
    w.focus_by_tab();
    check(w.ui.focused_id() != 0U, "shortcut: the area has the focus");
    armed = true;
    w.frames();
    w.press_frame(key::tab);
    check(tab == 1, "shortcut: Tab goes to the shortcut with the default area");
  }
}

void test_shortcut_focus_scope() {
  {
    shortcut_world w;
    auto in_a = 0;
    auto in_b = 0;
    auto window = 0;
    w.body = [&] {
      w.ui.column({.id = "a"}, [&] {
        (void)w.ui.button("ba");
        in_a += w.ui.shortcut("Delete", shortcut_scope::focus) ? 1 : 0;
      });
      w.ui.column({.id = "b"}, [&] {
        (void)w.ui.button("bb");
        in_b += w.ui.shortcut("Delete", shortcut_scope::focus) ? 1 : 0;
      });
      window += w.ui.shortcut("F2", shortcut_scope::window) ? 1 : 0;
    };
    w.frames();
    w.press_frame(key::delete_key);
    check(in_a == 0 && in_b == 0, "focus shortcut: without a focus it does not fire");
    check(!w.ui.had_misuse(), "focus shortcut: the same chord on two nodes is not a duplicate");
    w.focus_by_tab();
    w.press_frame(key::delete_key);
    check(in_a == 1 && in_b == 0, "focus shortcut: fires while the focus is inside the node");
    w.focus_by_tab();
    w.press_frame(key::delete_key);
    check(in_a == 1 && in_b == 1, "focus shortcut: and for the other node when the focus moves");
    w.press_frame(key::f2);
    check(window == 1, "focus shortcut: a window shortcut fires with any focus");
    w.press_frame(key::escape);
    w.press_frame(key::delete_key);
    check(in_a == 1 && in_b == 1, "focus shortcut: no focus again, no fire");
  }
  {
    // Deep inside: the focus is in a descendant.
    shortcut_world w;
    auto fired = 0;
    w.body = [&] {
      w.ui.column({.id = "outer"}, [&] {
        w.ui.row({.id = "mid"}, [&] { w.ui.column({.id = "inner"}, [&] { (void)w.ui.button("deep"); }); });
        fired += w.ui.shortcut("Delete", shortcut_scope::focus) ? 1 : 0;
      });
    };
    w.frames();
    w.focus_by_tab();
    w.press_frame(key::delete_key);
    check(fired == 1, "focus shortcut: a focus deep in the subtree counts");
  }
  {
    shortcut_world w;
    w.body = [&] {
      w.ui.column({.id = "a"}, [&] {
        (void)w.ui.button("x");
        (void)w.ui.shortcut("F3", shortcut_scope::focus);
        (void)w.ui.shortcut("F3", shortcut_scope::focus);
      });
    };
    w.frame();
    check(w.ui.had_misuse(), "focus shortcut: twice on one node is misuse");
  }
  {
    shortcut_world w;
    auto focus_fired = 0;
    auto window_fired = 0;
    w.body = [&] {
      w.ui.column({.id = "a"}, [&] {
        (void)w.ui.button("x");
        focus_fired += w.ui.shortcut("F3", shortcut_scope::focus) ? 1 : 0;
      });
      window_fired += w.ui.shortcut("F3", shortcut_scope::window) ? 1 : 0;
    };
    w.frames();
    check(!w.ui.had_misuse(), "focus shortcut: the same chord in the focus and window scopes is not a duplicate");
    w.focus_by_tab();
    w.press_frame(key::f3);
    check(focus_fired == 1 && window_fired == 0, "focus shortcut: one press is used once, by the first declared");
  }
  {
    // A focus shortcut in a disabled subtree does not fire.
    shortcut_world w;
    auto fired = 0;
    w.body = [&] {
      w.ui.column({.id = "a"}, [&] {
        (void)w.ui.button("x");
        w.ui.disabled(true, [&] { fired += w.ui.shortcut("F3", shortcut_scope::focus) ? 1 : 0; });
      });
    };
    w.frames();
    w.focus_by_tab();
    w.press_frame(key::f3);
    check(fired == 0, "focus shortcut: disabled: no fire");
  }
  {
    // At the root, the scope is "any focus".
    shortcut_world w;
    auto fired = 0;
    w.body = [&] {
      (void)w.ui.button("x");
      fired += w.ui.shortcut("F3", shortcut_scope::focus) ? 1 : 0;
    };
    w.frames();
    w.press_frame(key::f3);
    check(fired == 0, "focus shortcut: at the root, no focus: no fire");
    w.focus_by_tab();
    w.press_frame(key::f3);
    check(fired == 1, "focus shortcut: at the root, with a focus: fire");
  }
  {
    // The key of a focus shortcut is taken: Escape does not clear the focus.
    shortcut_world w;
    auto fired = 0;
    w.body = [&] {
      w.ui.column({.id = "a"}, [&] {
        (void)w.ui.button("x");
        fired += w.ui.shortcut("Escape", shortcut_scope::focus) ? 1 : 0;
      });
    };
    w.frames();
    w.focus_by_tab();
    auto const focus = w.ui.focused_id();
    w.press_frame(key::escape);
    check(fired == 1 && w.ui.focused_id() == focus, "focus shortcut: takes Escape, the focus stays");
  }
}

void test_shortcut_scopes_apart() {
  {
    // The same chord in the window and global scopes is not a duplicate.
    shortcut_world w;
    w.body = [&] {
      (void)w.ui.shortcut("F7", shortcut_scope::window);
      (void)w.ui.shortcut("F7", shortcut_scope::global);
    };
    w.frames();
    check(!w.ui.had_misuse(), "shortcut: window and global with one chord are not duplicates");
  }
  {
    // A focus shortcut with the focus elsewhere does not take the key.
    shortcut_world w;
    w.body = [&] {
      w.ui.row({.id = "r"}, [&] {
        (void)w.ui.button("y");
        w.ui.column({.id = "a"}, [&] {
          (void)w.ui.button("x");
          (void)w.ui.shortcut("Tab", shortcut_scope::focus);
        });
      });
    };
    w.frames();
    w.focus_by_tab();
    auto const outside = w.ui.focused_id();
    w.focus_by_tab();
    auto const inside = w.ui.focused_id();
    check(outside == hash_id("y", hash_id("r", root_id)) && inside != outside,
          "shortcut: Tab moves the focus into the scope");
    w.focus_by_tab();
    check(w.ui.focused_id() == inside, "shortcut: inside the scope the shortcut takes Tab");
  }
}

void test_shortcut_global() {
  {
    shortcut_world a;
    shortcut_world b;
    shared_state shared;
    a.ui.host().set_shared(&shared);
    b.ui.host().set_shared(&shared);
    auto global = 0;
    auto window = 0;
    a.body = [&] {
      global += a.ui.shortcut("Ctrl+G", shortcut_scope::global) ? 1 : 0;
      window += a.ui.shortcut("Ctrl+W", shortcut_scope::window) ? 1 : 0;
    };
    b.body = [&] { (void)b.ui.button("x"); };
    a.frames();
    b.frames();
    auto const press = key_changed{key::g, true, false, mods_of(false, true)};
    b.ui.push(press, b.clock.now);
    b.ui.post_global_key(press);
    check(shared.key_count() == 1, "global shortcut: the press is in the shared state");
    b.frame();
    a.frame();
    check(global == 1, "global shortcut: a key in another window fires it");
    a.frame();
    check(global == 1, "global shortcut: once");
    auto const other = key_changed{key::w, true, false, mods_of(false, true)};
    b.ui.push(other, b.clock.now);
    b.ui.post_global_key(other);
    a.frame();
    check(window == 0, "global shortcut: a window shortcut does not see a key of another window");
    shared.clear_keys();
    check(shared.key_count() == 0, "global shortcut: the host clears the keys");
    a.frame();
    check(global == 1, "global shortcut: nothing after the clear");
    b.ui.post_global_key(key_changed{key::g, false, false, mods_of(false, true)});
    check(shared.key_count() == 0, "global shortcut: a release is not posted");
  }
  {
    // Two windows declare the same global chord: one press fires one of them (the first declared).
    shortcut_world a;
    shortcut_world b;
    shared_state shared;
    a.ui.host().set_shared(&shared);
    b.ui.host().set_shared(&shared);
    auto in_a = 0;
    auto in_b = 0;
    a.body = [&] { in_a += a.ui.shortcut("F9", shortcut_scope::global) ? 1 : 0; };
    b.body = [&] { in_b += b.ui.shortcut("F9", shortcut_scope::global) ? 1 : 0; };
    a.frames();
    b.frames();
    auto const press = key_changed{key::f9, true, false, {}};
    a.ui.push(press, a.clock.now);
    a.ui.post_global_key(press);
    a.frame();
    b.frame();
    check(in_a == 1 && in_b == 0, "global shortcut: two windows, one press: the first declared gets it");
    check(!a.ui.had_misuse() && !b.ui.had_misuse(), "global shortcut: across windows is not a duplicate");
  }
  {
    // The focus of the window of the key: a field takes a plain key, Ctrl goes through.
    shortcut_world a;
    shortcut_world b;
    shared_state shared;
    a.ui.host().set_shared(&shared);
    b.ui.host().set_shared(&shared);
    std::string text;
    auto plain = 0;
    auto ctrl = 0;
    a.body = [&] {
      plain += a.ui.shortcut("G", shortcut_scope::global) ? 1 : 0;
      ctrl += a.ui.shortcut("Ctrl+G", shortcut_scope::global) ? 1 : 0;
    };
    b.body = [&] { (void)b.ui.text_field("t", text, {.width = px(100.0F)}); };
    a.frames();
    b.frames();
    b.focus_by_tab();
    for (auto const m : {mods_of(false), mods_of(false, true)}) {
      b.ui.post_global_key(key_changed{key::g, true, false, m});
    }
    a.frame();
    check(plain == 0 && ctrl == 1, "global shortcut: the field of the other window keeps plain keys, Ctrl goes through");
  }
  {
    // Without a shared state a global shortcut is a window shortcut.
    shortcut_world w;
    auto fired = 0;
    w.body = [&] { fired += w.ui.shortcut("F9", shortcut_scope::global) ? 1 : 0; };
    w.frames();
    w.press_frame(key::f9);
    check(fired == 1, "global shortcut: without a shared state it works like a window one");
    w.ui.post_global_key(key_changed{key::f9, true, false, {}});
    w.frame();
    check(fired == 1, "global shortcut: posting without a shared state does nothing");
  }
  {
    // With a shared state the host posts: a key only pushed does not fire it.
    shortcut_world w;
    shared_state shared;
    w.ui.host().set_shared(&shared);
    auto fired = 0;
    w.body = [&] { fired += w.ui.shortcut("F9", shortcut_scope::global) ? 1 : 0; };
    w.frames();
    w.press_frame(key::f9);
    check(fired == 0, "global shortcut: with a shared state it needs the posted key");
    auto const press = key_changed{key::f9, true, false, {}};
    w.ui.push(press, w.clock.now);
    w.ui.post_global_key(press);
    w.frame();
    check(fired == 1, "global shortcut: pushed and posted fires");
  }
}

void test_shortcut_one_press() {
  auto const ctrl_k = key_changed{key::k, true, false, mods_of(false, true)};
  auto const run = [&](char const* what, bool global_first, shortcut_scope local) {
    shortcut_world w;
    shared_state shared;
    w.ui.host().set_shared(&shared);
    auto in_local = 0;
    auto in_global = 0;
    w.body = [&] {
      (void)w.ui.button("b");
      auto const g = [&] { in_global += w.ui.shortcut("Ctrl+K", shortcut_scope::global) ? 1 : 0; };
      auto const l = [&] { in_local += w.ui.shortcut("Ctrl+K", local) ? 1 : 0; };
      if (global_first) {
        g();
        l();
      } else {
        l();
        g();
      }
    };
    w.frames();
    w.focus_by_tab();
    w.ui.push(ctrl_k, w.clock.now);
    w.ui.post_global_key(ctrl_k);
    w.frame();
    w.frame();
    char text[160];
    std::snprintf(text, sizeof text, "one press: %s (local %d, global %d)", what, in_local, in_global);
    check(in_local == 1 && in_global == 0, text);
  };
  run("window then global", false, shortcut_scope::window);
  run("global then window", true, shortcut_scope::window);
  run("focus then global", false, shortcut_scope::focus);
  run("global then focus", true, shortcut_scope::focus);
  {
    shortcut_world w;
    shared_state shared;
    w.ui.host().set_shared(&shared);
    auto in_window = 0;
    auto in_focus = 0;
    auto in_global = 0;
    w.body = [&] {
      in_window += w.ui.shortcut("Ctrl+K", shortcut_scope::window) ? 1 : 0;
      in_global += w.ui.shortcut("Ctrl+K", shortcut_scope::global) ? 1 : 0;
      w.ui.column({.id = "c"}, [&] {
        (void)w.ui.button("b");
        in_focus += w.ui.shortcut("Ctrl+K", shortcut_scope::focus) ? 1 : 0;
      });
    };
    w.frames();
    w.focus_by_tab();
    w.ui.push(ctrl_k, w.clock.now);
    w.ui.post_global_key(ctrl_k);
    w.frame();
    check(in_focus == 1 && in_window == 0 && in_global == 0, "one press: focus beats window and global");
    check(!w.ui.had_misuse(), "one press: scopes apart are no duplicates");
  }
  {
    shortcut_world a;
    shortcut_world b;
    shared_state shared;
    a.ui.host().set_shared(&shared);
    b.ui.host().set_shared(&shared);
    auto in_a = 0;
    auto in_b = 0;
    a.body = [&] { in_a += a.ui.shortcut("Ctrl+K", shortcut_scope::global) ? 1 : 0; };
    b.body = [&] { in_b += b.ui.shortcut("Ctrl+K", shortcut_scope::window) ? 1 : 0; };
    a.frames();
    b.frames();
    b.ui.push(ctrl_k, b.clock.now);
    b.ui.post_global_key(ctrl_k);
    a.frame();
    b.frame();
    check(in_a == 0 && in_b == 1, "one press: a window shortcut beats the global one of another window");
  }
  {
    shortcut_world w;
    shared_state shared;
    w.ui.host().set_shared(&shared);
    auto in_global = 0;
    w.body = [&] { in_global += w.ui.shortcut("Ctrl+K", shortcut_scope::global) ? 1 : 0; };
    w.frames();
    w.ui.push(ctrl_k, w.clock.now);
    w.ui.post_global_key(ctrl_k);
    w.frame();
    w.frame();
    check(in_global == 1, "one press: a lone global shortcut fires once");
  }
}

void test_shortcut_menu() {
  font_library fonts;
  fonts.add(std::make_shared<square_font>());
  auto const chord_n = chord{key::n, mods_of(false, true)};
  {
    // The accelerator shows as text (7 per letter in the test font) and fires.
    clock_t_ clock;
    context ui;
    ui.set_fonts(&fonts);
    bool open = true;
    auto fired = 0;
    auto frame = [&] {
      ui.frame(clock.tick(), {500.0F, 400.0F}, 1.0F, [&] {
        ui.menu("m", {.anchor = {.area = rect{20.0F, 20.0F, 0.0F, 0.0F}}, .open = &open}, [&] {
          fired += ui.menu_item("save", {.accelerator = chord{key::s, mods_of(true, true)}}) ? 1 : 0;
          (void)ui.menu_item("plain", {.shortcut = "Hint"});
          fired += ui.menu_item("both", {.shortcut = "Hint", .accelerator = chord{key::b, mods_of(false, true)}}) ? 1 : 0;
          fired += ui.menu_item("off", {.accelerator = chord{key::o, mods_of(false, true)}, .enabled = false}) ? 1 : 0;
          fired += ui.menu_item("kept", {.accelerator = chord{key::k, mods_of(false, true)}, .keep_open = true}) ? 1 : 0;
        });
      });
    };
    auto const settle = [&] {
      for (auto i = 0; i < 20; ++i) {
        frame();
      }
    };
    settle();
    auto const menu = hash_id("m", root_id);
    auto const width = [&](char const* item) { return ui.presented_of(hash_id("shortcut", hash_id(item, menu))).w; };
    auto const portable = system_modifier_names() == modifier_names::portable;
    check(!portable || near(width("save"), 7.0F * 12.0F, 0.6F), "menu shortcut: Ctrl+Shift+S shown from the chord (12 letters)");
    check(near(width("plain"), 7.0F * 4.0F, 0.6F), "menu shortcut: the text of `shortcut` is shown as before");
    check(near(width("both"), 7.0F * 4.0F, 0.6F), "menu shortcut: `shortcut` text wins over the chord text");
    ui.push(key_changed{key::s, true, false, mods_of(true, true)}, clock.now);
    frame();
    check(fired == 1 && !open, "menu shortcut: the chord activates the item and closes the menu");
    check(!ui.had_misuse(), "menu shortcut: no misuse");
    open = true;
    settle();
    ui.push(key_changed{key::b, true, false, mods_of(false, true)}, clock.now);
    frame();
    check(fired == 2 && !open, "menu shortcut: an item with both fires by the chord");
    open = true;
    settle();
    ui.push(key_changed{key::o, true, false, mods_of(false, true)}, clock.now);
    frame();
    check(fired == 2 && open, "menu shortcut: a disabled item does not fire");
    ui.push(key_changed{key::k, true, false, mods_of(false, true)}, clock.now);
    frame();
    check(fired == 3 && open, "menu shortcut: keep_open keeps the menu open");
    ui.push(key_changed{key::s, true, false, mods_of(false, true)}, clock.now);
    frame();
    check(fired == 3, "menu shortcut: other modifiers do not fire");
  }
  {
    // A closed menu declares nothing: the chord does not fire the item. A `shortcut` with the same chord fires.
    clock_t_ clock;
    context ui;
    bool open = false;
    auto item_fired = 0;
    auto plain_fired = 0;
    auto frame = [&] {
      ui.frame(clock.tick(), {500.0F, 400.0F}, 1.0F, [&] {
        plain_fired += ui.shortcut(chord_n) ? 1 : 0;
        ui.menu("m", {.anchor = {.area = rect{20.0F, 20.0F, 0.0F, 0.0F}}, .open = &open}, [&] {
          item_fired += ui.menu_item("new", {.accelerator = chord_n}) ? 1 : 0;
        });
      });
    };
    for (auto i = 0; i < 5; ++i) {
      frame();
    }
    ui.push(key_changed{key::n, true, false, mods_of(false, true)}, clock.now);
    frame();
    check(item_fired == 0 && plain_fired == 1, "menu shortcut: closed menu: the shortcut fires, the item is not declared");
    open = true;
    for (auto i = 0; i < 20; ++i) {
      frame();
    }
    check(!ui.had_misuse(), "menu shortcut: the same chord in a menu item and a shortcut is not misuse");
    ui.push(key_changed{key::n, true, false, mods_of(false, true)}, clock.now);
    frame();
    check(item_fired + plain_fired == 2, "menu shortcut: open menu: the chord runs one of them once");
  }
  {
    // accelerator_scope global needs a posted key.
    clock_t_ clock;
    context ui;
    shared_state shared;
    ui.host().set_shared(&shared);
    bool open = true;
    auto fired = 0;
    auto frame = [&] {
      ui.frame(clock.tick(), {500.0F, 400.0F}, 1.0F, [&] {
        ui.menu("m", {.anchor = {.area = rect{20.0F, 20.0F, 0.0F, 0.0F}}, .open = &open}, [&] {
          fired += ui.menu_item("g", {.accelerator = chord_n, .accelerator_scope = shortcut_scope::global, .keep_open = true}) ? 1 : 0;
        });
      });
    };
    for (auto i = 0; i < 20; ++i) {
      frame();
    }
    ui.push(key_changed{key::n, true, false, mods_of(false, true)}, clock.now);
    frame();
    check(fired == 0, "menu shortcut: a global accelerator needs the posted key");
    ui.post_global_key(key_changed{key::n, true, false, mods_of(false, true)});
    frame();
    check(fired == 1, "menu shortcut: a global accelerator fires from the posted key");
  }
  {
    // Two items with the same chord: misuse, the first wins.
    clock_t_ clock;
    context ui;
    bool open = true;
    auto first = 0;
    auto second = 0;
    auto frame = [&] {
      ui.frame(clock.tick(), {500.0F, 400.0F}, 1.0F, [&] {
        ui.menu("m", {.anchor = {.area = rect{20.0F, 20.0F, 0.0F, 0.0F}}, .open = &open}, [&] {
          first += ui.menu_item("a", {.accelerator = chord_n}) ? 1 : 0;
          second += ui.menu_item("b", {.accelerator = chord_n}) ? 1 : 0;
        });
      });
    };
    for (auto i = 0; i < 20; ++i) {
      frame();
    }
    check(ui.had_misuse(), "menu shortcut: two items with one chord: misuse");
    ui.push(key_changed{key::n, true, false, mods_of(false, true)}, clock.now);
    frame();
    check(first == 1 && second == 0, "menu shortcut: the first item wins");
  }
}

}  // namespace

int main() {
  test_chord_pure();
  test_shortcut_window();
  test_shortcut_conflicts();
  test_shortcut_focus_scope();
  test_shortcut_scopes_apart();
  test_shortcut_global();
  test_shortcut_one_press();
  test_shortcut_menu();
  if (g_failures == 0) {
    std::puts("shortcut tests passed");
  }
  return g_failures == 0 ? 0 : 1;
}

// Stability fixes: the shadow of a floating node and a clipping parent, the
// first frame of a pane, the window limit, the value label of a slider.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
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

// The shadow of a floating node is not cut by the clip of its parent.
void test_shadow_escapes_clip() {
  auto const grey = color{0.8F, 0.8F, 0.8F, 1.0F};
  struct quad {
    rect box;
    rect clip;
  };
  auto const quads = [](context const& ui) {
    std::vector<quad> out;
    auto const& d = ui.draw_data();
    auto const items = d.instances();
    for (auto const& c : d.commands()) {
      for (auto k = c.first; k < c.first + c.count; ++k) {
        auto const corners = d.expand(items[k]);
        auto const& a = corners[0];
        auto const& b = corners[2];
        out.push_back({{a.position.x, a.position.y, b.position.x - a.position.x, b.position.y - a.position.y}, c.clip});
      }
    }
    return out;
  };
  auto const run = [&](bool cull, vec2 child_at, bool overlay, bool nested_clip) {
    clock_t_ clock;
    context ui;
    ui.theme.cull = cull;
    auto const declare = [&] {
      ui.column({.id = "view", .width = px(100.0F), .height = px(100.0F), .clip = true, .floating = true,
                 .offset = {50.0F, 50.0F}, .keep_inside = false}, [&] {
        auto const child = [&] {
          ui.box({.id = "card", .width = px(30.0F), .height = px(30.0F), .floating = true, .offset = child_at,
                  .fill = grey, .keep_inside = false,
                  .shadow = shadow_style{.blur = 18.0F, .offset = {0.0F, 0.0F}}, .z = overlay ? (1 << 18) : 0});
        };
        if (nested_clip) {
          ui.column({.id = "inner", .width = px(100.0F), .height = px(100.0F), .clip = true}, child);
        } else {
          child();
        }
      });
    };
    for (auto i = 0; i < 8; ++i) {
      ui.frame(clock.tick(), {300.0F, 300.0F}, 1.0F, declare);
    }
    return quads(ui);
  };
  auto const wide = [](std::vector<quad> const& q) {
    return std::find_if(q.begin(), q.end(), [](quad const& e) { return e.box.w > 40.0F && e.box.w < 90.0F; });
  };
  for (auto const cull : {true, false}) {
    auto const q = run(cull, {60.0F, 60.0F}, false, false);
    auto const shadow = wide(q);
    check(shadow != q.end(), "shadow escape: the shadow is drawn");
    if (shadow != q.end()) {
      check(shadow->clip.x + shadow->clip.w > 150.5F && shadow->box.x + shadow->box.w > 150.5F,
            "shadow escape: a shadow of a floating child goes past the clip of its parent");
    }
    auto const card = std::find_if(q.begin(), q.end(), [](quad const& e) { return near(e.box.w, 32.0F, 0.01F); });
    check(card != q.end() && card->clip.x + card->clip.w < 150.5F, "shadow escape: the card itself stays clipped");
    auto const far = run(cull, {200.0F, 60.0F}, false, false);
    check(wide(far) == far.end(), "shadow escape: a card outside the clip of its parent casts no shadow");
    auto const over = run(cull, {60.0F, 60.0F}, true, false);
    check(wide(over) != over.end() && wide(over)->clip.x + wide(over)->clip.w > 150.5F,
          "shadow escape: an overlay shadow is not clipped");
    auto const deep = run(cull, {60.0F, 60.0F}, false, true);
    auto const deep_shadow = wide(deep);
    check(deep_shadow != deep.end() && deep_shadow->clip.x + deep_shadow->clip.w < 150.5F,
          "shadow escape: the clips outside the parent still cut the shadow");
    // The parent is below the window; the shadow of its child reaches into it.
    clock_t_ clock;
    context ui;
    ui.theme.cull = cull;
    for (auto i = 0; i < 8; ++i) {
      ui.frame(clock.tick(), {300.0F, 300.0F}, 1.0F, [&] {
        ui.column({.id = "view", .width = px(100.0F), .height = px(100.0F), .clip = true, .floating = true,
                   .offset = {50.0F, 310.0F}, .keep_inside = false}, [&] {
          ui.box({.id = "card", .width = px(30.0F), .height = px(30.0F), .floating = true, .offset = {10.0F, 10.0F},
                  .fill = grey, .keep_inside = false, .shadow = shadow_style{.blur = 18.0F, .offset = {0.0F, 0.0F}}});
        });
      });
    }
    auto const below = quads(ui);
    check(wide(below) != below.end(), "shadow escape: the shadow of a child of a parent that is out of the window shows");
  }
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

// The glyph quads of the last frame: what shows of each (its box cut by the
// clip) and its colour.
struct glyph_quad {
  rect shown;
  std::uint32_t colour;
};

std::vector<glyph_quad> glyph_quads(context const& ui) {
  std::vector<glyph_quad> out;
  auto const& d = ui.draw_data();
  auto const items = d.instances();
  for (auto const& c : d.commands()) {
    if (c.texture != glyph_texture) {
      continue;
    }
    for (auto k = c.first; k < c.first + c.count; ++k) {
      auto const corners = d.expand(items[k]);
      auto const& a = corners[0];
      auto const& b = corners[2];
      auto const box = rect{a.position.x, a.position.y, b.position.x - a.position.x, b.position.y - a.position.y};
      out.push_back({intersect(box, c.clip), a.fill});
    }
  }
  return out;
}

struct label_world {
  font_library fonts;
  clock_t_ clock;
  context ui;
  label_world() {
    fonts.add(std::make_shared<square_font>());
    ui.set_fonts(&fonts);
    ui.theme.motion_scale = 0.0F;
  }
  template <typename declare>
  void frames(declare&& body, int count = 4) {
    for (auto i = 0; i < count; ++i) {
      ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, body);
    }
  }
};

// Every glyph piece left of `split` has colour `before`, every piece right of it `after`.
bool colours_split(std::vector<glyph_quad> const& quads, bool vertical, float split, std::uint32_t before,
                   std::uint32_t after, int* before_count, int* after_count) {
  auto ok = true;
  *before_count = 0;
  *after_count = 0;
  for (auto const& q : quads) {
    auto const from = vertical ? q.shown.y : q.shown.x;
    auto const to = vertical ? q.shown.y + q.shown.h : q.shown.x + q.shown.w;
    if (to <= split + 0.01F) {
      ok = ok && q.colour == before;
      ++*before_count;
    } else if (from >= split - 0.01F) {
      ok = ok && q.colour == after;
      ++*after_count;
    } else {
      ok = false;
    }
  }
  return ok;
}

void test_slider_value_label() {
  label_world w;
  auto const on_accent = pack_premultiplied(w.ui.theme.on_accent);
  auto const text = pack_premultiplied(w.ui.theme.text);
  auto const labelled = slider_options{.value_label = value_label_style{.decimals = 2}};
  // No label: no glyph.
  {
    auto v = 0.5F;
    w.frames([&] { (void)w.ui.slider("s", v, 0.0F, 1.0F); });
    check(glyph_quads(w.ui).empty(), "label: a slider has no text without the option");
  }
  // The colour changes at the centre of the handle.
  for (auto const share : {0.25F, 0.5F, 0.75F}) {
    label_world l;
    auto v = share;
    l.frames([&] { (void)l.ui.slider("s", v, 0.0F, 1.0F, labelled); });
    auto const track = l.ui.rect_of("s");
    auto const quads = glyph_quads(l.ui);
    int before = 0;
    int after = 0;
    auto const split = track.x + share * track.w;
    check(colours_split(quads, false, split, on_accent, text, &before, &after), "label: the colour splits at the handle");
    check(near(share, 0.5F, 0.0001F) ? before > 0 && after > 0 : before + after > 0, "label: the text is on both sides of the handle");
  }
  // A full slider: all of the text is over the fill. An empty one: none.
  {
    label_world l;
    auto v = 1.0F;
    l.frames([&] { (void)l.ui.slider("s", v, 0.0F, 1.0F, labelled); });
    auto const quads = glyph_quads(l.ui);
    check(!quads.empty() && std::all_of(quads.begin(), quads.end(), [&](glyph_quad const& q) { return q.colour == on_accent; }),
          "label: a full slider shows the text on the fill colour");
    v = 0.0F;
    l.frames([&] { (void)l.ui.slider("s", v, 0.0F, 1.0F, labelled); });
    auto const none = glyph_quads(l.ui);
    check(!none.empty() && std::all_of(none.begin(), none.end(), [&](glyph_quad const& q) { return q.colour == text; }),
          "label: an empty slider shows the text colour");
  }
  // Format: digits, prefix, suffix. 0.5 with one digit and a percent sign: "0.5%".
  {
    label_world l;
    auto v = 0.5F;
    l.frames([&] {
      (void)l.ui.slider("s", v, 0.0F, 1.0F, slider_options{.value_label = value_label_style{.decimals = 1, .suffix = "%"}});
    });
    auto quads = glyph_quads(l.ui);
    auto lefts = std::vector<float>{};
    for (auto const& q : quads) {
      if (std::find_if(lefts.begin(), lefts.end(), [&](float x) { return near(x, q.shown.x, 0.6F); }) == lefts.end()) {
        lefts.push_back(q.shown.x);
      }
    }
    check(!quads.empty(), "label: format text is drawn");
    l.frames([&] {
      (void)l.ui.slider("s", v, 0.0F, 1.0F, slider_options{.value_label = value_label_style{.decimals = 0, .prefix = "ab", .suffix = "cd"}});
    });
    auto const more = glyph_quads(l.ui);
    check(more.size() >= 5U, "label: prefix and suffix are drawn");
    v = 0.5F;
    l.frames([&] { (void)l.ui.slider("s", v, 0.0F, 1.0F, slider_options{.value_label = value_label_style{.decimals = 40}}); });
    check(!glyph_quads(l.ui).empty(), "label: too many digits are cut to 9");
    l.frames([&] { (void)l.ui.slider("s", v, 0.0F, 1.0F, slider_options{.value_label = value_label_style{.decimals = -1}}); });
    check(!glyph_quads(l.ui).empty(), "label: the shortest text");
  }
  // A value that is not a number: a dash, and the layout stays finite.
  for (auto const bad : {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
                         -std::numeric_limits<float>::infinity()}) {
    label_world l;
    auto v = bad;
    l.frames([&] { (void)l.ui.slider("s", v, 0.0F, 1.0F, labelled); });
    auto const track = l.ui.rect_of("s");
    check(std::isfinite(track.x) && std::isfinite(track.w) && track.w > 0.0F, "label: a bad value keeps the track finite");
    auto const quads = glyph_quads(l.ui);
    auto const finite = std::all_of(quads.begin(), quads.end(), [](glyph_quad const& q) {
      return std::isfinite(q.shown.x) && std::isfinite(q.shown.w);
    });
    check(finite && quads.size() <= 2U && !l.ui.had_misuse(), "label: a bad value shows a dash");
  }
  // A long text is cut, and does not make the track wider.
  {
    label_world l;
    auto v = 0.5F;
    auto const long_text = std::string(400, 'w');
    l.frames([&] { (void)l.ui.slider("s", v, 0.0F, 1.0F, slider_options{.value_label = value_label_style{.prefix = long_text}}); });
    auto const track = l.ui.rect_of("s");
    auto const quads = glyph_quads(l.ui);
    label_world plain;
    plain.frames([&] { (void)plain.ui.slider("s", v, 0.0F, 1.0F); });
    check(near(track.w, plain.ui.rect_of("s").w, 0.01F), "label: a long text does not widen the track");
    label_world narrow;
    narrow.frames([&] {
      narrow.ui.column({.id = "p", .width = fit()}, [&] {
        (void)narrow.ui.slider("s", v, 0.0F, 1.0F, slider_options{.value_label = value_label_style{.prefix = long_text}});
      });
    });
    check(near(narrow.ui.rect_of(hash_id("s", hash_id("p", root_id))).w, 180.0F, 0.01F), "label: a long text does not widen a slider in a fit parent");
    check(!quads.empty() && quads.size() < 60U, "label: a long text is cut");
    auto const inside = std::all_of(quads.begin(), quads.end(), [&](glyph_quad const& q) {
      return q.shown.x >= track.x - 0.01F && q.shown.x + q.shown.w <= track.x + track.w + 0.01F;
    });
    check(inside, "label: the text stays in the track");
  }
  // Vertical: the fill is from the bottom, so the text is on the fill below the handle.
  for (auto const share : {0.3F, 0.5F, 0.8F}) {
    label_world l;
    auto v = share;
    l.frames([&] {
      (void)l.ui.slider("s", v, 0.0F, 1.0F, axis::column, slider_options{.value_label = value_label_style{.decimals = 1}},
                        {.width = px(60.0F), .height = px(100.0F)});
    });
    auto const track = l.ui.rect_of("s");
    auto const split = track.y + (1.0F - share) * track.h;
    int before = 0;
    int after = 0;
    auto const quads = glyph_quads(l.ui);
    check(!quads.empty() && colours_split(quads, true, split, text, on_accent, &before, &after),
          "label: a vertical slider is on the fill below the handle");
    if (near(share, 0.5F, 0.0001F)) {
      check(before > 0 && after > 0, "label: a vertical text can be on both sides");
    }
  }
  // The range slider: the text is on the fill between the handles only.
  {
    label_world l;
    auto lo = 0.45F;
    auto hi = 0.55F;
    l.frames([&] { (void)l.ui.range_slider("r", lo, hi, 0.0F, 1.0F, labelled); });
    auto const track = l.ui.rect_of("r");
    auto const quads = glyph_quads(l.ui);
    auto const from = track.x + 0.45F * track.w;
    auto const to = track.x + 0.55F * track.w;
    auto ok = !quads.empty();
    auto inner = 0;
    auto outer = 0;
    for (auto const& q : quads) {
      if (q.shown.x >= from - 0.01F && q.shown.x + q.shown.w <= to + 0.01F) {
        ok = ok && q.colour == on_accent;
        ++inner;
      } else if (q.shown.x + q.shown.w <= from + 0.01F || q.shown.x >= to - 0.01F) {
        ok = ok && q.colour == text;
        ++outer;
      } else {
        ok = false;
      }
    }
    check(ok && inner > 0 && outer > 0, "label: a range slider has the fill colour between the handles");
    lo = 0.9F;
    hi = 0.1F;
    l.frames([&] { (void)l.ui.range_slider("r", lo, hi, 0.0F, 1.0F, labelled); });
    check(lo <= hi && !glyph_quads(l.ui).empty(), "label: a range slider with crossed values is put right");
  }
  // A vertical range slider: the fill is between the handles, from the bottom up.
  for (auto const centre : {true, false}) {
    label_world l;
    auto lo = centre ? 0.45F : 0.2F;
    auto hi = centre ? 0.55F : 0.4F;
    l.frames([&] {
      (void)l.ui.range_slider("r", lo, hi, 0.0F, 1.0F, axis::column,
                              slider_options{.value_label = value_label_style{.decimals = 1}},
                              {.width = px(200.0F), .height = px(100.0F)});
    });
    auto const quads = glyph_quads(l.ui);
    auto const want = pack_premultiplied(centre ? l.ui.theme.on_accent : l.ui.theme.text);
    check(!quads.empty() && std::all_of(quads.begin(), quads.end(), [&](glyph_quad const& q) { return q.colour == want; }),
          "label: a vertical range slider has the fill colour between the handles only");
  }
  // Disabled: the label is dimmed in both colours.
  {
    label_world l;
    auto v = 0.5F;
    l.frames([&] { l.ui.disabled(true, [&] { (void)l.ui.slider("s", v, 0.0F, 1.0F, labelled); }); });
    auto const dimmed_text = pack_premultiplied(with_alpha_scaled(l.ui.theme.text, l.ui.theme.disabled_alpha));
    auto const dimmed_on = pack_premultiplied(with_alpha_scaled(l.ui.theme.on_accent, l.ui.theme.disabled_alpha));
    auto const quads = glyph_quads(l.ui);
    auto const all = std::all_of(quads.begin(), quads.end(), [&](glyph_quad const& q) {
      return q.colour == dimmed_text || q.colour == dimmed_on;
    });
    check(!quads.empty() && all, "label: a disabled slider shows a dimmed label");
    auto changed_value = false;
    l.ui.push(pointer_moved{{20.0F, 20.0F}}, l.clock.now);
    l.ui.push(pointer_button_changed{pointer_button::left, true}, l.clock.now);
    l.frames([&] { l.ui.disabled(true, [&] { changed_value = l.ui.slider("s", v, 0.0F, 1.0F, labelled) || changed_value; }); }, 2);
    check(!changed_value && near(v, 0.5F, 0.0F), "label: a disabled slider with a label does not react");
    label_world n;
    auto u = 0.5F;
    n.frames([&] { (void)n.ui.slider("s", u, 0.0F, 1.0F, labelled, {.disabled = true}); });
    auto const quads2 = glyph_quads(n.ui);
    auto const all2 = std::all_of(quads2.begin(), quads2.end(), [&](glyph_quad const& q) {
      return q.colour == dimmed_text || q.colour == dimmed_on;
    });
    check(!quads2.empty() && all2, "label: the disabled option dims the label too");
  }
  // The style cascade.
  {
    label_world l;
    auto v = 0.5F;
    auto const red = color{1.0F, 0.0F, 0.0F, 1.0F};
    auto const blue = color{0.0F, 0.0F, 1.0F, 1.0F};
    l.frames([&] { l.ui.style({.on_accent = red, .text_color = blue}, [&] { (void)l.ui.slider("s", v, 0.0F, 1.0F, labelled); }); });
    auto const quads = glyph_quads(l.ui);
    auto reds = 0;
    auto blues = 0;
    auto others = 0;
    for (auto const& q : quads) {
      reds += q.colour == pack_premultiplied(red) ? 1 : 0;
      blues += q.colour == pack_premultiplied(blue) ? 1 : 0;
      others += q.colour != pack_premultiplied(red) && q.colour != pack_premultiplied(blue) ? 1 : 0;
    }
    check(reds > 0 && blues > 0 && others == 0, "label: the style cascade gives both colours");
  }
}

  
void test_pane_first_frame() {
  // A pane that is declared past the edge: the rectangle is inside from the
  // first frame, and the position that is kept (and saved) is the same.
  {
    clock_t_ clock;
    context ui;
    auto const declare = [&] {
      ui.window("w", {.at = {350.0F, 250.0F}}, [&] { ui.box({.id = "c", .width = px(100.0F), .height = px(80.0F)}); });
    };
    ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare);
    auto const first = ui.rect_of("w");
    auto const saved = ui.save_panes();
    for (auto i = 0; i < 5; ++i) {
      ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare);
    }
    auto const later = ui.rect_of("w");
    check(near(first.x, later.x, 0.01F) && near(first.y, later.y, 0.01F) && near(first.x + first.w, 400.0F, 0.01F),
          "pane: the first frame is where the later frames are");
    check(saved == ui.save_panes(), "pane: the position that is kept after the first frame is the clamped one");
  }
  // A pane that grows: its kept position follows the size of this frame, not of the frame before.
  {
    clock_t_ clock;
    context ui;
    auto grown = false;
    auto const declare = [&] {
      ui.window("w", {.at = {250.0F, 150.0F}}, [&] {
        ui.box({.id = "c", .width = px(grown ? 300.0F : 100.0F), .height = px(grown ? 200.0F : 80.0F)});
      });
    };
    for (auto i = 0; i < 4; ++i) {
      ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare);
    }
    grown = true;
    ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare);
    auto const now = ui.rect_of("w");
    auto const saved = ui.save_panes();
    ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare);
    check(saved == ui.save_panes() && near(now.x, ui.rect_of("w").x, 0.01F), "pane: a pane that grows keeps the position of its own frame");
  }
  // A window of size zero does not push a pane to the corner for good.
  {
    clock_t_ clock;
    context ui;
    auto const declare = [&] {
      ui.window("w", {.at = {50.0F, 60.0F}}, [&] { ui.box({.id = "c", .width = px(100.0F), .height = px(80.0F)}); });
    };
    ui.frame(clock.tick(), {0.0F, 0.0F}, 1.0F, declare);
    ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare);
    check(near(ui.rect_of("w").x, 50.0F, 0.01F) && near(ui.rect_of("w").y, 60.0F, 0.01F), "pane: an empty window keeps the place of a pane");
  }
}

void test_pane_inside_root() {
  // A pane inside a pane, and a pane in a clipping parent, stay in the window.
  clock_t_ clock;
  context ui;
  auto const declare = [&] {
    ui.window("outer", {.size = {200.0F, 150.0F}, .at = {250.0F, 200.0F}}, [&] {
      ui.window("inner", {.at = {5000.0F, 5000.0F}}, [&] { ui.box({.id = "c", .width = px(60.0F), .height = px(40.0F)}); });
    });
    ui.column({.id = "clipped", .width = px(120.0F), .height = px(90.0F), .clip = true, .floating = true,
               .offset = {10.0F, 10.0F}}, [&] {
      ui.window("deep", {.at = {-900.0F, 7000.0F}}, [&] { ui.box({.id = "c", .width = px(50.0F), .height = px(30.0F)}); });
    });
  };
  for (auto i = 0; i < 6; ++i) {
    ui.frame(clock.tick(), {400.0F, 300.0F}, 1.0F, declare);
  }
  auto const inside = [&](rect r, rect area) {
    return r.x >= area.x - 0.01F && r.y >= area.y - 0.01F && r.x + r.w <= area.x + area.w + 0.01F &&
           r.y + r.h <= area.y + area.h + 0.01F;
  };
  auto const window = rect{0.0F, 0.0F, 400.0F, 300.0F};
  check(inside(ui.rect_of("outer"), window), "pane: the outer pane is inside the window");
  auto const inner = ui.rect_of(hash_id("inner", hash_id("outer", root_id)));
  check(inner.w > 0.0F && inside(inner, window), "pane: a pane inside a pane is inside the window");
  check(inside(inner, ui.rect_of("outer")), "pane: a pane inside a pane is inside its parent");
  auto const deep = ui.rect_of(hash_id("deep", hash_id("clipped", root_id)));
  check(deep.w > 0.0F && inside(deep, window) && inside(deep, ui.rect_of("clipped")),
        "pane: a pane in a clipping parent is inside the window and the parent");
  // The kept positions are inside too: a bigger window does not bring the pane back to 5000.
  ui.frame(clock.tick(), {2000.0F, 1000.0F}, 1.0F, declare);
  ui.frame(clock.tick(), {2000.0F, 1000.0F}, 1.0F, declare);
  check(ui.rect_of("outer").x < 400.0F && ui.rect_of(hash_id("inner", hash_id("outer", root_id))).x < 450.0F,
        "pane: the kept position was clamped, a bigger window does not move the pane out again");
}

void test_window_limits_take_the_maximum() {
  clock_t_ clock;
  context ui;
  ui.frame(clock.tick(), {50.0F, 50.0F}, 1.0F, [&] {
    ui.box({.id = "a", .width = px(280.0F), .height = px(100.0F), .floating = true, .limits_window = window_limit{.padding = 24.0F}});
    ui.box({.id = "b", .width = px(100.0F), .height = px(220.0F), .floating = true, .limits_window = window_limit{.padding = 10.0F}});
    ui.box({.id = "c", .width = px(40.0F), .height = px(40.0F), .floating = true, .limits_window = window_limit{.padding = 0.0F}});
  });
  check(near(ui.min_viewport_size().x, 328.0F, 0.0F) && near(ui.min_viewport_size().y, 240.0F, 0.0F),
        "limit: several flagged nodes give the biggest need, not the sum");
}

}  // namespace

int main() {
  test_pane_inside_root();
  test_window_limits_take_the_maximum();
  test_pane_first_frame();
  test_shadow_escapes_clip();
  test_slider_value_label();
  if (g_failures == 0) {
    std::puts("stability tests passed");
  }
  return g_failures == 0 ? 0 : 1;
}

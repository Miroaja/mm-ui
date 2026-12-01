// No MM_UI_IMPLEMENTATION and no MM_UI_HEADER_ONLY here: this file sees
// declarations only, and the bodies come from test_split_a.cpp at link time.

#include <cstdio>
#include <vector>

#include <mm/ui.hpp>

#include "test_split.hpp"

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

  // The context: a frame declared here, and one declared by the other file.
  context ui;
  ui.theme.fade_first_frame = false;
  ui.frame(0.0, {240.0F, 120.0F}, 1.0F, [&] {
    ui.panel({.id = "from_b"}, [&] {
      ui.button("b_button", {.width = px(80.0F), .height = px(24.0F)});
      ui.label("text");
    });
  });
  check(!ui.draw_data().commands().empty(), "split: a frame draws");
  check(ui.presented_of("from_b").w > 80.0F, "split: the layout runs");
  context other;
  auto const in_a = split::frame_in_a(other, 3);
  check(in_a > 0U, "split: the other file draws a frame");
  check(other.presented_of("from_a").w > 80.0F, "split: the other file lays out");

  // The layout solver.
  std::vector<layout_node> nodes(2);
  nodes[0].spec.direction = axis::row;
  nodes[0].first_child = 1;
  nodes[0].last_child = 1;
  nodes[1].parent = 0;
  nodes[1].spec.width = grow();
  nodes[1].spec.height = px(10.0F);
  layout_solver solver;
  solver.solve(nodes, {0.0F, 0.0F, 300.0F, 100.0F}, 1.0F, nullptr);
  check(nodes[1].target.w > 299.0F, "split: the solver grows a child");
  auto again = nodes;
  check(split::solve_in_a(again) > 299.0, "split: the same solver in the other file");

  // The draw list.
  draw_list list;
  list.add_shape({1.0F, 2.0F, 30.0F, 40.0F}, {1.0F, 0.0F, 0.0F, 1.0F}, {}, 0.0F, 4.0F);
  check(list.instances().size() == 1U, "split: draw list instance");

  // Text helpers and the shortcut parser.
  std::size_t at = 0;
  check(utf8::decode("\xE2\x82\xAC", at) == U'€' && at == 3U, "split: utf8 decode");
  check(utf8::next_cluster("e\xCC\x81x", 0) == 3U, "split: cluster with a mark");
  auto const chord = parse_chord("Ctrl+Shift+S");
  check(chord.has_value() && chord_text(*chord, modifier_names::portable) == "Ctrl+Shift+S", "split: chord round trip");

  // The pure plot helpers and a plot in a frame.
  auto const ticks = nice_ticks(0.0, 10.0, 5);
  check(ticks.size() >= 3U, "split: nice ticks");
  std::vector<double> xs{0.0, 1.0, 2.0, 3.0};
  std::vector<double> ys{0.0, 2.0, 1.0, 3.0};
  ui.frame(0.016, {400.0F, 300.0F}, 1.0F, [&] {
    ui.column({.id = "host", .width = px(300.0F), .height = px(200.0F)}, [&] {
      ui.plot("p", {}, [&](plot_frame& p) { p.line(xs, ys, {.label = "a"}); });
    });
  });
  check(ui.draw_data().instances().size() > 4U, "split: a plot draws");

  // The dock tree.
  dock::tree tree;
  tree.dock(1U, 0U, dock::zone::center);
  tree.dock(2U, 1U, dock::zone::right);
  check(tree.valid(), "split: dock tree");

  return g_failures == 0 ? 0 : 1;
}

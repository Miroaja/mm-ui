// Two translation units, one library. This file defines MM_UI_IMPLEMENTATION, so
// it holds every function body. test_split_b.cpp includes the header without
// the macro (declarations only) and links with this file.

#define MM_UI_IMPLEMENTATION
#include <mm/ui.hpp>

#include "test_split.hpp"

namespace split {

std::size_t frame_in_a(mm::ui::context& ui, int frames) {
  using namespace mm::ui;
  ui.theme.fade_first_frame = false;
  for (auto i = 0; i < frames; ++i) {
    ui.frame(0.016 * i, {240.0F, 120.0F}, 1.0F, [&] {
      ui.panel({.id = "from_a"}, [&] {
        ui.button("a_button", {.width = px(80.0F), .height = px(24.0F)});
      });
    });
  }
  return ui.draw_data().instances().size();
}

double solve_in_a(std::vector<mm::ui::layout_node>& nodes) {
  mm::ui::layout_solver solver;
  solver.solve(nodes, {0.0F, 0.0F, 300.0F, 100.0F}, 1.0F, nullptr);
  return static_cast<double>(nodes.back().target.w);
}

}  // namespace split

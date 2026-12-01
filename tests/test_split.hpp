#pragma once

#include <cstddef>
#include <vector>

#include <mm/ui.hpp>

namespace split {

std::size_t frame_in_a(mm::ui::context& ui, int frames);
double solve_in_a(std::vector<mm::ui::layout_node>& nodes);

}  // namespace split

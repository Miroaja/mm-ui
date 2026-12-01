// Layout and frame benchmark. `make bench`.
//   Solver only: time of layout_solver::solve on trees of N nodes.
//   Frame: time of context::frame with N widgets (declare, solve, animate,
//   draw list, hit snapshot).

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <unordered_set>
#include <vector>

#include <mm/ui.hpp>

namespace {

using namespace mm::ui;
using clock_type = std::chrono::steady_clock;

struct rng {
  std::uint64_t state{0x9e3779b97f4a7c15ULL};
  std::uint64_t next() {
    state ^= state << 13U;
    state ^= state >> 7U;
    state ^= state << 17U;
    return state;
  }
  float unit() { return static_cast<float>(next() >> 40U) / 16777216.0F; }
  int below(int n) { return static_cast<int>(next() % static_cast<std::uint64_t>(n)); }
};

struct tree {
  std::vector<layout_node> nodes;
  layout_aux aux;
  tree() { nodes.emplace_back(); }

  // Gives a node the optional settings.
  layout_ext& ext(std::int32_t i) {
    nodes[static_cast<std::size_t>(i)].ext = static_cast<std::int32_t>(aux.ext.size());
    return aux.ext.emplace_back();
  }

  std::int32_t add(std::int32_t parent, layout_spec spec, vec2 content = {}) {
    layout_node n;
    n.spec = spec;
    n.content = content;
    n.parent = parent;
    auto const index = static_cast<std::int32_t>(nodes.size());
    auto& p = nodes[static_cast<std::size_t>(parent)];
    if (p.last_child == no_node) {
      p.first_child = index;
    } else {
      nodes[static_cast<std::size_t>(p.last_child)].next_sibling = index;
    }
    p.last_child = index;
    nodes.push_back(n);
    return index;
  }
};

sizing random_sizing(rng& r) {
  switch (r.below(4)) {
    case 0: return px(10.0F + 90.0F * r.unit());
    case 1: return fit();
    case 2: return grow(0.5F + 2.0F * r.unit());
    default: return percent(0.1F + 0.3F * r.unit());
  }
}

layout_spec random_spec(rng& r, axis direction) {
  layout_spec s;
  s.direction = direction;
  s.width = random_sizing(r);
  s.height = random_sizing(r);
  s.padding = 2.0F * r.unit();
  s.gap = 3.0F * r.unit();
  return s;
}

// Pre-order random tree with `budget` nodes below `parent`.
void grow_random(tree& t, rng& r, std::int32_t parent, int& budget, int depth, int fanout) {
  auto const children = 1 + r.below(fanout);
  for (auto i = 0; i < children && budget > 0; ++i) {
    --budget;
    auto const dir = r.below(2) == 0 ? axis::row : axis::column;
    auto const node = t.add(parent, random_spec(r, dir), {5.0F + 20.0F * r.unit(), 5.0F + 10.0F * r.unit()});
    if (depth > 0 && r.below(3) != 0) {
      grow_random(t, r, node, budget, depth - 1, fanout);
    }
  }
}

tree make_random(int n, int fanout, std::uint64_t seed) {
  tree t;
  t.nodes.reserve(static_cast<std::size_t>(n) + 1U);
  rng r{seed};
  t.nodes[0].spec.direction = axis::column;
  auto budget = n;
  while (budget > 0) {
    grow_random(t, r, 0, budget, 12, fanout);
  }
  return t;
}

tree make_flat(int n) {
  tree t;
  t.nodes.reserve(static_cast<std::size_t>(n) + 2U);
  rng r{7};
  layout_spec row;
  row.direction = axis::row;
  row.width = grow();
  row.height = fit();
  row.gap = 2.0F;
  auto const parent = t.add(0, row);
  for (auto i = 0; i < n; ++i) {
    layout_spec s;
    s.direction = axis::column;
    s.width = r.below(2) == 0 ? grow(0.5F + r.unit()) : px(4.0F + 8.0F * r.unit());
    s.height = fit();
    t.add(parent, s, {2.0F, 10.0F});
  }
  return t;
}

tree make_deep(int depth) {
  tree t;
  t.nodes.reserve(static_cast<std::size_t>(depth) * 2U + 2U);
  auto parent = std::int32_t{0};
  for (auto i = 0; i < depth; ++i) {
    layout_spec s;
    s.direction = i % 2 == 0 ? axis::row : axis::column;
    s.width = grow();
    s.height = grow();
    s.padding = 1.0F;
    s.gap = 1.0F;
    t.add(parent, s, {3.0F, 3.0F});
    parent = t.add(parent, s);
  }
  return t;
}

// A wrapping row of n items, each in its own wrapping group, and a grid.
tree make_wrap(int n) {
  tree t;
  t.nodes.reserve(static_cast<std::size_t>(n) + 2U);
  rng r{11};
  layout_spec row;
  row.direction = axis::row;
  row.width = grow();
  row.height = fit();
  row.gap = 3.0F;
  auto const parent = t.add(0, row);
  auto& e = t.ext(parent);
  e.wrap = true;
  e.line_gap = 3.0F;
  for (auto i = 0; i < n; ++i) {
    layout_spec s;
    s.direction = axis::column;
    s.width = r.below(2) == 0 ? grow(0.5F + r.unit()) : px(20.0F + 60.0F * r.unit());
    s.height = px(10.0F + 10.0F * r.unit());
    t.add(parent, s);
  }
  return t;
}

tree make_grid(int rows) {
  tree t;
  t.nodes.reserve(static_cast<std::size_t>(rows) * 8U + 2U);
  rng r{13};
  layout_spec spec;
  spec.direction = axis::stack;
  spec.width = grow();
  spec.height = fit();
  spec.gap = 2.0F;
  auto const parent = t.add(0, spec);
  auto& e = t.ext(parent);
  e.grid = true;
  e.line_gap = 2.0F;
  e.columns_count = 8;
  for (auto c = 0; c < 8; ++c) {
    t.aux.tracks.push_back(c % 3 == 0 ? px(60.0F) : (c % 3 == 1 ? fit() : grow(1.0F + static_cast<float>(c))));
  }
  for (auto i = 0; i < rows * 8; ++i) {
    layout_spec s;
    s.direction = axis::row;
    s.width = grow();
    s.height = fit();
    t.add(parent, s, {5.0F + 30.0F * r.unit(), 8.0F + 6.0F * r.unit()});
  }
  return t;
}

double ms_since(clock_type::time_point t0) {
  return std::chrono::duration<double, std::milli>(clock_type::now() - t0).count();
}

double median_of(std::vector<double> v) {
  std::sort(v.begin(), v.end());
  return v[v.size() / 2U];
}

void bench_solver(char const* name, tree& t, int iterations) {
  layout_solver solver;
  std::vector<double> times;
  for (auto i = 0; i < iterations; ++i) {
    auto const t0 = clock_type::now();
    solver.solve(t.nodes, {0.0F, 0.0F, 1920.0F, 1080.0F}, 1.0F, &t.aux);
    times.push_back(ms_since(t0));
  }
  auto const best = *std::min_element(times.begin(), times.end());
  auto const median = median_of(times);
  auto const n = static_cast<double>(t.nodes.size());
  std::printf("  %-22s %9zu nodes  best %8.3f ms  median %8.3f ms  %6.1f ns/node  %6.1f Mnodes/s\n",
              name, t.nodes.size(), best, median, best * 1.0e6 / n, n / best / 1000.0);
}

// scrolled: the rows sit in a clipped container of the window's size and
// only about 5 % of them are inside it. cull: theme.cull (not in old builds).
void bench_frame(int widgets, int iterations, bool scrolled = false, bool cull = true) {
  context ui;
  ui.theme.motion_scale = 1.0F;
#ifndef BENCH_NO_CULL_FIELD
  ui.theme.cull = cull;
#else
  (void)cull;
#endif
  auto const per_row = scrolled ? 100 : 50;
  auto rows = [&](bool floating) {
    auto panel = ui.column({.id = "rows", .width = grow(), .height = floating ? grow() : fit(), .gap = 2.0F,
                            .floating = floating});
    for (auto row = 0; row < widgets / per_row; ++row) {
      auto line = ui.row({.width = grow(), .gap = 2.0F});
      for (auto i = 0; i < per_row; ++i) {
        ui.box({.width = grow(), .height = px(20.0F), .fill = {0.2F, 0.2F, 0.3F, 1.0F}, .radius = 3.0F});
      }
    }
  };
  auto declare = [&] {
    if (scrolled) {
      auto outer = ui.column({.id = "root", .width = grow(), .height = grow(), .clip = true, .floating = true});
      rows(false);
    } else {
      rows(true);
    }
  };
  double now = 0.0;
  std::vector<double> times;
  for (auto i = 0; i < iterations + 3; ++i) {
    now += 1.0 / 60.0;
    // The size changes a little each frame, so layouts and springs do work.
    auto const width = 1900.0F + static_cast<float>(i % 7);
    auto const t0 = clock_type::now();
    ui.frame(now, {width, 1080.0F}, 1.0F, declare);
    if (i >= 3) {
      times.push_back(ms_since(t0));
    }
  }
  auto const best = *std::min_element(times.begin(), times.end());
  auto const median = median_of(times);
  auto const nodes = static_cast<double>(widgets + widgets / per_row + 2);
  std::printf("  %-22s %9d widgets best %8.3f ms  median %8.3f ms  %6.1f ns/node  instances %zu styles %zu  upload %zu bytes\n",
              scrolled ? (cull ? "frame scrolled, cull" : "frame scrolled, off") : (cull ? "frame (boxes)" : "frame, cull off"), widgets, best, median, best * 1.0e6 / nodes,
              ui.draw_data().instances().size(), ui.draw_data().styles().size(),
              ui.draw_data().instances().size_bytes() + ui.draw_data().styles().size_bytes());
}

// A scrolling region of rows, the wheel moves it every frame: a plain column
// of every row against ui.list (only the rows in view are declared).
void bench_list(char const* name, std::size_t rows, bool virtualised, int iterations) {
  context ui;
  ui.theme.motion_scale = 1.0F;
  auto const row = [&](std::size_t i) {
    ui.row({.width = grow(), .height = px(24.0F), .gap = 4.0F}, [&] {
      ui.box({.width = px(24.0F), .height = px(20.0F), .fill = {0.2F, 0.2F, 0.3F, 1.0F}, .radius = 3.0F});
      ui.box({.width = grow(), .height = px(20.0F), .fill = {0.3F, 0.2F, 0.3F, 1.0F}, .radius = 3.0F});
      (void)i;
    });
  };
  auto declare = [&] {
    auto const region = node_options{.id = "root", .width = px(400.0F), .height = px(800.0F), .floating = true};
    if (virtualised) {
      ui.list("rows", region, rows, 24.0F, row);
    } else {
      ui.scroll("rows", region, [&] {
        for (std::size_t i = 0; i < rows; ++i) {
          auto const key = ui.scoped_id(i);
          row(i);
        }
      });
    }
  };
  double now = 0.0;
  std::vector<double> times;
  ui.push(pointer_moved{{100.0F, 100.0F}}, now);
  for (auto i = 0; i < iterations + 3; ++i) {
    now += 1.0 / 60.0;
    ui.push(wheel_scrolled{{0.0F, -1.0F}}, now);
    auto const t0 = clock_type::now();
    ui.frame(now, {1920.0F, 1080.0F}, 1.0F, declare);
    if (i >= 3) {
      times.push_back(ms_since(t0));
    }
  }
  auto const best = *std::min_element(times.begin(), times.end());
  auto const median = median_of(times);
  std::printf("  %-22s %9zu rows    best %8.3f ms  median %8.3f ms  instances %zu\n", name, rows, best, median,
              ui.draw_data().instances().size());
}

// A tree of a million roots (with a thousand expanded) and a table of a million rows, wheel every frame.
void bench_data(bool table, std::size_t rows, int iterations) {
  context ui;
  std::unordered_set<std::uint64_t> selected;
  mm::ui::table_sort sort;
  std::vector<mm::ui::table_column> columns{{.key = 1, .title = "a", .width = 120.0F}, {.key = 2, .title = "b", .width = 120.0F},
                                           {.key = 3, .title = "c", .width = 120.0F}};
  auto const count = [&](std::uint64_t k) -> std::size_t { return k == 0U ? rows : (k % 1000U == 1U && k < (std::uint64_t{1} << 40U) ? 4U : 0U); };
  auto const child = [](std::uint64_t k, std::size_t i) -> std::uint64_t { return k == 0U ? i + 1U : (k << 40U) | (i + 1U); };
  auto declare = [&] {
    auto const region = node_options{.id = "root", .width = px(400.0F), .height = px(800.0F), .floating = true};
    if (table) {
      (void)ui.table("t", region, columns, rows, {}, sort, selected, [&](std::size_t, std::size_t) {
        ui.box({.width = px(60.0F), .height = px(12.0F), .fill = {0.3F, 0.2F, 0.3F, 1.0F}});
      });
    } else {
      (void)ui.tree("t", region, {}, selected, count, child, [&](std::uint64_t, mm::ui::tree_row const&) {
        ui.box({.width = px(60.0F), .height = px(12.0F), .fill = {0.3F, 0.2F, 0.3F, 1.0F}});
      });
    }
  };
  double now = 0.0;
  std::vector<double> times;
  ui.push(pointer_moved{{100.0F, 100.0F}}, now);
  if (!table) {
    for (std::size_t k = 0; k < 1000; ++k) {
      ui.tree_expand("t", {k * 1000U});
    }
  }
  for (auto i = 0; i < iterations + 3; ++i) {
    now += 1.0 / 60.0;
    ui.push(wheel_scrolled{{0.0F, -1.0F}}, now);
    auto const t0 = clock_type::now();
    ui.frame(now, {1920.0F, 1080.0F}, 1.0F, declare);
    if (i >= 3) {
      times.push_back(ms_since(t0));
    }
  }
  std::printf("  %-22s %9zu rows    best %8.3f ms  median %8.3f ms  instances %zu\n", table ? "ui.table (3 columns)" : "ui.tree (1000 open)",
              rows, *std::min_element(times.begin(), times.end()), median_of(times), ui.draw_data().instances().size());
}

}  // namespace

int main() {
  std::puts("layout solver");
  for (auto n : {1000, 10000, 100000, 1000000}) {
    auto flat = make_flat(n);
    bench_solver("flat row", flat, n >= 1000000 ? 5 : 20);
  }
  for (auto n : {1000, 10000, 100000, 1000000}) {
    auto random = make_random(n, 6, 42);
    bench_solver("random mixed", random, n >= 1000000 ? 5 : 20);
  }
  for (auto n : {10000, 100000}) {
    auto wrap = make_wrap(n);
    bench_solver("wrap row", wrap, 20);
  }
  for (auto n : {1250, 12500}) {
    auto grid = make_grid(n);
    bench_solver("grid 8 columns", grid, 20);
  }
  {
    auto deep = make_deep(100000);
    bench_solver("deep chain (100k)", deep, 10);
  }
  std::puts("frame (declare + solve + animate + draw)");
  for (auto n : {1000, 10000, 100000}) {
    bench_frame(n, n >= 100000 ? 5 : 20);
  }
  bench_frame(100000, 5, false, false);
  bench_frame(100000, 5, true, true);
  bench_frame(100000, 5, true, false);
  std::puts("scrolling rows (wheel every frame)");
  bench_list("plain column", 10000, false, 20);
  bench_list("ui.list", 10000, true, 20);
  bench_list("ui.list", 1000000, true, 20);
  std::puts("data views (wheel every frame)");
  bench_data(false, 1000000, 20);
  bench_data(true, 1000000, 20);
  return 0;
}

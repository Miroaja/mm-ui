// Randomized test of the layout solver against an independent reference.
//
// The reference is written differently on purpose: recursive, in double
// precision, and the distribution of free space to growing children is done
// by bisection on a common level (water-filling), not by the freeze loop of
// the solver. For weights w, limits [lo, hi] and space R the result of both
// must be: size_i = clamp(level * w_i, lo_i, hi_i) with sum(size_i) = R, or
// all sizes at a limit if R is out of range. Shrinking is the same problem on
// the amounts taken away. The reference also does the optional features
// (margin, aspect, shrink, wrap, grid) its own way: recursive, in double, with
// std::set for the cells of a grid and the lines of a wrapping node worked out
// one at a time.

#include <cstdlib>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <set>
#include <utility>
#include <vector>

#include <mm/ui.hpp>

namespace {

using namespace mm::ui;

// MM_UI_FUZZ_SCALE multiplies the number of seeds, MM_UI_FUZZ_OFFSET moves the first seed (deep runs).
int env_int(char const* name, int fallback) {
  auto const* text = std::getenv(name);
  return text != nullptr ? std::atoi(text) : fallback;
}
int const g_scale = std::max(1, env_int("MM_UI_FUZZ_SCALE", 1));
int const g_offset = std::max(0, env_int("MM_UI_FUZZ_OFFSET", 0));
int g_failures = 0;
int g_reported = 0;

double dbl(float v) { return static_cast<double>(v); }

void fail(char const* what, int seed, int node, double expected, double actual) {
  ++g_failures;
  if (g_reported++ < 12) {
    std::fprintf(stderr, "FAIL (seed %d, node %d): %s: expected %.6f, got %.6f\n", seed,
                 node, what, expected, actual);
  }
}
void fail(char const* what, int seed, int node, double expected, float actual) {
  fail(what, seed, node, expected, dbl(actual));
}

struct rng {
  std::uint64_t state;
  explicit rng(std::uint64_t seed) : state{seed * 0x9e3779b97f4a7c15ULL + 1U} {}
  std::uint64_t next() {
    state ^= state << 13U;
    state ^= state >> 7U;
    state ^= state << 17U;
    return state;
  }
  float unit() { return static_cast<float>(next() >> 40U) / 16777216.0F; }
  int below(int n) { return static_cast<int>(next() % static_cast<std::uint64_t>(n)); }
  bool chance(int percent_value) { return below(100) < percent_value; }
};

struct tree {
  std::vector<layout_node> nodes;
  layout_aux aux;
  tree() { nodes.emplace_back(); }
  std::int32_t add(std::int32_t parent, layout_node n) {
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
  switch (r.below(6)) {
    case 0: return px(r.unit() * 200.0F);
    case 1: return fit(r.chance(30) ? r.unit() * 40.0F : 0.0F,
                       r.chance(30) ? 20.0F + r.unit() * 100.0F : infinity);
    case 2:
    case 3: {
      // Weights include zero. Limits are sometimes tight.
      auto const weight = r.chance(10) ? 0.0F : r.unit() * 4.0F;
      auto const lo = r.chance(35) ? r.unit() * 120.0F : 0.0F;
      auto const hi = r.chance(35) ? lo + r.unit() * 150.0F : infinity;
      return grow(weight, lo, hi);
    }
    case 4: return percent(r.unit() * 1.2F);
    default: return fit();
  }
}

alignment random_alignment(rng& r) {
  switch (r.below(4)) {
    case 0: return alignment::start;
    case 1: return alignment::center;
    case 2: return alignment::end;
    default: return alignment::space_between;
  }
}

sizing random_track(rng& r) {
  switch (r.below(5)) {
    case 0: return px(5.0F + r.unit() * 80.0F);
    case 1: return fit(r.chance(30) ? r.unit() * 30.0F : 0.0F, r.chance(30) ? 20.0F + r.unit() * 60.0F : infinity);
    case 2:
    case 3: return grow(r.chance(10) ? 0.0F : 0.2F + r.unit() * 3.0F, r.chance(30) ? r.unit() * 50.0F : 0.0F,
                        r.chance(30) ? 30.0F + r.unit() * 80.0F : infinity);
    default: return percent(r.unit() * 0.6F);
  }
}

// `features`: the percent of nodes that get optional features.
void add_features(tree& t, rng& r, std::int32_t index, int features) {
  auto& n = t.nodes[static_cast<std::size_t>(index)];
  layout_ext e;
  auto any = false;
  if (r.chance(features)) {
    e.margin = {r.unit() * 8.0F, r.unit() * 8.0F, r.unit() * 8.0F, r.unit() * 8.0F};
    any = true;
  }
  if (r.chance(features / 2)) {
    e.aspect = 0.3F + r.unit() * 2.7F;
    e.follow = r.chance(50) ? aspect_follow::height : aspect_follow::width;
    any = true;
  }
  if (r.chance(features)) {
    e.shrink = r.chance(10) ? 0.0F : r.unit() * 3.0F;
    e.clips = r.chance(30);
    any = true;
  }
  if (r.chance(features / 2)) {
    if (r.chance(65)) {
      e.wrap = true;
      e.line_gap = r.chance(60) ? r.unit() * 8.0F : 0.0F;
      e.line_align = random_alignment(r);
    } else {
      e.grid = true;
      e.line_gap = r.chance(60) ? r.unit() * 8.0F : 0.0F;
      e.auto_row = r.chance(70) ? fit() : random_track(r);
      e.columns_first = static_cast<std::uint32_t>(t.aux.tracks.size());
      e.columns_count = static_cast<std::uint32_t>(r.below(5));
      for (std::uint32_t k = 0; k < e.columns_count; ++k) {
        t.aux.tracks.push_back(random_track(r));
      }
      e.rows_first = static_cast<std::uint32_t>(t.aux.tracks.size());
      e.rows_count = static_cast<std::uint32_t>(r.below(4));
      for (std::uint32_t k = 0; k < e.rows_count; ++k) {
        t.aux.tracks.push_back(random_track(r));
      }
    }
    any = true;
  }
  if (r.chance(features / 2)) {
    e.column_span = 1 + r.below(3);
    e.row_span = 1 + r.below(2);
    any = true;
  }
  if (any) {
    n.ext = static_cast<std::int32_t>(t.aux.ext.size());
    t.aux.ext.push_back(e);
  }
}

void build(tree& t, rng& r, std::int32_t parent, int& budget, int depth, int features = 0) {
  auto const count = 1 + r.below(6);
  for (auto i = 0; i < count && budget > 0; ++i) {
    --budget;
    layout_node n;
    n.spec.direction = static_cast<axis>(r.below(3));
    n.spec.width = random_sizing(r);
    n.spec.height = random_sizing(r);
    n.spec.padding = {r.unit() * 10.0F, r.unit() * 10.0F, r.unit() * 10.0F, r.unit() * 10.0F};
    n.spec.gap = r.chance(60) ? r.unit() * 8.0F : 0.0F;
    n.spec.justify = random_alignment(r);
    n.spec.align_items = random_alignment(r);
    n.content = {r.unit() * 60.0F, r.unit() * 30.0F};
    n.floating = r.chance(10);
    n.keep_inside = r.chance(50);
    n.offset = {r.unit() * 400.0F - 20.0F, r.unit() * 300.0F - 20.0F};
    auto const index = t.add(parent, n);
    if (features > 0) {
      add_features(t, r, index, features);
    }
    if (depth > 0 && r.chance(55)) {
      build(t, r, index, budget, depth - 1, features);
    }
  }
}

// Reference ---------------------------------------------------------------------

using pair2 = std::array<double, 2>;

struct reference {
  std::vector<layout_node> const& nodes;
  layout_aux const& aux;
  std::vector<pair2> fit_size;
  std::vector<pair2> min_size;  // min-content, for nodes that shrink and wrap
  std::vector<pair2> size;
  std::vector<pair2> origin;
  std::vector<double> hint;  // wrapped cross size of the pass before, -1: none
  bool any_wrap{false};
  static constexpr double break_slack = 1.0e-3;

  explicit reference(std::vector<layout_node> const& n, layout_aux const& a)
      : nodes{n}, aux{a}, fit_size(n.size()), min_size(n.size()), size(n.size()), origin(n.size()),
        hint(n.size(), -1.0) {}

  static sizing const& spec(layout_node const& n, int a) {
    return a == 0 ? n.spec.width : n.spec.height;
  }
  sizing const& spec_of(std::int32_t i, int a) const { return spec(node(i), a); }
  layout_node const& node(std::int32_t i) const { return nodes[static_cast<std::size_t>(i)]; }
  static double clampd(double v, double lo, double hi) { return std::max(lo, std::min(v, hi)); }
  static std::size_t u(std::int32_t i) { return static_cast<std::size_t>(i); }

  layout_ext const* ext(std::int32_t i) const {
    auto const e = node(i).ext;
    return e >= 0 && u(e) < aux.ext.size() ? &aux.ext[u(e)] : nullptr;
  }
  bool is_grid(std::int32_t i) const { return ext(i) != nullptr && ext(i)->grid; }
  bool is_wrap(std::int32_t i) const {
    auto const* x = ext(i);
    return x != nullptr && x->wrap && !x->grid && node(i).spec.direction != axis::stack;
  }
  static int main_of(axis d) { return d == axis::row ? 0 : 1; }
  int main_axis(std::int32_t i) const { return main_of(node(i).spec.direction); }
  double margin_sum(std::int32_t i, int a) const {
    auto const* x = ext(i);
    if (x == nullptr) return 0.0;
    return static_cast<double>(a == 0 ? x->margin.left + x->margin.right : x->margin.top + x->margin.bottom);
  }
  double margin_lead(std::int32_t i, int a) const {
    auto const* x = ext(i);
    if (x == nullptr) return 0.0;
    return static_cast<double>(a == 0 ? x->margin.left : x->margin.top);
  }
  bool follows(std::int32_t i, int a) const {
    auto const* x = ext(i);
    return x != nullptr && x->aspect > 0.0F && a == (x->follow == aspect_follow::height ? 1 : 0);
  }
  double follow_size(double lead, std::int32_t i, int a) const {
    auto const* x = ext(i);
    auto const r = clampd(x != nullptr ? static_cast<double>(x->aspect) : 1.0, 1.0e-6, 1.0e6);
    auto const& s = spec_of(i, a);
    return clampd(std::min(lead * (a == 1 ? 1.0 / r : r), 1.0e30), static_cast<double>(s.min), static_cast<double>(s.max));
  }
  double fit(std::int32_t i, int a) const { return fit_size[u(i)][static_cast<std::size_t>(a)]; }

  std::vector<std::int32_t> flow_children(std::int32_t i) const {
    std::vector<std::int32_t> result;
    for (auto c = node(i).first_child; c != no_node; c = node(c).next_sibling) {
      if (!node(c).floating) {
        result.push_back(c);
      }
    }
    return result;
  }

  double grow_min(std::int32_t i, int a) const {
    auto const& s = spec_of(i, a);
    auto base = fit(i, a);
    if (is_wrap(i) && a == main_axis(i)) {
      base = min_size[u(i)][static_cast<std::size_t>(a)];
    }
    return std::min<double>(dbl(s.max), std::max<double>(dbl(s.min), base));
  }

  double plain_contribution(std::int32_t i, int a) const {
    auto const& s = spec_of(i, a);
    switch (s.kind) {
      case size_kind::px: return clampd(dbl(s.value), dbl(s.min), dbl(s.max));
      case size_kind::fit: return clampd(fit(i, a), dbl(s.min), dbl(s.max));
      case size_kind::grow: return grow_min(i, a);
      case size_kind::percent: return 0.0;
    }
    return 0.0;
  }

  double contribution(std::int32_t i, int a) const {
    return follows(i, a) ? follow_size(plain_contribution(i, 1 - a), i, a) : plain_contribution(i, a);
  }
  double share(std::int32_t i, int a) const { return contribution(i, a) + margin_sum(i, a); }

  double resolve(std::int32_t i, int a, double inner) const {
    auto const& s = spec_of(i, a);
    switch (s.kind) {
      case size_kind::px: return clampd(dbl(s.value), dbl(s.min), dbl(s.max));
      case size_kind::fit: return clampd(fit(i, a), dbl(s.min), dbl(s.max));
      case size_kind::grow: return clampd(inner, grow_min(i, a), dbl(s.max));
      case size_kind::percent: return clampd(dbl(s.value) * inner, dbl(s.min), dbl(s.max));
    }
    return 0.0;
  }

  // Both sizes of a node in a box (stack, cell, floating).
  pair2 resolve_box(std::int32_t i, pair2 inner) const {
    pair2 result{};
    if (ext(i) != nullptr && ext(i)->aspect > 0.0F) {
      auto const f = follows(i, 1) ? 1 : 0;
      auto const l = 1 - f;
      result[static_cast<std::size_t>(l)] = resolve(i, l, inner[static_cast<std::size_t>(l)]);
      result[static_cast<std::size_t>(f)] = follow_size(result[static_cast<std::size_t>(l)], i, f);
    } else {
      result = {resolve(i, 0, inner[0]), resolve(i, 1, inner[1])};
    }
    return result;
  }

  static double grid_gap(layout_node const& n, layout_ext const& x, int a) {
    return static_cast<double>(a == 0 ? n.spec.gap : x.line_gap);
  }

  // Cells of a grid in row-major order, with std::set for the occupied ones.
  struct cell {
    std::size_t row, col, cs, rs;
  };
  std::vector<cell> grid_cells(std::int32_t i, std::size_t& rows) const {
    auto const& x = *ext(i);
    auto const columns = std::max<std::size_t>(1U, x.columns_count);
    std::set<std::pair<std::size_t, std::size_t>> taken;
    std::vector<cell> result;
    std::size_t position = 0;  // row * columns + col
    rows = x.rows_count;
    for (auto const c : flow_children(i)) {
      auto const* cx = ext(c);
      auto const cs = cx == nullptr ? 1U : std::min<std::size_t>(columns, static_cast<std::size_t>(std::max(1, cx->column_span)));
      auto const rs = cx == nullptr ? 1U : std::min<std::size_t>(1024U, static_cast<std::size_t>(std::max(1, cx->row_span)));
      for (;; ++position) {
        auto const row = position / columns;
        auto const col = position % columns;
        if (col + cs > columns) {
          continue;
        }
        auto free = true;
        for (std::size_t dr = 0; dr < rs; ++dr) {
          for (std::size_t dc = 0; dc < cs; ++dc) {
            free = free && taken.count({row + dr, col + dc}) == 0U;
          }
        }
        if (free) {
          for (std::size_t dr = 0; dr < rs; ++dr) {
            for (std::size_t dc = 0; dc < cs; ++dc) {
              taken.insert({row + dr, col + dc});
            }
          }
          result.push_back({row, col, cs, rs});
          rows = std::max(rows, row + rs);
          position += cs;  // the next item starts after this one
          break;
        }
      }
    }
    return result;
  }

  sizing track_spec(std::int32_t i, int a, std::size_t t) const {
    auto const& x = *ext(i);
    auto const count = a == 0 ? x.columns_count : x.rows_count;
    auto const first = a == 0 ? x.columns_first : x.rows_first;
    if (t < count) {
      return aux.tracks[first + t];
    }
    return a == 0 ? grow() : x.auto_row;
  }

  static double track_base(sizing const& s, double content, double avail) {
    switch (s.kind) {
      case size_kind::px: return clampd(dbl(s.value), dbl(s.min), dbl(s.max));
      case size_kind::fit: return clampd(content, dbl(s.min), dbl(s.max));
      case size_kind::grow: return std::min<double>(dbl(s.max), std::max<double>(dbl(s.min), content));
      case size_kind::percent: return avail < 0.0 ? 0.0 : clampd(dbl(s.value) * avail, dbl(s.min), dbl(s.max));
    }
    return 0.0;
  }

  std::vector<double> grid_tracks(std::int32_t i, std::vector<cell> const& cells, std::size_t rows, int a,
                                  double avail) const {
    auto const& x = *ext(i);
    auto const flow = flow_children(i);
    auto const count = a == 0 ? std::max<std::size_t>(1U, x.columns_count) : rows;
    auto const gap = grid_gap(node(i), x, a);
    std::vector<double> content(count, 0.0);
    auto const first = [&](cell const& c) { return a == 0 ? c.col : c.row; };
    auto const span = [&](cell const& c) { return a == 0 ? c.cs : c.rs; };
    auto const base = [&](std::size_t t) { return track_base(track_spec(i, a, t), content[t], avail); };
    for (std::size_t k = 0; k < flow.size(); ++k) {
      if (span(cells[k]) == 1U) {
        content[first(cells[k])] = std::max(content[first(cells[k])], share(flow[k], a));
      }
    }
    for (std::size_t k = 0; k < flow.size(); ++k) {
      if (span(cells[k]) == 1U) {
        continue;
      }
      auto have = gap * static_cast<double>(span(cells[k]) - 1U);
      std::vector<std::size_t> flexible;
      for (auto t = first(cells[k]); t < first(cells[k]) + span(cells[k]); ++t) {
        have += base(t);
        auto const kind = track_spec(i, a, t).kind;
        if (kind == size_kind::fit || kind == size_kind::grow) {
          flexible.push_back(t);
        }
      }
      auto const need = share(flow[k], a);
      if (need > have && !flexible.empty()) {
        for (auto const t : flexible) {
          content[t] += (need - have) / static_cast<double>(flexible.size());
        }
      }
    }
    std::vector<double> result(count, 0.0);
    std::vector<std::size_t> growing;
    double fixed = 0.0;
    for (std::size_t t = 0; t < count; ++t) {
      if (track_spec(i, a, t).kind == size_kind::grow && avail >= 0.0) {
        growing.push_back(t);
      } else {
        result[t] = base(t);
        fixed += result[t];
      }
    }
    if (!growing.empty()) {
      std::vector<std::array<double, 3>> items;
      for (auto const t : growing) {
        auto const s = track_spec(i, a, t);
        items.push_back({std::max(0.0, static_cast<double>(s.value)), base(t), static_cast<double>(s.max)});
      }
      auto const filled = water_fill(items, avail - fixed - gap * static_cast<double>(std::max<std::size_t>(1U, count) - 1U));
      for (std::size_t k = 0; k < growing.size(); ++k) {
        result[growing[k]] = filled[k];
      }
    }
    return result;
  }

  void compute_fit(std::int32_t i) {
    auto const& n = node(i);
    auto const iu = u(i);
    for (auto c = n.first_child; c != no_node; c = node(c).next_sibling) {
      compute_fit(c);
    }
    auto const flow = flow_children(i);
    auto const pad = [&](int a) {
      return static_cast<double>(a == 0 ? n.spec.padding.horizontal() : n.spec.padding.vertical());
    };
    if (n.first_child != no_node && is_grid(i)) {
      std::size_t rows = 0;
      auto const cells = grid_cells(i, rows);
      for (auto a = 0; a < 2; ++a) {
        double total = 0.0;
        auto const tracks = grid_tracks(i, cells, rows, a, -1.0);
        for (auto const v : tracks) {
          total += v;
        }
        total += grid_gap(n, *ext(i), a) * static_cast<double>(std::max<std::size_t>(1U, tracks.size()) - 1U);
        fit_size[iu][static_cast<std::size_t>(a)] = total + pad(a);
      }
      min_size[iu] = fit_size[iu];
      return;
    }
    if (n.first_child != no_node && is_wrap(i)) {
      any_wrap = true;
      auto const main = main_axis(i);
      auto const cross = 1 - main;
      double sum = 0.0;
      double widest = 0.0;
      double tallest = 0.0;
      for (auto const c : flow) {
        sum += share(c, main);
        widest = std::max(widest, share(c, main));
        tallest = std::max(tallest, share(c, cross));
      }
      auto const along = sum + static_cast<double>(n.spec.gap) * std::max<double>(0.0, static_cast<double>(flow.size()) - 1.0);
      auto const across = hint[iu] >= 0.0 ? hint[iu] : tallest;
      fit_size[iu][static_cast<std::size_t>(main)] = along + pad(main);
      fit_size[iu][static_cast<std::size_t>(cross)] = across + pad(cross);
      min_size[iu][static_cast<std::size_t>(main)] = widest + pad(main);
      min_size[iu][static_cast<std::size_t>(cross)] = fit_size[iu][static_cast<std::size_t>(cross)];
      return;
    }
    for (int a = 0; a < 2; ++a) {
      double content = 0.0;
      if (n.first_child == no_node) {
        content = static_cast<double>(a == 0 ? n.content.x : n.content.y);
      } else {
        auto const main = n.spec.direction == axis::row ? 0 : 1;
        double sum = 0.0;
        double biggest = 0.0;
        for (auto const c : flow) {
          sum += share(c, a);
          biggest = std::max(biggest, share(c, a));
        }
        if (n.spec.direction == axis::stack || a != main) {
          content = biggest;
        } else {
          content = sum + static_cast<double>(n.spec.gap) * std::max<double>(0.0, static_cast<double>(flow.size()) - 1.0);
        }
      }
      fit_size[iu][static_cast<std::size_t>(a)] = content + pad(a);
    }
    if (ext(i) != nullptr && ext(i)->shrink > 0.0F) {
      for (int a = 0; a < 2; ++a) {
        double content = 0.0;
        if (ext(i)->clips) {
          content = 0.0;  // the content is cut: only the padding is left
        } else if (n.first_child == no_node) {
          content = static_cast<double>(a == 0 ? n.content.x : n.content.y);
        } else {
          auto const main = n.spec.direction == axis::row ? 0 : 1;
          double sum = 0.0;
          double biggest = 0.0;
          for (auto const c : flow) {
            auto part = contribution(c, a);
            if (shrinks_in(c, i, a)) {
              part = std::min(part, std::max<double>(dbl(spec_of(c, a).min), min_size[u(c)][static_cast<std::size_t>(a)]));
            }
            part += margin_sum(c, a);
            sum += part;
            biggest = std::max(biggest, part);
          }
          content = n.spec.direction == axis::stack || a != main
                      ? biggest
                      : sum + static_cast<double>(n.spec.gap) * std::max<double>(0.0, static_cast<double>(flow.size()) - 1.0);
        }
        min_size[iu][static_cast<std::size_t>(a)] = content + pad(a);
      }
    }
  }

  // The child c of the plain container p shrinks on axis a.
  bool shrinks_in(std::int32_t c, std::int32_t p, int a) const {
    auto const* x = ext(c);
    return x != nullptr && x->shrink > 0.0F && node(p).spec.direction != axis::stack &&
           a == main_axis(p) && !follows(c, a);
  }

  // The size a node wants on its own (see layout_solver::natural_size).
  double natural(std::int32_t i, int a) const {
    auto const& s = spec_of(i, a);
    if (follows(i, a)) {
      return follow_size(natural(i, 1 - a), i, a);
    }
    switch (s.kind) {
      case size_kind::px: return clampd(dbl(s.value), dbl(s.min), dbl(s.max));
      case size_kind::fit:
      case size_kind::percent: return clampd(fit(i, a), dbl(s.min), dbl(s.max));
      case size_kind::grow: return grow_min(i, a);
    }
    return 0.0;
  }

  static double offset_for(alignment mode, double free_space) {
    switch (mode) {
      case alignment::center: return std::max(0.0, free_space) / 2.0;
      case alignment::end: return std::max(0.0, free_space);
      default: return 0.0;
    }
  }

  // Water-filling by bisection. `items` are (weight, lo, hi).
  static std::vector<double> water_fill(std::vector<std::array<double, 3>> const& items, double space) {
    std::vector<double> result(items.size());
    double sum_lo = 0.0;
    double sum_hi_positive = 0.0;
    for (auto const& it : items) {
      sum_lo += it[1];
      sum_hi_positive += it[0] > 0.0 ? it[2] : it[1];
    }
    auto at_level = [&](double level, std::size_t k) {
      auto const& it = items[k];
      return clampd(level * it[0], it[1], it[2]);
    };
    if (space <= sum_lo) {
      for (std::size_t k = 0; k < items.size(); ++k) {
        result[k] = items[k][1];
      }
      return result;
    }
    if (space >= sum_hi_positive) {
      for (std::size_t k = 0; k < items.size(); ++k) {
        result[k] = items[k][0] > 0.0 ? items[k][2] : items[k][1];
      }
      return result;
    }
    double low = 0.0;
    double high = 1.0;
    auto total = [&](double level) {
      double t = 0.0;
      for (std::size_t k = 0; k < items.size(); ++k) {
        t += at_level(level, k);
      }
      return t;
    };
    while (total(high) < space && high < 1.0e12) {
      high *= 2.0;
    }
    for (int round = 0; round < 200; ++round) {
      auto const mid = 0.5 * (low + high);
      (total(mid) < space ? low : high) = mid;
    }
    for (std::size_t k = 0; k < items.size(); ++k) {
      result[k] = at_level(0.5 * (low + high), k);
    }
    return result;
  }

  void place_wrap(std::int32_t i, pair2 inner_origin, pair2 inner) {
    auto const& n = node(i);
    auto const& x = *ext(i);
    auto const main = main_axis(i);
    auto const cross = 1 - main;
    auto const mu = static_cast<std::size_t>(main);
    auto const xu = static_cast<std::size_t>(cross);
    auto const gap = static_cast<double>(n.spec.gap);
    auto const flow = flow_children(i);
    if (flow.empty()) {
      hint[u(i)] = 0.0;
      return;
    }
    std::vector<double> m(flow.size());
    std::vector<double> x_size(flow.size());
    std::vector<bool> grower(flow.size(), false);
    for (std::size_t k = 0; k < flow.size(); ++k) {
      auto const c = flow[k];
      auto const room = std::max(0.0, inner[mu] - margin_sum(c, main));
      if (follows(c, main)) {
        m[k] = contribution(c, main);
      } else if (spec_of(c, main).kind == size_kind::grow) {
        m[k] = grow_min(c, main);
        grower[k] = true;
      } else {
        m[k] = resolve(c, main, room);
      }
    }
    // Lines, one item at a time.
    std::vector<std::vector<std::size_t>> lines(1);
    double filled = 0.0;
    for (std::size_t k = 0; k < flow.size(); ++k) {
      auto const outer = m[k] + margin_sum(flow[k], main);
      auto const with_item = lines.back().empty() ? outer : filled + gap + outer;
      if (!lines.back().empty() && with_item > inner[mu] + break_slack) {
        lines.emplace_back();
        filled = outer;
      } else {
        filled = with_item;
      }
      lines.back().push_back(k);
    }
    std::vector<double> line_cross(lines.size(), 0.0);
    for (std::size_t l = 0; l < lines.size(); ++l) {
      double fixed = gap * (static_cast<double>(lines[l].size()) - 1.0);
      std::vector<std::array<double, 3>> items;
      std::vector<std::size_t> which;
      for (auto const k : lines[l]) {
        fixed += margin_sum(flow[k], main);
        if (grower[k]) {
          auto const& s = spec_of(flow[k], main);
          items.push_back({std::max(0.0, static_cast<double>(s.value)), m[k], static_cast<double>(s.max)});
          which.push_back(k);
        } else {
          fixed += m[k];
        }
      }
      if (!items.empty()) {
        auto const sizes = water_fill(items, inner[mu] - fixed);
        for (std::size_t q = 0; q < which.size(); ++q) {
          m[which[q]] = sizes[q];
        }
      }
      for (auto const k : lines[l]) {
        auto const c = flow[k];
        x_size[k] = follows(c, cross) ? follow_size(m[k], c, cross) : contribution(c, cross);
        line_cross[l] = std::max(line_cross[l], x_size[k] + margin_sum(c, cross));
      }
      for (auto const k : lines[l]) {
        auto const c = flow[k];
        if (!follows(c, cross) && !follows(c, main)) {
          x_size[k] = resolve(c, cross, std::max(0.0, line_cross[l] - margin_sum(c, cross)));
        }
      }
    }
    double total = static_cast<double>(x.line_gap) * (static_cast<double>(lines.size()) - 1.0);
    for (auto const v : line_cross) {
      total += v;
    }
    hint[u(i)] = total;
    auto const leftover_cross = inner[xu] - total;
    auto line_step = static_cast<double>(x.line_gap);
    if (x.line_align == alignment::space_between && lines.size() > 1U && leftover_cross > 0.0) {
      line_step += leftover_cross / (static_cast<double>(lines.size()) - 1.0);
    }
    auto line_at = inner_origin[xu] + offset_for(x.line_align, leftover_cross);
    for (std::size_t l = 0; l < lines.size(); ++l) {
      double used = gap * (static_cast<double>(lines[l].size()) - 1.0);
      for (auto const k : lines[l]) {
        used += m[k] + margin_sum(flow[k], main);
      }
      auto const leftover = inner[mu] - used;
      auto step_gap = gap;
      if (n.spec.justify == alignment::space_between && lines[l].size() > 1U && leftover > 0.0) {
        step_gap += leftover / (static_cast<double>(lines[l].size()) - 1.0);
      }
      auto cursor = inner_origin[mu] + offset_for(n.spec.justify, leftover);
      for (auto const k : lines[l]) {
        auto const c = flow[k];
        size[u(c)][mu] = m[k];
        size[u(c)][xu] = x_size[k];
        origin[u(c)][mu] = cursor + margin_lead(c, main);
        origin[u(c)][xu] = line_at + margin_lead(c, cross) +
                           offset_for(n.spec.align_items, line_cross[l] - x_size[k] - margin_sum(c, cross));
        cursor += m[k] + margin_sum(c, main) + step_gap;
      }
      line_at += line_cross[l] + line_step;
    }
  }

  void place_grid(std::int32_t i, pair2 inner_origin, pair2 inner) {
    auto const& n = node(i);
    auto const& x = *ext(i);
    std::size_t rows = 0;
    auto const cells = grid_cells(i, rows);
    auto const widths = grid_tracks(i, cells, rows, 0, inner[0]);
    auto const heights = grid_tracks(i, cells, rows, 1, inner[1]);
    auto const flow = flow_children(i);
    auto const start = [&](std::vector<double> const& sizes, double gap, std::size_t t) {
      double at = 0.0;
      for (std::size_t k = 0; k < t; ++k) {
        at += sizes[k] + gap;
      }
      return at;
    };
    for (std::size_t k = 0; k < flow.size(); ++k) {
      auto const c = flow[k];
      auto const& cl = cells[k];
      auto const gx = static_cast<double>(n.spec.gap);
      auto const gy = static_cast<double>(x.line_gap);
      auto const left = start(widths, gx, cl.col);
      auto const top = start(heights, gy, cl.row);
      auto const w = start(widths, gx, cl.col + cl.cs - 1U) + widths[cl.col + cl.cs - 1U] - left;
      auto const h = start(heights, gy, cl.row + cl.rs - 1U) + heights[cl.row + cl.rs - 1U] - top;
      auto const sz = resolve_box(c, {std::max(0.0, w - margin_sum(c, 0)), std::max(0.0, h - margin_sum(c, 1))});
      size[u(c)] = sz;
      origin[u(c)] = {inner_origin[0] + left + margin_lead(c, 0) + offset_for(n.spec.justify, w - sz[0] - margin_sum(c, 0)),
                      inner_origin[1] + top + margin_lead(c, 1) + offset_for(n.spec.align_items, h - sz[1] - margin_sum(c, 1))};
    }
  }

  void place(std::int32_t i) {
    auto const& n = node(i);
    if (n.first_child == no_node) {
      return;
    }
    auto const iu = u(i);
    auto const& pad = n.spec.padding;
    pair2 const inner_origin{origin[iu][0] + static_cast<double>(pad.left),
                             origin[iu][1] + static_cast<double>(pad.top)};
    pair2 const inner{std::max(0.0, size[iu][0] - static_cast<double>(pad.horizontal())),
                      std::max(0.0, size[iu][1] - static_cast<double>(pad.vertical()))};
    for (auto c = n.first_child; c != no_node; c = node(c).next_sibling) {
      auto const& cn = node(c);
      if (cn.floating) {
        auto sz = resolve_box(c, inner);
        auto w = sz[0];
        auto h = sz[1];
        auto x = static_cast<double>(cn.offset.x);
        auto y = static_cast<double>(cn.offset.y);
        if (cn.keep_inside) {
          w = std::min(w, inner[0]);
          h = std::min(h, inner[1]);
          x = clampd(x, 0.0, inner[0] - w);
          y = clampd(y, 0.0, inner[1] - h);
        }
        size[u(c)] = {w, h};
        origin[u(c)] = {inner_origin[0] + x, inner_origin[1] + y};
      }
    }
    if (is_grid(i)) {
      place_grid(i, inner_origin, inner);
      return;
    }
    if (is_wrap(i)) {
      place_wrap(i, inner_origin, inner);
      return;
    }
    auto const flow = flow_children(i);
    if (flow.empty()) {
      return;
    }
    if (n.spec.direction == axis::stack) {
      for (auto const c : flow) {
        auto const sz = resolve_box(c, {std::max(0.0, inner[0] - margin_sum(c, 0)), std::max(0.0, inner[1] - margin_sum(c, 1))});
        size[u(c)] = sz;
        origin[u(c)] = {inner_origin[0] + margin_lead(c, 0) + offset_for(n.spec.justify, inner[0] - sz[0] - margin_sum(c, 0)),
                        inner_origin[1] + margin_lead(c, 1) + offset_for(n.spec.align_items, inner[1] - sz[1] - margin_sum(c, 1))};
      }
      return;
    }
    auto const main = main_axis(i);
    auto const cross = 1 - main;
    auto const mu = static_cast<std::size_t>(main);
    auto const xu = static_cast<std::size_t>(cross);
    std::vector<std::int32_t> growing;
    std::vector<std::int32_t> following;
    double fixed_total = 0.0;
    for (auto const c : flow) {
      auto const cu = u(c);
      auto const room_main = std::max(0.0, inner[mu] - margin_sum(c, main));
      auto const room_cross = std::max(0.0, inner[xu] - margin_sum(c, cross));
      fixed_total += margin_sum(c, main);
      if (follows(c, cross)) {
        following.push_back(c);
      } else {
        size[cu][xu] = resolve(c, cross, room_cross);
      }
      if (!follows(c, main) && spec_of(c, main).kind == size_kind::grow) {
        growing.push_back(c);
      } else {
        size[cu][mu] = follows(c, main) ? follow_size(size[cu][xu], c, main) : resolve(c, main, room_main);
        fixed_total += size[cu][mu];
      }
    }
    auto const gaps = static_cast<double>(n.spec.gap) * (static_cast<double>(flow.size()) - 1.0);
    // Floor of a shrinking child on the main axis.
    auto const floor_of = [&](std::int32_t c, double base) {
      return std::min(base, std::max<double>(dbl(spec_of(c, main).min), min_size[u(c)][mu]));
    };
    std::vector<std::array<double, 3>> items;
    for (auto const c : growing) {
      auto const& s = spec_of(c, main);
      auto lo = grow_min(c, main);
      if (shrinks_in(c, i, main)) {
        lo = floor_of(c, lo);
      }
      items.push_back({std::max(0.0, static_cast<double>(s.value)), lo, static_cast<double>(s.max)});
    }
    std::vector<std::int32_t> shrinking;
    for (auto const c : flow) {
      if (shrinks_in(c, i, main) && !(spec_of(c, main).kind == size_kind::grow)) {
        shrinking.push_back(c);
      }
    }
    if (!shrinking.empty()) {
      double lows = 0.0;
      for (auto const& it : items) {
        lows += it[1];
      }
      auto const overflow = fixed_total + lows + gaps - inner[mu];
      if (overflow > 0.0) {
        std::vector<std::array<double, 3>> cuts;
        for (auto const c : shrinking) {
          auto const base = size[u(c)][mu];
          cuts.push_back({static_cast<double>(ext(c)->shrink) * base, 0.0, base - floor_of(c, base)});
        }
        auto const taken = water_fill(cuts, overflow);
        for (std::size_t k = 0; k < shrinking.size(); ++k) {
          size[u(shrinking[k])][mu] -= taken[k];
          fixed_total -= taken[k];
        }
      }
    }
    auto const filled = water_fill(items, inner[mu] - fixed_total - gaps);
    for (std::size_t k = 0; k < growing.size(); ++k) {
      size[u(growing[k])][mu] = filled[k];
    }
    for (auto const c : following) {
      size[u(c)][xu] = follow_size(size[u(c)][mu], c, cross);
    }
    double used = gaps;
    for (auto const c : flow) {
      used += size[u(c)][mu] + margin_sum(c, main);
    }
    auto const leftover = inner[mu] - used;
    auto step_gap = static_cast<double>(n.spec.gap);
    if (n.spec.justify == alignment::space_between && flow.size() > 1U && leftover > 0.0) {
      step_gap += leftover / (static_cast<double>(flow.size()) - 1.0);
    }
    auto cursor = inner_origin[mu] + offset_for(n.spec.justify, leftover);
    for (auto const c : flow) {
      auto const cu = u(c);
      origin[cu][mu] = cursor + margin_lead(c, main);
      origin[cu][xu] = inner_origin[xu] + margin_lead(c, cross) +
                       offset_for(n.spec.align_items, inner[xu] - size[cu][xu] - margin_sum(c, cross));
      cursor += size[cu][mu] + margin_sum(c, main) + step_gap;
    }
  }

  void run(rect root) {
    compute_fit(0);
    auto const passes = any_wrap ? 4 : 1;
    for (auto pass = 0; pass < passes; ++pass) {
      if (pass > 0) {
        compute_fit(0);
      }
      size[0] = {static_cast<double>(root.w), static_cast<double>(root.h)};
      origin[0] = {static_cast<double>(root.x), static_cast<double>(root.y)};
      for (std::size_t i = 0; i < nodes.size(); ++i) {
        place(static_cast<std::int32_t>(i));
      }
    }
  }
};

bool close_enough(double expected, double actual, double slack = 0.0) {
  auto const tolerance = 2.0e-3 + 2.0e-5 * std::abs(expected) + slack;
  return std::abs(expected - actual) <= tolerance;
}
bool close_enough(double expected, float actual, double slack = 0.0) { return close_enough(expected, dbl(actual), slack); }

// Tests ---------------------------------------------------------------------------

void test_against_reference(int features, int seed_base, int seeds) {
  layout_solver solver;
  for (auto seed = seed_base + 1 + g_offset; seed <= seed_base + g_offset + seeds * g_scale; ++seed) {
    rng r{static_cast<std::uint64_t>(seed)};
    tree t;
    t.nodes[0].spec.direction = static_cast<axis>(r.below(3));
    auto budget = 1 + r.below(24);
    build(t, r, 0, budget, 3, features);
    auto copy = t.nodes;
    auto aux = t.aux;
    rect const root{r.unit() * 20.0F, r.unit() * 20.0F, 50.0F + r.unit() * 900.0F, 50.0F + r.unit() * 700.0F};
    solver.solve(copy, root, 0.0F, &aux);  // scale 0: no snapping
    reference ref{t.nodes, t.aux};
    ref.run(root);
    // Float rounding follows the biggest size of the tree (ulp of 0.06 at 580000), not the node itself.
    auto biggest = 0.0;
    for (std::size_t i = 0; i < copy.size(); ++i) {
      biggest = std::max({biggest, std::abs(ref.size[i][0]), std::abs(ref.size[i][1])});
    }
    auto const slack = 2.0e-7 * biggest;
    for (std::size_t i = 0; i < copy.size(); ++i) {
      auto const n = static_cast<int>(i);
      auto const& got = copy[i];
      if (!close_enough(ref.size[i][0], got.target.w, slack)) fail("width", seed, n, ref.size[i][0], got.target.w);
      if (!close_enough(ref.size[i][1], got.target.h, slack)) fail("height", seed, n, ref.size[i][1], got.target.h);
      if (!close_enough(ref.origin[i][0], got.target.x, slack)) fail("x", seed, n, ref.origin[i][0], got.target.x);
      if (!close_enough(ref.origin[i][1], got.target.y, slack)) fail("y", seed, n, ref.origin[i][1], got.target.y);
      auto const natural = layout_solver::natural_size(got, &aux);
      if (!close_enough(ref.natural(static_cast<std::int32_t>(i), 0), natural.x, slack)) fail("natural width", seed, n, ref.natural(static_cast<std::int32_t>(i), 0), natural.x);
      if (!close_enough(ref.natural(static_cast<std::int32_t>(i), 1), natural.y, slack)) fail("natural height", seed, n, ref.natural(static_cast<std::int32_t>(i), 1), natural.y);
      // A floating node that keeps inside is within its parent, unless the
      // parent has no room (then it fills the parent).
      if (got.floating && got.keep_inside && got.parent != no_node) {
        auto const& p = copy[static_cast<std::size_t>(got.parent)];
        auto const left = static_cast<double>(p.target.x + p.spec.padding.left);
        auto const top = static_cast<double>(p.target.y + p.spec.padding.top);
        auto const right = std::max(left, static_cast<double>(p.target.right() - p.spec.padding.right));
        auto const bottom = std::max(top, static_cast<double>(p.target.bottom() - p.spec.padding.bottom));
        if (static_cast<double>(got.target.x) < left - 2.0e-3 - slack || static_cast<double>(got.target.right()) > right + 2.0e-3 + slack ||
            static_cast<double>(got.target.y) < top - 2.0e-3 - slack || static_cast<double>(got.target.bottom()) > bottom + 2.0e-3 + slack) {
          fail("keep_inside: node is outside its parent", seed, n, 0.0, 1.0);
        }
      }
    }
  }
}

// Row of growing children only: the distribution must fill the space exactly
// when it is feasible, and respect every limit.
void test_distribution_invariants() {
  layout_solver solver;
  for (auto seed = 1 + g_offset; seed <= g_offset + 20000 * g_scale; ++seed) {
    rng r{static_cast<std::uint64_t>(seed) + 777U};
    tree t;
    auto const count = 1 + r.below(12);
    auto const width = 100.0F + r.unit() * 800.0F;
    layout_node parent;
    parent.spec.direction = axis::row;
    parent.spec.width = px(width);
    parent.spec.height = px(10.0F);
    parent.spec.gap = r.unit() * 6.0F;
    auto const p = t.add(0, parent);
    double sum_lo = 0.0;
    double sum_hi = 0.0;
    for (auto i = 0; i < count; ++i) {
      layout_node c;
      c.spec.direction = axis::row;
      auto const lo = r.chance(40) ? r.unit() * 80.0F : 0.0F;
      auto const hi = r.chance(40) ? lo + r.unit() * 200.0F : infinity;
      c.spec.width = grow(0.1F + r.unit() * 3.0F, lo, hi);
      c.spec.height = fit();
      c.content = {r.chance(30) ? r.unit() * 50.0F : 0.0F, 1.0F};
      t.add(p, c);
      sum_lo += std::min(dbl(hi), std::max(dbl(lo), static_cast<double>(c.content.x)));
      sum_hi += static_cast<double>(hi);
    }
    solver.solve(t.nodes, {0.0F, 0.0F, width, 10.0F}, 0.0F);
    auto const space = static_cast<double>(width) - static_cast<double>(parent.spec.gap) * (count - 1);
    double total = 0.0;
    for (auto c = t.nodes[static_cast<std::size_t>(p)].first_child; c != no_node;
         c = t.nodes[static_cast<std::size_t>(c)].next_sibling) {
      auto const& node = t.nodes[static_cast<std::size_t>(c)];
      total += static_cast<double>(node.target.w);
      auto const hi = static_cast<double>(node.spec.width.max);
      if (static_cast<double>(node.target.w) > hi + 1.0e-3) fail("grow: over max", seed, c, hi, node.target.w);
      if (node.target.w < -1.0e-3F) fail("grow: negative", seed, c, 0.0, node.target.w);
    }
    if (space >= sum_lo && space <= sum_hi && !close_enough(space, total)) {
      fail("grow: feasible space is filled", seed, p, space, total);
    }
  }
}

// Big random trees: finite results, determinism, pixel grid.
void test_big_trees() {
  layout_solver solver;
  for (auto seed = 1 + g_offset; seed <= g_offset + 30 * g_scale; ++seed) {
    rng r{static_cast<std::uint64_t>(seed) + 4242U};
    tree t;
    auto budget = 20000;
    auto const features = seed % 2 == 0 ? 20 : 0;
    while (budget > 0) {
      build(t, r, 0, budget, 10, features);
    }
    auto a = t.nodes;
    auto b = t.nodes;
    float const scale = seed % 3 == 0 ? 1.5F : (seed % 3 == 1 ? 1.0F : 2.0F);
    solver.solve(a, {0.0F, 0.0F, 1920.0F, 1080.0F}, scale, &t.aux);
    layout_solver other;
    other.solve(b, {0.0F, 0.0F, 1920.0F, 1080.0F}, scale, &t.aux);
    for (std::size_t i = 0; i < a.size(); ++i) {
      auto const& t1 = a[i].target;
      auto finite = std::isfinite(t1.x) && std::isfinite(t1.y) && std::isfinite(t1.w) && std::isfinite(t1.h);
      if (!finite) fail("big: finite", seed, static_cast<int>(i), 0.0, 0.0);
      if (t1.w < 0.0F || t1.h < 0.0F) fail("big: non-negative size", seed, static_cast<int>(i), 0.0, std::min(t1.w, t1.h));
      if (!detail::same_bits(a[i].target, b[i].target)) fail("big: deterministic", seed, static_cast<int>(i), 0.0, 1.0);
      for (auto v : {t1.x, t1.y, t1.right(), t1.bottom()}) {
        auto const scaled = static_cast<double>(v) * static_cast<double>(scale);
        if (std::abs(scaled - std::round(scaled)) > 1.0e-3 * std::max(1.0, std::abs(scaled) * 1.0e-3)) {
          fail("big: edge on the pixel grid", seed, static_cast<int>(i), std::round(scaled), scaled);
          break;
        }
      }
    }
    // Solving again with the same solver object gives the same answer.
    auto c = t.nodes;
    solver.solve(c, {0.0F, 0.0F, 1920.0F, 1080.0F}, scale, &t.aux);
    for (std::size_t i = 0; i < a.size(); ++i) {
      if (!detail::same_bits(a[i].target, c[i].target)) fail("big: solver reuse", seed, static_cast<int>(i), 0.0, 1.0);
    }
  }
}

// Extreme values must not produce NaN or infinity.
void test_extremes() {
  layout_solver solver;
  for (auto seed = 1 + g_offset; seed <= g_offset + 3000 * g_scale; ++seed) {
    rng r{static_cast<std::uint64_t>(seed) + 99U};
    tree t;
    layout_node parent;
    parent.spec.direction = r.chance(50) ? axis::row : axis::column;
    parent.spec.width = r.chance(50) ? px(0.0F) : fit();
    parent.spec.height = fit();
    parent.spec.gap = r.chance(50) ? 1.0e6F : 0.0F;
    auto const p = t.add(0, parent);
    auto const count = 1 + r.below(6);
    for (auto i = 0; i < count; ++i) {
      layout_node c;
      c.spec.width = r.chance(50) ? grow(r.chance(50) ? 0.0F : 1.0e-30F, 0.0F, r.chance(50) ? 0.0F : infinity)
                                  : px(r.chance(50) ? 1.0e9F : 0.0F);
      c.spec.height = r.chance(50) ? percent(r.chance(50) ? 0.0F : 1.0e6F) : grow(1.0e30F);
      c.content = {r.chance(50) ? 0.0F : 1.0e8F, 0.0F};
      t.add(p, c);
    }
    solver.solve(t.nodes, {0.0F, 0.0F, r.chance(20) ? 0.0F : 800.0F, 600.0F}, 1.0F);
    for (std::size_t i = 0; i < t.nodes.size(); ++i) {
      auto const& g = t.nodes[i].target;
      if (!(std::isfinite(g.x) && std::isfinite(g.y) && std::isfinite(g.w) && std::isfinite(g.h))) {
        fail("extremes: finite", seed, static_cast<int>(i), 0.0, 1.0);
      }
    }
  }
  // The same with the optional features and values at the edge.
  for (auto seed = 1 + g_offset; seed <= g_offset + 3000 * g_scale; ++seed) {
    rng r{static_cast<std::uint64_t>(seed) + 555U};
    tree t;
    layout_node parent;
    parent.spec.direction = static_cast<axis>(r.below(3));
    parent.spec.width = r.chance(50) ? px(0.0F) : fit();
    parent.spec.height = r.chance(50) ? grow() : fit();
    parent.spec.gap = r.chance(50) ? 1.0e6F : 0.0F;
    auto const p = t.add(0, parent);
    auto const count = 1 + r.below(6);
    for (auto i = 0; i < count; ++i) {
      layout_node c;
      c.spec.width = r.chance(50) ? grow(r.chance(50) ? 0.0F : 1.0e-30F, 0.0F, r.chance(50) ? 0.0F : infinity)
                                  : px(r.chance(50) ? 1.0e9F : 0.0F);
      c.spec.height = r.chance(50) ? percent(r.chance(50) ? 0.0F : 1.0e6F) : grow(1.0e30F);
      c.content = {r.chance(50) ? 0.0F : 1.0e8F, 0.0F};
      auto const index = t.add(p, c);
      layout_ext e;
      e.margin = r.chance(50) ? edges{1.0e9F} : edges{};
      if (r.chance(60)) {
        e.aspect = r.chance(50) ? 1.0e-30F : (r.chance(50) ? 1.0e30F : 1.0F);
        e.follow = r.chance(50) ? aspect_follow::height : aspect_follow::width;
      }
      e.shrink = r.chance(50) ? 1.0e30F : 0.0F;
      e.column_span = r.chance(20) ? 1000000 : 1;
      e.row_span = r.chance(20) ? 1000000 : 1;
      t.nodes[static_cast<std::size_t>(index)].ext = static_cast<std::int32_t>(t.aux.ext.size());
      t.aux.ext.push_back(e);
    }
    layout_ext e;
    e.wrap = r.chance(50);
    e.grid = !e.wrap && r.chance(60);
    e.line_gap = r.chance(50) ? 1.0e6F : 0.0F;
    t.nodes[static_cast<std::size_t>(p)].ext = static_cast<std::int32_t>(t.aux.ext.size());
    t.aux.ext.push_back(e);
    solver.solve(t.nodes, {0.0F, 0.0F, r.chance(20) ? 0.0F : 800.0F, 600.0F}, r.chance(50) ? 1.0F : 0.0F, &t.aux);
    for (std::size_t i = 0; i < t.nodes.size(); ++i) {
      auto const& g = t.nodes[i].target;
      if (!(std::isfinite(g.x) && std::isfinite(g.y) && std::isfinite(g.w) && std::isfinite(g.h))) {
        fail("extremes with features: finite", seed, static_cast<int>(i), 0.0, 1.0);
      }
    }
  }
  // Regression: free space divided by a tiny weight overflowed to infinity (rate = space / weight).
  {
    tree t;
    layout_node parent;
    parent.spec.width = px(1.0e9F);
    parent.spec.height = px(10.0F);
    auto const p = t.add(0, parent);
    layout_node c;
    c.spec.width = grow(1.0e-30F);
    c.spec.height = grow();
    t.add(p, c);
    solver.solve(t.nodes, {0.0F, 0.0F, 800.0F, 600.0F}, 1.0F);
    auto const w = t.nodes[1].target.w;
    if (!std::isfinite(w) || std::abs(w - 1.0e9F) > 1.0e4F) {
      fail("tiny weight: width", 0, 1, 1.0e9, w);
    }
  }
}

}  // namespace

int main() {
  test_against_reference(0, 0, 20000);
  test_against_reference(20, 100000, 30000);
  test_against_reference(50, 200000, 30000);
  test_distribution_invariants();
  test_big_trees();
  test_extremes();
  if (g_failures == 0) {
    std::puts("layout fuzz passed");
  } else {
    std::fprintf(stderr, "%d failures\n", g_failures);
  }
  return g_failures == 0 ? 0 : 1;
}

#pragma once

// Layout solver. It works on a flat array of nodes in pre-order (a parent
// comes before its children). Node 0 is the root. The solver has no
// dependency on the rest of the library.
//
// Rules
//   A node has a size mode for each axis:
//     px(v)         fixed size v.
//     fit(min,max)  size of the content (children or leaf content, plus
//                   padding), limited to [min, max].
//     grow(w,...)   takes part in the free space of the parent along the
//                   parent's main axis, in proportion to the weight w. On
//                   the cross axis, or in a stack, it fills the parent. It
//                   is never smaller than its content or its min.
//     percent(f)    fraction f of the inner size of the parent. It adds
//                   nothing to the fit size of the parent.
//   Free space is distributed by the CSS flexbox algorithm with a base size
//   of zero: a child that would get less than its minimum, or more than its
//   maximum, is frozen at that limit and the rest is distributed again.
//   Nothing is shrunk when the content is too big: it overflows.
//   Floating nodes are not part of the flow of the parent. They sit at an
//   offset from the inner origin of the parent. With `keep_inside` a
//   floating node counts as being within the surface of its parent: it is
//   moved back inside first, and made smaller only if it is bigger than the
//   inner size of the parent.
//   Content that depends on its width (wrapped text): the nodes are solved
//   with the content they declare, then asked for their content height at
//   the width they got (`measured`: their indices), and solved again while a
//   height changes (at most 3 more times). Nodes that are not listed cost
//   nothing. A listed fit-width node should declare its widest content, and a
//   growing one the smallest it can be.
//   natural_size() is the size a node wants without any limit from its
//   parent. A window can use it as its minimum size.
//   Edges are rounded to the physical pixel grid after the solve, so
//   neighbors stay joined.
//
// Optional features (layout_ext, reached by layout_node::ext in a layout_aux;
// a node without one costs nothing)
//   margin     Space around the node. It counts in the size of the parent and
//              in the free space. Percent and grow sizes are taken from the
//              inner size minus the margin of the node. Floating nodes have
//              no margin.
//   aspect     One size follows the other: follower = leader * ratio (the
//              ratio is width / height), then the follower's own min and max
//              apply. The follower's size kind is ignored. A node that is a
//              follower on the main axis of its parent has a fixed main size.
//   shrink     Row and column only, on the main axis of the parent. When the
//              children are bigger than the parent, the shrinking children
//              give up the overflow in proportion to weight * base size, as
//              in CSS flex-shrink, but never below their floor: the smaller
//              of the base size and max(min, min-content). The min-content
//              size of a node is its content and padding, with shrinking
//              children at their floors. Grow children with shrink use the
//              floor as their minimum. A shrinking row, column or leaf that
//              clips (`clips`) cuts its content: its min-content size is its
//              padding, as with overflow: hidden in CSS.
//   wrap       Row and column. Children go to the next line when the next
//              one would not fit in the inner main size (an item is always
//              put on an empty line). `justify` and `align_items` work for
//              each line, lines are `line_gap` apart and `line_align` places
//              them in the cross space. Grow children share the free space of
//              their line, and percent or grow sizes on the cross axis are
//              taken from the line. The fit size on the main axis is one line
//              and the smallest size a growing container takes is its widest
//              child. The fit size on the cross axis uses the lines of the
//              previous pass: a tree with wrapping nodes is solved up to four
//              times, until the lines do not change.
//   grid       Tracks (px, fit, grow, percent) for columns and rows. Children
//              go to the cells in order, row by row, skipping occupied cells
//              (the column and row span of a child are its `layout_ext`).
//              Rows after the last explicit one are `auto_row`. A child is
//              placed in its cell like in a stack, so grow fills the cell. A
//              fit track is as big as its biggest child; a child that spans
//              tracks adds what is missing equally to the fit and grow tracks
//              it covers. Percent tracks are a fraction of the inner size
//              (gaps included), grow tracks share what is left. The gap
//              between columns is `gap`, between rows `line_gap`.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

#include "math.hpp"

namespace mm::ui {

enum class axis : std::uint8_t { row, column, stack };
enum class alignment : std::uint8_t { start, center, end, space_between };
enum class size_kind : std::uint8_t { px, fit, grow, percent };

struct sizing {
  size_kind kind{size_kind::fit};
  float value{0.0F};  // px: size, grow: weight, percent: fraction
  float min{0.0F};
  float max{infinity};
};

[[nodiscard]] constexpr sizing px(float size) noexcept {
  return {size_kind::px, size, 0.0F, infinity};
}
[[nodiscard]] constexpr sizing fit(float min = 0.0F,
                                   float max = infinity) noexcept {
  return {size_kind::fit, 0.0F, min, max};
}
[[nodiscard]] constexpr sizing grow(float weight = 1.0F, float min = 0.0F,
                                    float max = infinity) noexcept {
  return {size_kind::grow, weight, min, max};
}
[[nodiscard]] constexpr sizing percent(float fraction) noexcept {
  return {size_kind::percent, fraction, 0.0F, infinity};
}

struct layout_spec {
  axis direction{axis::column};
  sizing width{fit()};
  sizing height{fit()};
  edges padding{};
  float gap{0.0F};
  // Row and column: justify is the main axis, align_items the cross axis.
  // Stack: justify is horizontal, align_items is vertical.
  alignment justify{alignment::start};
  alignment align_items{alignment::start};
};

enum class aspect_follow : std::uint8_t { height, width };

// Rarely used settings of a node (see the header comment). The solver writes
// min_size and wrap_hint (scratch).
struct layout_ext {
  edges margin{};
  float aspect{0.0F};  // width / height, <= 0: off
  aspect_follow follow{aspect_follow::height};
  float shrink{0.0F};  // weight, <= 0: off
  bool clips{false};   // shrink: the content is cut, min-content is the padding
  bool wrap{false};
  bool grid{false};
  alignment line_align{alignment::start};  // wrap: lines in the cross space
  float line_gap{0.0F};                    // wrap: between lines, grid: between rows
  sizing auto_row{fit()};                  // grid: rows after the explicit ones
  std::uint32_t columns_first{0};          // grid: index in layout_aux::tracks
  std::uint32_t columns_count{0};
  std::uint32_t rows_first{0};
  std::uint32_t rows_count{0};
  std::int32_t column_span{1};  // as a grid child
  std::int32_t row_span{1};
  vec2 min_size;  // scratch
  float wrap_hint{-1.0F};  // scratch
};

struct layout_aux {
  std::vector<layout_ext> ext;
  std::vector<sizing> tracks;
  void clear();
};

#ifdef MM_UI_BODIES
MM_UI_INLINE void layout_aux::clear() {
  ext.clear();
  tracks.clear();
}
#endif

inline constexpr std::int32_t no_node = -1;

struct layout_node {
  layout_spec spec;
  vec2 content;  // size of the content of a leaf, without padding
  bool floating{false};
  bool keep_inside{false};  // floating only: stay within the inner box of the parent
  vec2 offset;              // floating only
  std::int32_t parent{no_node};
  std::int32_t first_child{no_node};
  std::int32_t last_child{no_node};
  std::int32_t next_sibling{no_node};
  std::int32_t ext{no_node};  // index in layout_aux::ext, -1: none
  // Results.
  vec2 fit_size;  // scratch: size from content, with padding
  rect target;
};

class layout_solver {
public:
  // The size a node wants on its own: its fixed size, or its content with
  // padding, within its limits. A growing node wants its minimum. A percent
  // node cannot want a size of its own, so it wants its content. Valid after
  // solve(). `aux` is the one given to solve().
  [[nodiscard]] static vec2 natural_size(layout_node const& n,
                                         layout_aux const* aux = nullptr) noexcept;

  // `scale` <= 0: no snapping. Otherwise it is rounded to the nearest N / 120.
  void solve(std::span<layout_node> nodes, rect root_area, float scale,
             layout_aux* aux = nullptr);

  // Edges are rounded to the physical pixel grid of the exact scale n / d:
  // floor(v * n / d + 1/2). Ties do not depend on how a float stores the
  // scale.
  void solve(std::span<layout_node> nodes, rect root_area, scale_factor scale,
             layout_aux* aux = nullptr);

  // As above, with content that depends on the width. `height_at(index,
  // width)` gives the content height of node `index` (without padding) when
  // the inner width is `width`. It is called last for the final widths, so a
  // caller may keep what it made there.
  template <typename height_function>
  void solve(std::span<layout_node> nodes, rect root_area, scale_factor scale,
             std::span<std::int32_t const> measured, height_function&& height_at,
             layout_aux* aux = nullptr) {
    solve(nodes, root_area, scale, aux);
    for (auto round = 0; round <= 3 && !measured.empty(); ++round) {
      auto changed = false;
      for (auto const index : measured) {
        auto& node = nodes[static_cast<std::size_t>(index)];
        auto const width = std::max(0.0F, node.target.w - node.spec.padding.horizontal());
        auto const height = height_at(index, width);
        if (!detail::same_bits(height, node.content.y)) {
          node.content.y = height;
          changed = true;
        }
      }
      if (!changed || round == 3) {
        break;
      }
      solve(nodes, root_area, scale, aux);
    }
  }

private:
  static constexpr int _max_passes = 4;
  static constexpr float _break_slack = 1.0e-3F;
  static constexpr float _hint_slack = 1.0e-4F;

  void _solve(std::span<layout_node> nodes, rect root_area, float num, float den,
              bool integer, bool snap, layout_aux* aux);

  template <bool E>
  void _run(std::span<layout_node> nodes, rect root_area, float num, float den, bool integer,
            bool snap) {
    _bottom_up<E>(nodes);
    nodes[0].target = root_area;
    auto const inverse = snap ? den / num : 0.0F;
    auto const to_pixel = [num, den, integer](float v) {
      return std::floor((integer ? v * num : (v * num) / den) + 0.5F);
    };
    auto const snap_node = [&](layout_node& node) {
      auto const l = to_pixel(node.target.x) * inverse;
      auto const t = to_pixel(node.target.y) * inverse;
      auto const r = to_pixel(node.target.right()) * inverse;
      auto const b = to_pixel(node.target.bottom()) * inverse;
      node.target = {l, t, r - l, b - t};
    };
    if (_wraps == 0U) {
      // Pre-order: a node is final (its size from its parent, its position
      // from its parent) when its turn comes. Its children read the unsnapped
      // rectangle, so it is snapped after they are placed.
      for (std::size_t i = 0; i < nodes.size(); ++i) {
        auto& node = nodes[i];
        if (node.first_child != no_node) {
          _place_children<E>(nodes, node);
        }
        if (snap) {
          snap_node(node);
        }
      }
      return;
    }
    // Wrapping nodes: the cross size of a wrapping node follows from its
    // width, so the passes repeat with the lines of the pass before.
    for (auto pass = 0; pass < _max_passes; ++pass) {
      _hint_changed = false;
      nodes[0].target = root_area;
      for (std::size_t i = 0; i < nodes.size(); ++i) {
        if (nodes[i].first_child != no_node) {
          _place_children<E>(nodes, nodes[i]);
        }
      }
      if (!_hint_changed || pass + 1 == _max_passes) {
        break;
      }
      _bottom_up<E>(nodes);
    }
    if (snap) {
      for (auto& node : nodes) {
        snap_node(node);
      }
    }
  }

  struct _item {
    float weight;
    float lo;
    float hi;
    std::int32_t node;
  };

  struct _cell {
    std::size_t row;
    std::size_t col;
    std::size_t cs;
    std::size_t rs;
  };

  // With E = false the features are compiled out: a tree without any is
  // solved by the code of a solver that has none.
  template <bool E>
  [[nodiscard]] layout_ext* _ext_of(layout_node const& n) const noexcept {
    if constexpr (E) {
      return static_cast<std::uint32_t>(n.ext) < _ext_count ? _ext_data + n.ext : nullptr;
    } else {
      return nullptr;
    }
  }

  static float& _at(vec2& v, int a) noexcept;
  static float _at(vec2 const& v, int a) noexcept;
  static sizing const& _spec(layout_spec const& s, int a) noexcept;
  static float _limit(float v, float lo, float hi) noexcept;
  static int _main_axis(axis d) noexcept;
  static float _margin_sum(layout_ext const* x, int a) noexcept;
  static float _margin_lead(layout_ext const* x, int a) noexcept;
  static bool _wraps_here(layout_node const& n, layout_ext const* x) noexcept;
  static bool _follows(layout_ext const* x, int a) noexcept;
  // Follower = leader * ratio.
  static float _ratio(layout_ext const& x, int follower) noexcept;
  static float _follow_size(float leader, layout_ext const& x, sizing const& s, int follower) noexcept;

  // Smallest size of a growing node on axis a.
  static float _grow_min(layout_node const& n, layout_ext const* x, int a) noexcept;

  static float _natural(layout_node const& n, layout_ext const* x, int a) noexcept;

  // Share of a child in the fit size of its parent on axis a, margin not
  // included.
  static float _plain_contribution(layout_node const& n, layout_ext const* x, int a) noexcept;

  static float _contribution(layout_node const& n, layout_ext const* x, int a) noexcept;

  // Size of a node on an axis when it is not a growing child on the main
  // axis of its parent. `inner` is the inner size of the parent (minus the
  // margin of the node).
  static float _resolve(layout_node const& n, layout_ext const* x, int a, float inner) noexcept;

  // Both sizes of a node that gets a box (stack, grid cell, floating).
  static vec2 _resolve_xy(layout_node const& n, layout_ext const* x, vec2 inner) noexcept;

  static float _align_offset(alignment mode, float free_space) noexcept;

  // The gap between items, with the free space shared out for space_between.
  static float _spread(alignment mode, float gap, float leftover, std::size_t items) noexcept;

  // A non-floating child in a box (stack, grid cell): the margin is inside
  // the box.
  template <bool E>
  void _place_in_box(layout_node& child, vec2 origin, vec2 box, alignment horizontal,
                     alignment vertical) const noexcept {
    auto const* const cx = _ext_of<E>(child);
    auto const mh = _margin_sum(cx, 0);
    auto const mv = _margin_sum(cx, 1);
    auto const size = _resolve_xy(child, cx, {std::max(0.0F, box.x - mh), std::max(0.0F, box.y - mv)});
    child.target = {origin.x + _margin_lead(cx, 0) + _align_offset(horizontal, box.x - size.x - mh),
                    origin.y + _margin_lead(cx, 1) + _align_offset(vertical, box.y - size.y - mv),
                    size.x, size.y};
  }

  // Children come after their parent, so one pass from the end sees every
  // child before its parent.
  template <bool E>
  void _bottom_up(std::span<layout_node> nodes) {
    for (std::size_t k = nodes.size(); k-- > 0;) {
      auto& node = nodes[k];
      auto* const x = _ext_of<E>(node);
      if (x != nullptr && node.first_child != no_node && (x->grid || _wraps_here(node, x))) {
        _bottom_up_container<E>(nodes, node, *x);
        continue;
      }
      float content_x = 0.0F;
      float content_y = 0.0F;
      if (node.first_child == no_node) {
        content_x = node.content.x;
        content_y = node.content.y;
      } else {
        float sum_x = 0.0F;
        float sum_y = 0.0F;
        float max_x = 0.0F;
        float max_y = 0.0F;
        auto count = 0;
        for (auto c = node.first_child; c != no_node;) {
          auto const& child = nodes[static_cast<std::size_t>(c)];
          c = child.next_sibling;
          if (child.floating) {
            continue;
          }
          auto const* const cx = _ext_of<E>(child);
          auto const share_x = _contribution(child, cx, 0) + _margin_sum(cx, 0);
          auto const share_y = _contribution(child, cx, 1) + _margin_sum(cx, 1);
          sum_x += share_x;
          sum_y += share_y;
          max_x = std::max(max_x, share_x);
          max_y = std::max(max_y, share_y);
          ++count;
        }
        auto const gaps = node.spec.gap * static_cast<float>(std::max(0, count - 1));
        switch (node.spec.direction) {
          case axis::row:
            content_x = sum_x + gaps;
            content_y = max_y;
            break;
          case axis::column:
            content_x = max_x;
            content_y = sum_y + gaps;
            break;
          case axis::stack:
            content_x = max_x;
            content_y = max_y;
            break;
        }
      }
      node.fit_size = {content_x + node.spec.padding.horizontal(),
                       content_y + node.spec.padding.vertical()};
      if (x != nullptr && x->shrink > 0.0F) {
        x->min_size = x->clips ? vec2{node.spec.padding.horizontal(), node.spec.padding.vertical()}
                               : _min_content<E>(nodes, node);
      }
    }
  }

  // The size of a node when the children that shrink are at their floors.
  template <bool E>
  vec2 _min_content(std::span<layout_node> nodes, layout_node const& node) const {
    auto const& pad = node.spec.padding;
    if (node.first_child == no_node) {
      return {node.content.x + pad.horizontal(), node.content.y + pad.vertical()};
    }
    auto const direction = node.spec.direction;
    float sum[2]{};
    float biggest[2]{};
    auto count = 0;
    for (auto c = node.first_child; c != no_node;) {
      auto const& child = nodes[static_cast<std::size_t>(c)];
      c = child.next_sibling;
      if (child.floating) {
        continue;
      }
      auto const* const cx = _ext_of<E>(child);
      for (auto a = 0; a < 2; ++a) {
        auto share = _contribution(child, cx, a);
        if (cx != nullptr) {
          if (cx->shrink > 0.0F && direction != axis::stack && a == _main_axis(direction) &&
              !_follows(cx, a)) {
            share = std::min(share, std::max(_spec(child.spec, a).min, _at(cx->min_size, a)));
          }
          share += _margin_sum(cx, a);
        }
        sum[a] += share;
        biggest[a] = std::max(biggest[a], share);
      }
      ++count;
    }
    auto const gaps = node.spec.gap * static_cast<float>(std::max(0, count - 1));
    vec2 result;
    switch (direction) {
      case axis::row:
        result = {sum[0] + gaps, biggest[1]};
        break;
      case axis::column:
        result = {biggest[0], sum[1] + gaps};
        break;
      case axis::stack:
        result = {biggest[0], biggest[1]};
        break;
    }
    return {result.x + pad.horizontal(), result.y + pad.vertical()};
  }

  template <bool E>
  void _bottom_up_container(std::span<layout_node> nodes, layout_node& node, layout_ext& x) {
    auto const& pad = node.spec.padding;
    if (x.grid) {
      _grid_collect<E>(nodes, node, x);
      _grid_tracks<E>(nodes, node, x, 0, -1.0F);
      _grid_tracks<E>(nodes, node, x, 1, -1.0F);
      auto width = node.spec.gap * static_cast<float>(std::max<std::size_t>(1U, _col_size.size()) - 1U);
      for (auto const v : _col_size) {
        width += v;
      }
      auto height = x.line_gap * static_cast<float>(std::max<std::size_t>(1U, _row_size.size()) - 1U);
      for (auto const v : _row_size) {
        height += v;
      }
      node.fit_size = {width + pad.horizontal(), height + pad.vertical()};
      x.min_size = node.fit_size;
      return;
    }
    ++_wraps;
    auto const main = _main_axis(node.spec.direction);
    auto const cross = 1 - main;
    float sum = 0.0F;
    float widest = 0.0F;
    float tallest = 0.0F;
    auto count = 0;
    for (auto c = node.first_child; c != no_node;) {
      auto const& child = nodes[static_cast<std::size_t>(c)];
      c = child.next_sibling;
      if (child.floating) {
        continue;
      }
      auto const* const cx = _ext_of<E>(child);
      auto const along = _contribution(child, cx, main) + _margin_sum(cx, main);
      sum += along;
      widest = std::max(widest, along);
      tallest = std::max(tallest, _contribution(child, cx, cross) + _margin_sum(cx, cross));
      ++count;
    }
    auto const along = sum + node.spec.gap * static_cast<float>(std::max(0, count - 1));
    auto const across = x.wrap_hint >= 0.0F ? x.wrap_hint : tallest;
    _at(node.fit_size, main) = along + (main == 0 ? pad.horizontal() : pad.vertical());
    _at(node.fit_size, cross) = across + (cross == 0 ? pad.horizontal() : pad.vertical());
    _at(x.min_size, main) = widest + (main == 0 ? pad.horizontal() : pad.vertical());
    _at(x.min_size, cross) = _at(node.fit_size, cross);
  }

  // A floating child: position from the offset, size from its own sizing.
  template <bool E>
  void _place_floating(layout_node& child, vec2 origin, vec2 inner) const noexcept {
    auto const size = _resolve_xy(child, _ext_of<E>(child), inner);
    auto w = size.x;
    auto h = size.y;
    auto x = child.offset.x;
    auto y = child.offset.y;
    if (child.keep_inside) {
      w = std::min(w, inner.x);
      h = std::min(h, inner.y);
      x = _limit(x, 0.0F, inner.x - w);
      y = _limit(y, 0.0F, inner.y - h);
    }
    child.target = {origin.x + x, origin.y + y, w, h};
  }

  template <bool E>
  void _place_children(std::span<layout_node> nodes, layout_node const& parent) {
    auto const& pad = parent.spec.padding;
    vec2 const origin{parent.target.x + pad.left, parent.target.y + pad.top};
    vec2 const inner{std::max(0.0F, parent.target.w - pad.horizontal()),
                     std::max(0.0F, parent.target.h - pad.vertical())};
    auto const direction = parent.spec.direction;
    auto const gap = parent.spec.gap;
    auto const justify = parent.spec.justify;
    auto const align_items = parent.spec.align_items;
    auto* const px_ext = _ext_of<E>(parent);

    if (px_ext != nullptr) {
      if (px_ext->grid) {
        _place_grid<E>(nodes, parent, *px_ext, origin, inner);
        return;
      }
      if (_wraps_here(parent, px_ext)) {
        _place_wrap<E>(nodes, parent, *px_ext, origin, inner);
        return;
      }
    }

    if (direction == axis::stack) {
      for (auto c = parent.first_child; c != no_node;) {
        auto& child = nodes[static_cast<std::size_t>(c)];
        c = child.next_sibling;
        if (child.floating) {
          _place_floating<E>(child, origin, inner);
          continue;
        }
        _place_in_box<E>(child, origin, inner, justify, align_items);
      }
      return;
    }

    auto const main = _main_axis(direction);
    auto const cross = 1 - main;
    auto const inner_main = _at(inner, main);
    auto const inner_cross = _at(inner, cross);

    // Pass 1: sizes of everything except the growing children. Floating
    // children are placed here and take no part in the flow.
    _flow.clear();
    _items.clear();
    if constexpr (E) {
      _shrinkers.clear();
      _follow.clear();
    }
    auto fixed_total = 0.0F;
    auto weight_total = 0.0F;
    auto any_ext = false;
    for (auto c = parent.first_child; c != no_node;) {
      auto& child = nodes[static_cast<std::size_t>(c)];
      auto const index = c;
      c = child.next_sibling;
      if (child.floating) {
        _place_floating<E>(child, origin, inner);
        continue;
      }
      _flow.push_back(index);
      auto const* const cx = _ext_of<E>(child);
      auto const& main_spec = _spec(child.spec, main);
      if (cx == nullptr) {
        auto const cross_size = _resolve(child, nullptr, cross, inner_cross);
        if (main_spec.kind == size_kind::grow) {
          auto const weight = std::max(0.0F, main_spec.value);
          weight_total += weight;
          _items.push_back({weight, _grow_min(child, nullptr, main), main_spec.max, index});
          _at_target_size(child, cross) = cross_size;
        } else {
          auto const main_size = _resolve(child, nullptr, main, inner_main);
          fixed_total += main_size;
          _at_target_size(child, main) = main_size;
          _at_target_size(child, cross) = cross_size;
        }
        continue;
      }
      any_ext = true;
      auto const margin_main = _margin_sum(cx, main);
      auto const room_main = std::max(0.0F, inner_main - margin_main);
      auto const room_cross = std::max(0.0F, inner_cross - _margin_sum(cx, cross));
      fixed_total += margin_main;
      auto const follows_main = _follows(cx, main);
      auto const shrinks = cx->shrink > 0.0F && !follows_main;
      auto const floor_main = std::max(main_spec.min, _at(cx->min_size, main));
      if (_follows(cx, cross)) {
        _follow.push_back(index);
      } else {
        _at_target_size(child, cross) = _resolve(child, cx, cross, room_cross);
      }
      if (!follows_main && main_spec.kind == size_kind::grow) {
        auto const weight = std::max(0.0F, main_spec.value);
        weight_total += weight;
        auto const base = _grow_min(child, cx, main);
        _items.push_back({weight, shrinks ? std::min(base, floor_main) : base, main_spec.max, index});
        continue;
      }
      float main_size;
      if (follows_main) {
        main_size = _follow_size(_at_target_size(child, cross), *cx, main_spec, main);
      } else {
        main_size = _resolve(child, cx, main, room_main);
      }
      fixed_total += main_size;
      _at_target_size(child, main) = main_size;
      if (shrinks) {
        auto const floor = std::min(main_size, floor_main);
        _shrinkers.push_back({cx->shrink * main_size, 0.0F, main_size - floor, index});
      }
    }
    if (_flow.empty()) {
      return;
    }
    auto const count = static_cast<float>(_flow.size());
    auto const gaps_total = gap * (count - 1.0F);
    if (E && !_shrinkers.empty()) {  // the list is only kept when E
      auto lows = 0.0F;
      for (auto const& item : _items) {
        lows += item.lo;
      }
      auto const overflow = fixed_total + lows + gaps_total - inner_main;
      if (overflow > 0.0F) {
        auto weights = 0.0F;
        for (auto const& item : _shrinkers) {
          weights += item.weight;
        }
        _distribute(_shrinkers, overflow, weights, [&](_item const& item, float cut) {
          _at_target_size(nodes[static_cast<std::size_t>(item.node)], main) -= cut;
          fixed_total -= cut;
        });
      }
    }
    if (!_items.empty()) {
      _distribute(_items, inner_main - fixed_total - gaps_total, weight_total,
                  [&](_item const& item, float size) {
                    _at_target_size(nodes[static_cast<std::size_t>(item.node)], main) = size;
                  });
    }
    if constexpr (E) {
      for (auto const index : _follow) {
        auto& child = nodes[static_cast<std::size_t>(index)];
        if (auto const* const cx = _ext_of<E>(child)) {
          _at_target_size(child, cross) =
            _follow_size(_at_target_size(child, main), *cx, _spec(child.spec, cross), cross);
        }
      }
    }

    // Pass 2: positions.
    auto used = gaps_total;
    for (auto const c : _flow) {
      auto const& child = nodes[static_cast<std::size_t>(c)];
      used += _at_target_size(child, main);
      if (any_ext) {
        used += _margin_sum(_ext_of<E>(child), main);
      }
    }
    auto const leftover = inner_main - used;
    auto const step_gap = _spread(justify, gap, leftover, _flow.size());
    auto cursor = (main == 0 ? origin.x : origin.y) + _align_offset(justify, leftover);
    auto const cross_origin = cross == 0 ? origin.x : origin.y;
    for (auto const c : _flow) {
      auto& child = nodes[static_cast<std::size_t>(c)];
      auto const* const cx = any_ext ? _ext_of<E>(child) : nullptr;
      auto const cross_size = _at_target_size(child, cross);
      auto const main_size = _at_target_size(child, main);
      auto const cross_pos = cross_origin + _margin_lead(cx, cross) +
                             _align_offset(align_items, inner_cross - cross_size - _margin_sum(cx, cross));
      auto const main_pos = cursor + _margin_lead(cx, main);
      if (main == 0) {
        child.target.x = main_pos;
        child.target.y = cross_pos;
      } else {
        child.target.x = cross_pos;
        child.target.y = main_pos;
      }
      cursor += main_size + _margin_sum(cx, main) + step_gap;
    }
  }

  template <bool E>
  void _place_wrap(std::span<layout_node> nodes, layout_node const& parent, layout_ext& x,
                   vec2 origin, vec2 inner) {
    auto const main = _main_axis(parent.spec.direction);
    auto const cross = 1 - main;
    auto const gap = parent.spec.gap;
    auto const inner_main = _at(inner, main);
    auto const inner_cross = _at(inner, cross);
    _flow.clear();
    for (auto c = parent.first_child; c != no_node;) {
      auto& child = nodes[static_cast<std::size_t>(c)];
      auto const index = c;
      c = child.next_sibling;
      if (child.floating) {
        _place_floating<E>(child, origin, inner);
      } else {
        _flow.push_back(index);
      }
    }
    auto const record = [&](float hint) {
      if (x.wrap_hint < 0.0F || std::abs(hint - x.wrap_hint) > _hint_slack) {
        _hint_changed = true;
      }
      x.wrap_hint = hint;
    };
    if (_flow.empty()) {
      record(0.0F);
      return;
    }
    auto const n = _flow.size();
    _wrap_main.assign(n, 0.0F);
    _wrap_cross.assign(n, 0.0F);
    _wrap_grow.assign(n, 0);
    for (std::size_t i = 0; i < n; ++i) {
      auto const& child = nodes[static_cast<std::size_t>(_flow[i])];
      auto const* const cx = _ext_of<E>(child);
      auto const& main_spec = _spec(child.spec, main);
      auto const room = std::max(0.0F, inner_main - _margin_sum(cx, main));
      if (_follows(cx, main)) {
        _wrap_main[i] = _contribution(child, cx, main);
      } else if (main_spec.kind == size_kind::grow) {
        _wrap_main[i] = _grow_min(child, cx, main);
        _wrap_grow[i] = 1;
      } else {
        _wrap_main[i] = _resolve(child, cx, main, room);
      }
    }
    // Lines.
    _lines.clear();
    std::size_t begin = 0;
    auto sum = 0.0F;
    for (std::size_t i = 0; i < n; ++i) {
      auto const* const cx = _ext_of<E>(nodes[static_cast<std::size_t>(_flow[i])]);
      auto const outer = _wrap_main[i] + _margin_sum(cx, main);
      if (i > begin && sum + gap + outer > inner_main + _break_slack) {
        _lines.push_back({begin, i});
        begin = i;
        sum = outer;
      } else {
        sum += (i > begin ? gap : 0.0F) + outer;
      }
    }
    _lines.push_back({begin, n});
    // Sizes in each line.
    _line_cross.assign(_lines.size(), 0.0F);
    for (std::size_t l = 0; l < _lines.size(); ++l) {
      auto const [first, last] = _lines[l];
      auto fixed = gap * static_cast<float>(last - first - 1U);
      auto weights = 0.0F;
      _items.clear();
      for (auto i = first; i < last; ++i) {
        auto const& child = nodes[static_cast<std::size_t>(_flow[i])];
        fixed += _margin_sum(_ext_of<E>(child), main);
        if (_wrap_grow[i] != 0) {
          auto const& s = _spec(child.spec, main);
          auto const weight = std::max(0.0F, s.value);
          weights += weight;
          _items.push_back({weight, _wrap_main[i], s.max, static_cast<std::int32_t>(i)});
        } else {
          fixed += _wrap_main[i];
        }
      }
      if (!_items.empty()) {
        _distribute(_items, inner_main - fixed, weights, [&](_item const& item, float size) {
          _wrap_main[static_cast<std::size_t>(item.node)] = size;
        });
      }
      auto line_cross = 0.0F;
      for (auto i = first; i < last; ++i) {
        auto const& child = nodes[static_cast<std::size_t>(_flow[i])];
        auto const* const cx = _ext_of<E>(child);
        _wrap_cross[i] = _follows(cx, cross)
                           ? _follow_size(_wrap_main[i], *cx, _spec(child.spec, cross), cross)
                           : _contribution(child, cx, cross);
        line_cross = std::max(line_cross, _wrap_cross[i] + _margin_sum(cx, cross));
      }
      for (auto i = first; i < last; ++i) {
        auto const& child = nodes[static_cast<std::size_t>(_flow[i])];
        auto const* const cx = _ext_of<E>(child);
        if (!_follows(cx, cross) && !_follows(cx, main)) {
          _wrap_cross[i] = _resolve(child, cx, cross, std::max(0.0F, line_cross - _margin_sum(cx, cross)));
        }
      }
      _line_cross[l] = line_cross;
    }
    // Positions.
    auto const lines = static_cast<float>(_lines.size());
    auto total = x.line_gap * (lines - 1.0F);
    for (auto const v : _line_cross) {
      total += v;
    }
    record(total);
    auto const leftover_cross = inner_cross - total;
    auto const line_step = _spread(x.line_align, x.line_gap, leftover_cross, _lines.size());
    auto cross_cursor = (cross == 0 ? origin.x : origin.y) + _align_offset(x.line_align, leftover_cross);
    for (std::size_t l = 0; l < _lines.size(); ++l) {
      auto const [first, last] = _lines[l];
      auto used = gap * static_cast<float>(last - first - 1U);
      for (auto i = first; i < last; ++i) {
        used += _wrap_main[i] + _margin_sum(_ext_of<E>(nodes[static_cast<std::size_t>(_flow[i])]), main);
      }
      auto const leftover = inner_main - used;
      auto const step_gap = _spread(parent.spec.justify, gap, leftover, last - first);
      auto cursor = (main == 0 ? origin.x : origin.y) + _align_offset(parent.spec.justify, leftover);
      for (auto i = first; i < last; ++i) {
        auto& child = nodes[static_cast<std::size_t>(_flow[i])];
        auto const* const cx = _ext_of<E>(child);
        auto const main_pos = cursor + _margin_lead(cx, main);
        auto const cross_pos =
          cross_cursor + _margin_lead(cx, cross) +
          _align_offset(parent.spec.align_items, _line_cross[l] - _wrap_cross[i] - _margin_sum(cx, cross));
        child.target = main == 0 ? rect{main_pos, cross_pos, _wrap_main[i], _wrap_cross[i]}
                                 : rect{cross_pos, main_pos, _wrap_cross[i], _wrap_main[i]};
        cursor += _wrap_main[i] + _margin_sum(cx, main) + step_gap;
      }
      cross_cursor += _line_cross[l] + line_step;
    }
  }

  // Grid ---------------------------------------------------------------------------

  static std::size_t _track_count(layout_ext const& x, int a) noexcept;

  sizing _track_spec(layout_ext const& x, int a, std::size_t t) const noexcept;

  // Puts the flow children in cells, row by row.
  template <bool E>
  void _grid_collect(std::span<layout_node> nodes, layout_node const& grid, layout_ext const& x) {
    _flow.clear();
    _cells.clear();
    _occupied.clear();
    auto const columns = _track_count(x, 0);
    std::size_t row = 0;
    std::size_t col = 0;
    _grid_rows = x.rows_count;
    for (auto c = grid.first_child; c != no_node;) {
      auto const& child = nodes[static_cast<std::size_t>(c)];
      auto const index = c;
      c = child.next_sibling;
      if (child.floating) {
        continue;
      }
      auto const* const cx = _ext_of<E>(child);
      auto const cs = cx == nullptr ? 1U
                                    : std::min<std::size_t>(columns, static_cast<std::size_t>(
                                                                       std::max(1, cx->column_span)));
      auto const rs = cx == nullptr ? 1U
                                    : std::min<std::size_t>(1024U, static_cast<std::size_t>(
                                                                     std::max(1, cx->row_span)));
      for (;;) {
        if (col + cs > columns) {
          col = 0;
          ++row;
        }
        if (_occupied.size() < (row + rs) * columns) {
          _occupied.resize((row + rs) * columns, 0);
        }
        auto free = true;
        for (std::size_t r = 0; r < rs && free; ++r) {
          for (std::size_t k = 0; k < cs; ++k) {
            if (_occupied[(row + r) * columns + col + k] != 0) {
              free = false;
              break;
            }
          }
        }
        if (free) {
          break;
        }
        ++col;
      }
      for (std::size_t r = 0; r < rs; ++r) {
        for (std::size_t k = 0; k < cs; ++k) {
          _occupied[(row + r) * columns + col + k] = 1;
        }
      }
      _flow.push_back(index);
      _cells.push_back({row, col, cs, rs});
      _grid_rows = std::max(_grid_rows, row + rs);
      col += cs;
    }
  }

  static float _track_base(sizing const& s, float content, float avail) noexcept;

  // Sizes of the tracks on axis a in _col_size or _row_size. `avail` < 0:
  // the size of the grid is not known (fit size).
  template <bool E>
  void _grid_tracks(std::span<layout_node> nodes, layout_node const& grid, layout_ext const& x,
                    int a, float avail) {
    auto& size = a == 0 ? _col_size : _row_size;
    auto const count = a == 0 ? _track_count(x, 0) : _grid_rows;
    auto const gap = a == 0 ? grid.spec.gap : x.line_gap;
    _content.assign(count, 0.0F);
    auto const base_of = [&](std::size_t t) {
      return _track_base(_track_spec(x, a, t), _content[t], avail);
    };
    auto const first_of = [a](_cell const& cell) { return a == 0 ? cell.col : cell.row; };
    auto const span_of = [a](_cell const& cell) { return a == 0 ? cell.cs : cell.rs; };
    for (std::size_t k = 0; k < _flow.size(); ++k) {
      if (span_of(_cells[k]) == 1U) {
        auto const& child = nodes[static_cast<std::size_t>(_flow[k])];
        auto const* const cx = _ext_of<E>(child);
        auto& slot = _content[first_of(_cells[k])];
        slot = std::max(slot, _contribution(child, cx, a) + _margin_sum(cx, a));
      }
    }
    for (std::size_t k = 0; k < _flow.size(); ++k) {
      auto const span = span_of(_cells[k]);
      if (span == 1U) {
        continue;
      }
      auto const& child = nodes[static_cast<std::size_t>(_flow[k])];
      auto const* const cx = _ext_of<E>(child);
      auto const need = _contribution(child, cx, a) + _margin_sum(cx, a);
      auto const first = first_of(_cells[k]);
      auto have = gap * static_cast<float>(span - 1U);
      auto flexible = 0U;
      for (auto t = first; t < first + span; ++t) {
        have += base_of(t);
        auto const kind = _track_spec(x, a, t).kind;
        flexible += (kind == size_kind::fit || kind == size_kind::grow) ? 1U : 0U;
      }
      if (need > have && flexible > 0U) {
        auto const share = (need - have) / static_cast<float>(flexible);
        for (auto t = first; t < first + span; ++t) {
          auto const kind = _track_spec(x, a, t).kind;
          if (kind == size_kind::fit || kind == size_kind::grow) {
            _content[t] += share;
          }
        }
      }
    }
    size.assign(count, 0.0F);
    _items.clear();
    auto fixed = 0.0F;
    auto weights = 0.0F;
    for (std::size_t t = 0; t < count; ++t) {
      auto const s = _track_spec(x, a, t);
      if (s.kind == size_kind::grow && avail >= 0.0F) {
        auto const weight = std::max(0.0F, s.value);
        weights += weight;
        _items.push_back({weight, base_of(t), s.max, static_cast<std::int32_t>(t)});
      } else {
        size[t] = base_of(t);
        fixed += size[t];
      }
    }
    if (!_items.empty()) {
      _distribute(_items, avail - fixed - gap * static_cast<float>(std::max<std::size_t>(1U, count) - 1U), weights,
                  [&](_item const& item, float value) {
                    size[static_cast<std::size_t>(item.node)] = value;
                  });
    }
  }

  template <bool E>
  void _place_grid(std::span<layout_node> nodes, layout_node const& parent, layout_ext const& x,
                   vec2 origin, vec2 inner) {
    for (auto c = parent.first_child; c != no_node;) {
      auto& child = nodes[static_cast<std::size_t>(c)];
      c = child.next_sibling;
      if (child.floating) {
        _place_floating<E>(child, origin, inner);
      }
    }
    _grid_collect<E>(nodes, parent, x);
    _grid_tracks<E>(nodes, parent, x, 0, inner.x);
    _grid_tracks<E>(nodes, parent, x, 1, inner.y);
    auto const prefix = [](std::vector<float> const& sizes, float gap, std::vector<float>& out) {
      out.resize(sizes.size());
      auto at = 0.0F;
      for (std::size_t t = 0; t < sizes.size(); ++t) {
        out[t] = at;
        at += sizes[t] + gap;
      }
    };
    prefix(_col_size, parent.spec.gap, _col_pos);
    prefix(_row_size, x.line_gap, _row_pos);
    for (std::size_t k = 0; k < _flow.size(); ++k) {
      auto& child = nodes[static_cast<std::size_t>(_flow[k])];
      auto const& cell = _cells[k];
      auto const last_col = cell.col + cell.cs - 1U;
      auto const last_row = cell.row + cell.rs - 1U;
      auto const w = _col_pos[last_col] + _col_size[last_col] - _col_pos[cell.col];
      auto const h = _row_pos[last_row] + _row_size[last_row] - _row_pos[cell.row];
      _place_in_box<E>(child, {origin.x + _col_pos[cell.col], origin.y + _row_pos[cell.row]}, {w, h},
                       parent.spec.justify, parent.spec.align_items);
    }
  }

  // While the children are placed, target.w and target.h hold the size.
  static float& _at_target_size(layout_node& n, int a) noexcept;
  static float _at_target_size(layout_node const& n, int a) noexcept;

  // Flexbox free space distribution (base size 0). Each item has a weight and
  // limits; `store(item, size)` is called once for each.
  template <typename store_fn>
  void _distribute(std::vector<_item> const& items, float space, float weight_total,
                   store_fn&& store) {
    _frozen.assign(items.size(), 0);
    auto open = items.size();
    auto frozen_total = 0.0F;
    auto weight = weight_total;
    while (open > 0U) {
      auto const remaining = space - frozen_total;
      if (!(weight > 0.0F)) {
        for (std::size_t k = 0; k < items.size(); ++k) {
          if (_frozen[k] == 0) {
            store(items[k], items[k].lo);
            _frozen[k] = 1;
          }
        }
        return;
      }
      // remaining * (w / total), not (remaining / total) * w: the rate overflows for a tiny total
      auto const total = weight;
      auto violation = 0.0F;
      for (std::size_t k = 0; k < items.size(); ++k) {
        if (_frozen[k] == 0) {
          auto const& item = items[k];
          auto const proposed = remaining * (item.weight / total);
          violation += _limit(proposed, item.lo, item.hi) - proposed;
        }
      }
      auto froze_any = false;
      for (std::size_t k = 0; k < items.size(); ++k) {
        if (_frozen[k] != 0) {
          continue;
        }
        auto const& item = items[k];
        auto const proposed = remaining * (item.weight / total);
        auto const freeze = violation > 0.0F ? proposed < item.lo
                            : violation < 0.0F ? proposed > item.hi
                                               : true;
        if (freeze) {
          auto const size = _limit(proposed, item.lo, item.hi);
          store(item, size);
          _frozen[k] = 1;
          frozen_total += size;
          weight -= item.weight;
          froze_any = true;
          --open;
        }
      }
      if (froze_any && open > 0U) {
        // Recompute the weight sum: no rounding drift from the subtractions.
        weight = 0.0F;
        for (std::size_t k = 0; k < items.size(); ++k) {
          if (_frozen[k] == 0) {
            weight += items[k].weight;
          }
        }
      }
    }
  }

  layout_ext* _ext_data{nullptr};
  std::uint32_t _ext_count{0};
  sizing const* _tracks{nullptr};
  std::size_t _tracks_count{0};
  std::size_t _wraps{0};
  bool _hint_changed{false};
  std::size_t _grid_rows{0};
  std::vector<std::int32_t> _flow;
  std::vector<std::int32_t> _follow;
  std::vector<_item> _items;
  std::vector<_item> _shrinkers;
  std::vector<char> _frozen;
  std::vector<_cell> _cells;
  std::vector<char> _occupied;
  std::vector<float> _content;
  std::vector<float> _col_size;
  std::vector<float> _row_size;
  std::vector<float> _col_pos;
  std::vector<float> _row_pos;
  std::vector<float> _wrap_main;
  std::vector<float> _wrap_cross;
  std::vector<char> _wrap_grow;
  std::vector<float> _line_cross;
  std::vector<std::pair<std::size_t, std::size_t>> _lines;
};

#ifdef MM_UI_BODIES
MM_UI_INLINE auto layout_solver::natural_size(layout_node const& n, layout_aux const* aux) noexcept -> vec2 {
  layout_ext const* x = nullptr;
  if (aux != nullptr && static_cast<std::uint32_t>(n.ext) < aux->ext.size()) {
    x = &aux->ext[static_cast<std::size_t>(n.ext)];
  }
  return {_natural(n, x, 0), _natural(n, x, 1)};
}

MM_UI_INLINE void layout_solver::solve(
    std::span<layout_node> nodes,
    rect root_area,
    float scale,
    layout_aux* aux) {
  if (scale > 0.0F) {
    solve(nodes, root_area, scale_from_float(scale), aux);
  } else {
    _solve(nodes, root_area, 0.0F, 1.0F, true, false, aux);
  }
}

MM_UI_INLINE void layout_solver::solve(
    std::span<layout_node> nodes,
    rect root_area,
    scale_factor scale,
    layout_aux* aux) {
  _solve(nodes, root_area, static_cast<float>(scale.numerator),
         static_cast<float>(scale.denominator), scale.denominator == 1, true, aux);
}

MM_UI_INLINE void layout_solver::_solve(
    std::span<layout_node> nodes,
    rect root_area,
    float num,
    float den,
    bool integer,
    bool snap,
    layout_aux* aux) {
  if (nodes.empty()) {
    return;
  }
  _ext_data = aux != nullptr ? aux->ext.data() : nullptr;
  _ext_count = aux != nullptr ? static_cast<std::uint32_t>(aux->ext.size()) : 0U;
  _tracks = aux != nullptr ? aux->tracks.data() : nullptr;
  _tracks_count = aux != nullptr ? aux->tracks.size() : 0U;
  _wraps = 0;
  for (std::uint32_t k = 0; k < _ext_count; ++k) {
    _ext_data[k].wrap_hint = -1.0F;
  }
  if (_ext_count == 0U) {
    _run<false>(nodes, root_area, num, den, integer, snap);
  } else {
    _run<true>(nodes, root_area, num, den, integer, snap);
  }
}

MM_UI_INLINE float& layout_solver::_at(vec2& v, int a) noexcept { return a == 0 ? v.x : v.y; }

MM_UI_INLINE float layout_solver::_at(vec2 const& v, int a) noexcept { return a == 0 ? v.x : v.y; }

MM_UI_INLINE auto layout_solver::_spec(layout_spec const& s, int a) noexcept -> sizing const& {
  return a == 0 ? s.width : s.height;
}

MM_UI_INLINE float layout_solver::_limit(float v, float lo, float hi) noexcept {
  return std::max(lo, std::min(v, hi));
}

MM_UI_INLINE int layout_solver::_main_axis(axis d) noexcept { return d == axis::row ? 0 : 1; }

MM_UI_INLINE float layout_solver::_margin_sum(layout_ext const* x, int a) noexcept {
  return x == nullptr ? 0.0F : (a == 0 ? x->margin.horizontal() : x->margin.vertical());
}

MM_UI_INLINE float layout_solver::_margin_lead(layout_ext const* x, int a) noexcept {
  return x == nullptr ? 0.0F : (a == 0 ? x->margin.left : x->margin.top);
}

MM_UI_INLINE bool layout_solver::_wraps_here(layout_node const& n, layout_ext const* x) noexcept {
  return x != nullptr && x->wrap && !x->grid && n.spec.direction != axis::stack;
}

MM_UI_INLINE bool layout_solver::_follows(layout_ext const* x, int a) noexcept {
  return x != nullptr && x->aspect > 0.0F && a == (x->follow == aspect_follow::height ? 1 : 0);
}

MM_UI_INLINE float layout_solver::_ratio(layout_ext const& x, int follower) noexcept {
  auto const r = _limit(x.aspect, 1.0e-6F, 1.0e6F);
  return follower == 1 ? 1.0F / r : r;
}

MM_UI_INLINE float layout_solver::_follow_size(
    float leader,
    layout_ext const& x,
    sizing const& s,
    int follower) noexcept {
  return _limit(std::min(leader * _ratio(x, follower), 1.0e30F), s.min, s.max);
}

MM_UI_INLINE float layout_solver::_grow_min(layout_node const& n, layout_ext const* x, int a) noexcept {
  auto const& s = _spec(n.spec, a);
  auto base = _at(n.fit_size, a);
  if (x != nullptr && _wraps_here(n, x) && a == _main_axis(n.spec.direction)) {
    base = _at(x->min_size, a);
  }
  return std::min(s.max, std::max(s.min, base));
}

MM_UI_INLINE float layout_solver::_natural(layout_node const& n, layout_ext const* x, int a) noexcept {
  auto const& s = _spec(n.spec, a);
  if (_follows(x, a)) {
    return _follow_size(_natural(n, x, 1 - a), *x, s, a);
  }
  switch (s.kind) {
    case size_kind::px:
      return _limit(s.value, s.min, s.max);
    case size_kind::fit:
    case size_kind::percent:
      return _limit(_at(n.fit_size, a), s.min, s.max);
    case size_kind::grow:
      return _grow_min(n, x, a);
  }
  return 0.0F;
}

MM_UI_INLINE float layout_solver::_plain_contribution(
    layout_node const& n,
    layout_ext const* x,
    int a) noexcept {
  auto const& s = _spec(n.spec, a);
  switch (s.kind) {
    case size_kind::px:
      return _limit(s.value, s.min, s.max);
    case size_kind::fit:
      return _limit(_at(n.fit_size, a), s.min, s.max);
    case size_kind::grow:
      return _grow_min(n, x, a);
    case size_kind::percent:
      return 0.0F;
  }
  return 0.0F;
}

MM_UI_INLINE float layout_solver::_contribution(layout_node const& n, layout_ext const* x, int a) noexcept {
  if (_follows(x, a)) {
    return _follow_size(_plain_contribution(n, x, 1 - a), *x, _spec(n.spec, a), a);
  }
  return _plain_contribution(n, x, a);
}

MM_UI_INLINE float layout_solver::_resolve(
    layout_node const& n,
    layout_ext const* x,
    int a,
    float inner) noexcept {
  auto const& s = _spec(n.spec, a);
  switch (s.kind) {
    case size_kind::px:
      return _limit(s.value, s.min, s.max);
    case size_kind::fit:
      return _limit(_at(n.fit_size, a), s.min, s.max);
    case size_kind::grow:
      return _limit(inner, _grow_min(n, x, a), s.max);
    case size_kind::percent:
      return _limit(s.value * inner, s.min, s.max);
  }
  return 0.0F;
}

MM_UI_INLINE auto layout_solver::_resolve_xy(
    layout_node const& n,
    layout_ext const* x,
    vec2 inner) noexcept -> vec2 {
  if (x == nullptr || !(x->aspect > 0.0F)) {
    return {_resolve(n, x, 0, inner.x), _resolve(n, x, 1, inner.y)};
  }
  auto const follower = x->follow == aspect_follow::height ? 1 : 0;
  auto const leader = 1 - follower;
  vec2 size;
  _at(size, leader) = _resolve(n, x, leader, _at(inner, leader));
  _at(size, follower) = _follow_size(_at(size, leader), *x, _spec(n.spec, follower), follower);
  return size;
}

MM_UI_INLINE float layout_solver::_align_offset(alignment mode, float free_space) noexcept {
  switch (mode) {
    case alignment::center:
      return std::max(0.0F, free_space) * 0.5F;
    case alignment::end:
      return std::max(0.0F, free_space);
    case alignment::start:
    case alignment::space_between:
      return 0.0F;
  }
  return 0.0F;
}

MM_UI_INLINE float layout_solver::_spread(
    alignment mode,
    float gap,
    float leftover,
    std::size_t items) noexcept {
  if (mode == alignment::space_between && items > 1U && leftover > 0.0F) {
    return gap + leftover / static_cast<float>(items - 1U);
  }
  return gap;
}

MM_UI_INLINE std::size_t layout_solver::_track_count(layout_ext const& x, int a) noexcept {
  return a == 0 ? std::max<std::size_t>(1U, x.columns_count) : x.rows_count;
}

MM_UI_INLINE auto layout_solver::_track_spec(
    layout_ext const& x,
    int a,
    std::size_t t) const noexcept -> sizing {
  auto const count = a == 0 ? x.columns_count : x.rows_count;
  auto const first = a == 0 ? x.columns_first : x.rows_first;
  if (t < count && static_cast<std::size_t>(first) + t < _tracks_count) {
    return _tracks[static_cast<std::size_t>(first) + t];
  }
  return a == 0 ? grow() : x.auto_row;
}

MM_UI_INLINE float layout_solver::_track_base(sizing const& s, float content, float avail) noexcept {
  switch (s.kind) {
    case size_kind::px:
      return _limit(s.value, s.min, s.max);
    case size_kind::fit:
      return _limit(content, s.min, s.max);
    case size_kind::grow:
      return std::min(s.max, std::max(s.min, content));
    case size_kind::percent:
      return avail < 0.0F ? 0.0F : _limit(s.value * avail, s.min, s.max);
  }
  return 0.0F;
}

MM_UI_INLINE float& layout_solver::_at_target_size(layout_node& n, int a) noexcept {
  return a == 0 ? n.target.w : n.target.h;
}

MM_UI_INLINE float layout_solver::_at_target_size(layout_node const& n, int a) noexcept {
  return a == 0 ? n.target.w : n.target.h;
}
#endif

}  // namespace mm::ui

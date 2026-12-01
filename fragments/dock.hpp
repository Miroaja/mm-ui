#pragma once

// The dock tree, with no context and no drawing: pure data and geometry, so it
// can be tested and fuzzed alone. A tree has split nodes (a direction, and the
// share of the first child) and tab nodes (an ordered list of panels, one of
// them active). Panels are ids; the tree does not know what they are.
//
// It is for one space (one window). It does not assume that: a tree is a value
// that can be moved, saved and loaded, so a space that crosses windows can use
// the same tree later and only change who asks for the layout.
//
// Floating groups: next to the root the tree has a list of floating groups.
// A floating group is one tab node (no splits) with a rectangle in the space
// (relative to its corner). The list is the stacking order, the last is on
// top. A panel is in the main tree or in one floating group, once.
//
// Invariants (checked by `valid()`): no tab node is empty, every split has two
// children, a panel is in the tree once, `active` is inside the list, a
// ratio is in [min_ratio, 1 - min_ratio], and a floating group has a finite
// rectangle.

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "math.hpp"

namespace mm::ui::dock {

using panel_id = std::uint64_t;  // 0 is not a panel

// `row`: the two children are side by side (the divider is vertical).
enum class direction : std::uint8_t { row, column };

// Where a dragged panel goes on a group: the middle makes a tab, an edge makes
// a split with the new panel on that side.
enum class zone : std::uint8_t { none, center, left, right, top, bottom };

inline constexpr float min_ratio = 0.02F;

struct node {
  std::uint32_t id{0};
  bool split{false};
  direction dir{direction::row};
  float ratio{0.5F};  // split: the share of the first child, of what is left after the divider
  std::unique_ptr<node> first;
  std::unique_ptr<node> second;
  std::vector<panel_id> panels;  // tabs
  std::size_t active{0};         // tabs
};

struct layout_options {
  float divider{6.0F};   // thickness of the bar between two children
  float min_size{64.0F}; // a child is not smaller than this, if the space allows it
  vec2 float_min{96.0F, 64.0F};  // a floating group is not smaller than this, if the space allows it
};

// A tab node as placed: the rectangle holds the tab bar and the body.
struct group_box {
  std::uint32_t node{0};
  rect area;
  std::vector<panel_id> panels;
  std::size_t active{0};
  bool floating{false};  // a floating group (after all the groups of the main tree, bottom to top)
};

// A divider as placed. `first` is the size of the first child along the
// direction, `low` and `high` its limits, and `available` the room that the
// two children share (the extent without the divider): ratio = first / available.
struct divider_box {
  std::uint32_t split{0};
  direction dir{direction::row};
  rect area;
  rect span;  // the whole split node
  float first{0.0F};
  float low{0.0F};
  float high{0.0F};
  float available{0.0F};
};

struct layout_result {
  std::vector<group_box> groups;
  std::vector<divider_box> dividers;
  void clear();
  // The groups of the main tree.
  [[nodiscard]] std::size_t main_count() const noexcept;
};

#ifdef MM_UI_BODIES
MM_UI_INLINE void layout_result::clear() {
  groups.clear();
  dividers.clear();
}

MM_UI_INLINE std::size_t layout_result::main_count() const noexcept {
  return static_cast<std::size_t>(std::count_if(groups.begin(), groups.end(), [](group_box const& g) { return !g.floating; }));
}
#endif

// How calm the drop targets are. A pane over a space does nothing until the
// pointer has stayed on one target for `dwell` seconds; the edge strips are
// thin (a share of the group, between two limits in units) and the middle of
// the group is the rest. `hysteresis` is how far past the border of the target
// that it holds the pointer must go to leave it.
struct drop_options {
  float edge_fraction{0.18F};
  float min_edge{28.0F};
  float max_edge{56.0F};
  float dwell{0.12F};
  float hysteresis{4.0F};
};

// Targets on the outer edge of the whole space (they split the root). Own thin
// strip along the space; only with two groups or more, where it differs from
// the edge of a group. Same dwell as the others.
struct outer_drop_options {
  float strip{12.0F};
};

// Geometry of the drop targets of one group (pure functions of a rectangle).
// The middle of the group is `center`; outside it the nearest edge decides.
// This form is the eager one (no strips in units, no hysteresis).
[[nodiscard]] MM_UI_INLINE zone zone_at(rect group, vec2 p, float edge = 0.25F) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE zone zone_at(rect group, vec2 p, float edge) noexcept {
  if (!(group.w > 0.0F) || !(group.h > 0.0F) || !group.contains(p)) {
    return zone::none;
  }
  auto const u = (p.x - group.x) / group.w - 0.5F;
  auto const v = (p.y - group.y) / group.h - 0.5F;
  auto const inner = 0.5F - edge;
  if (std::abs(u) <= inner && std::abs(v) <= inner) {
    return zone::center;
  }
  if (std::abs(u) > std::abs(v)) {
    return u < 0.0F ? zone::left : zone::right;
  }
  return v < 0.0F ? zone::top : zone::bottom;
}
#endif

// The thickness of an edge strip along `extent`: a share of it between the
// limits, and never more than a third (so the middle stays).
[[nodiscard]] MM_UI_INLINE float edge_strip(drop_options const& o, float extent) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE float edge_strip(drop_options const& o, float extent) noexcept {
  auto const high = std::max(o.min_edge, o.max_edge);
  return std::min(std::clamp(o.edge_fraction * extent, std::min(o.min_edge, high), high), extent / 3.0F);
}
#endif

// The calm form. `bar` is the height of the tab bar at the top of the group.
// Only over it the zone is `center` (a tab); in the body it is an edge strip
// (a split) or none. `held` is the zone the pointer was in (or none): it keeps
// the pointer while the pointer is within `hysteresis` of its border.
[[nodiscard]] MM_UI_INLINE zone zone_at(rect group, vec2 p, drop_options const& o, float bar = 0.0F,
                                  zone held = zone::none) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE zone zone_at(rect group, vec2 p, drop_options const& o, float bar, zone held) noexcept {
  if (!(group.w > 0.0F) || !(group.h > 0.0F) || !group.contains(p)) {
    return zone::none;
  }
  auto const bar_h = std::clamp(std::isfinite(bar) ? bar : 0.0F, 0.0F, group.h);
  auto const body = rect{group.x, group.y + bar_h, group.w, group.h - bar_h};
  auto const hold = std::max(0.0F, o.hysteresis);
  if (p.y < body.y + (held == zone::center ? hold : 0.0F) || !(body.h > 0.0F)) {
    return zone::center;
  }
  auto const sx = edge_strip(o, body.w);
  auto const sy = edge_strip(o, body.h);
  struct side {
    zone where;
    float depth;
    float limit;
  };
  side const sides[4] = {{zone::left, p.x - body.x, sx},
                         {zone::right, body.x + body.w - p.x, sx},
                         {zone::top, p.y - body.y, sy},
                         {zone::bottom, body.y + body.h - p.y, sy}};
  auto best = zone::none;
  auto best_depth = 1.0e30F;
  for (auto const& s : sides) {
    auto limit = s.limit;
    auto depth = s.depth;
    if (held == s.where) {
      limit += hold;
      depth -= hold;
    }
    if (depth < limit && depth < best_depth) {
      best = s.where;
      best_depth = depth;
    }
  }
  return best;
}
#endif

// What the panel would take if it were dropped there.
[[nodiscard]] MM_UI_INLINE rect zone_rect(rect group, zone where) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE rect zone_rect(rect group, zone where) noexcept {
  switch (where) {
    case zone::left: return {group.x, group.y, group.w * 0.5F, group.h};
    case zone::right: return {group.x + group.w * 0.5F, group.y, group.w * 0.5F, group.h};
    case zone::top: return {group.x, group.y, group.w, group.h * 0.5F};
    case zone::bottom: return {group.x, group.y + group.h * 0.5F, group.w, group.h * 0.5F};
    case zone::center: return group;
    case zone::none: break;
  }
  return {};
}
#endif

// A drop: on the group that has `anchor` as its active panel. In an empty
// space the whole space is the target (anchor 0). An outer target has anchor 0
// and node 0 with an edge zone (the space is the group).
struct drop_target {
  panel_id anchor{0};
  zone where{zone::none};
  rect group;
  std::uint32_t node{0};
};

[[nodiscard]] MM_UI_INLINE bool same_target(drop_target const& a, drop_target const& b) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE bool same_target(drop_target const& a, drop_target const& b) noexcept {
  return a.anchor == b.anchor && a.where == b.where && a.node == b.node;
}
#endif

namespace detail {

// The first group under the point decides, with the zone that `zone_in` gives
// for it. No group at all: the whole space is the target.
template <typename zone_function>
[[nodiscard]] inline drop_target find_group_drop(layout_result const& layout, rect space, vec2 p,
                                                 zone_function&& zone_in) noexcept {
  // A floating group is over the groups of the main tree: from the top down.
  // It only takes tabs (the middle, anywhere in it).
  for (auto it = layout.groups.rbegin(); it != layout.groups.rend(); ++it) {
    if (it->floating && it->area.contains(p) && !it->panels.empty()) {
      return {it->panels[std::min(it->active, it->panels.size() - 1U)], zone::center, it->area, it->node};
    }
  }
  auto any_main = false;
  for (auto const& group : layout.groups) {
    if (group.floating) {
      continue;
    }
    any_main = true;
    if (!group.area.contains(p) || group.panels.empty()) {
      continue;
    }
    auto const where = zone_in(group);
    if (where == zone::none) {
      return {};
    }
    return {group.panels[std::min(group.active, group.panels.size() - 1U)], where, group.area, group.node};
  }
  if (!any_main && space.contains(p)) {
    return {0U, zone::center, space, 0U};
  }
  return {};
}

}  // namespace detail

[[nodiscard]] MM_UI_INLINE drop_target find_drop(layout_result const& layout, rect space, vec2 p) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE drop_target find_drop(layout_result const& layout, rect space, vec2 p) noexcept {
  return detail::find_group_drop(layout, space, p, [p](group_box const& group) { return zone_at(group.area, p); });
}
#endif

// The calm form: `held` is the target of the last call (hysteresis), `outer`
// adds the strips along the space (null: none).
[[nodiscard]] MM_UI_INLINE drop_target find_drop(layout_result const& layout, rect space, vec2 p, drop_options const& o,
                                           float bar, drop_target const& held = {},
                                           outer_drop_options const* outer = nullptr) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE drop_target find_drop(
    layout_result const& layout,
    rect space,
    vec2 p,
    drop_options const& o,
    float bar,
    drop_target const& held,
    outer_drop_options const* outer) noexcept {
  if (outer != nullptr && layout.main_count() >= 2U && space.contains(p)) {
    auto const strip = std::min(std::max(0.0F, outer->strip), std::min(space.w, space.h) * 0.25F);
    auto const sticky = held.node == 0U && held.anchor == 0U && held.where != zone::none && held.where != zone::center;
    struct side {
      zone where;
      float depth;
    };
    side const sides[4] = {{zone::left, p.x - space.x},
                           {zone::right, space.x + space.w - p.x},
                           {zone::top, p.y - space.y},
                           {zone::bottom, space.y + space.h - p.y}};
    auto best = zone::none;
    auto best_depth = 1.0e30F;
    for (auto const& s : sides) {
      auto const limit = strip + (sticky && held.where == s.where ? std::max(0.0F, o.hysteresis) : 0.0F);
      if (s.depth < limit && s.depth < best_depth) {
        best = s.where;
        best_depth = s.depth;
      }
    }
    if (best != zone::none) {
      return {0U, best, space, 0U};
    }
  }
  return detail::find_group_drop(layout, space, p, [&](group_box const& group) {
    auto const sticky = held.node == group.node && held.node != 0U ? held.where : zone::none;
    return zone_at(group.area, p, o, bar, sticky);
  });
}
#endif

class tree {
public:
  tree() = default;
  tree(tree&&) noexcept = default;
  tree& operator=(tree&&) noexcept = default;
  tree(tree const&) = delete;
  tree& operator=(tree const&) = delete;

  // No panel at all (the main tree and the floating groups).
  [[nodiscard]] bool empty() const noexcept;
  [[nodiscard]] node const* root() const noexcept { return _root.get(); }
  [[nodiscard]] bool contains(panel_id panel) const noexcept { return _locate(panel) != nullptr; }
  [[nodiscard]] std::size_t panel_count() const noexcept;
  // Panels in order of the tree (left to right, top to bottom), then the
  // floating groups from the bottom up.
  [[nodiscard]] std::vector<panel_id> panels() const;
  [[nodiscard]] bool is_active(panel_id panel) const noexcept;
  // The panels of the group that has `panel`, in tab order (empty: not docked).
  [[nodiscard]] std::vector<panel_id> group_of(panel_id panel) const;

  void clear() noexcept;

  // Floating groups ---------------------------------------------------------------

  // The number of floating groups, and the one at `index` (0 is the bottom):
  // its rectangle (relative to the corner of the space) and its tab node.
  [[nodiscard]] std::size_t float_count() const noexcept { return _floats.size(); }
  [[nodiscard]] rect float_area_at(std::size_t index) const noexcept;
  [[nodiscard]] node const* float_node_at(std::size_t index) const noexcept;
  // The id of the floating group that has `panel` (0: it is not in one).
  [[nodiscard]] std::uint32_t float_of(panel_id panel) const noexcept;
  [[nodiscard]] std::optional<rect> float_area(std::uint32_t id) const noexcept;

  // Takes `panel` out of the tree and puts it in a new floating group on top,
  // at `area` (relative to the corner of the space). False: nothing changed
  // (bad panel or rectangle, or the panel is alone in a floating group: its
  // rectangle is set then).
  bool float_panel(panel_id panel, rect area);
  // Sets the rectangle of a floating group (finite numbers only).
  bool set_float_area(std::uint32_t id, rect area) noexcept;
  // Puts a floating group on top.
  bool raise_float(std::uint32_t id);
  // For the loader: a floating group as a tab node and a rectangle.
  void add_float(rect area, std::unique_ptr<node> group);

  // Makes `panel` the active tab of its group.
  bool set_active(panel_id panel) noexcept;

  // Moves a tab inside its group (index past the end: last).
  bool move_tab(panel_id panel, std::size_t index);

  // Takes a panel out. A group left empty goes away, and its parent split is
  // replaced by the other child.
  bool remove(panel_id panel) {
    return _remove_any(panel);
  }

  // Docks `panel` (taking it from where it is) on the group that holds
  // `anchor`: `center` adds a tab and makes it active, an edge splits the
  // group in two halves with the panel on that side. Anchor 0 is the whole
  // tree (an edge splits the root, the middle tabs into the first group).
  // An empty tree takes the panel as its only tab. False: nothing changed
  // (the panel is the anchor, the anchor is unknown, zone none).
  bool dock(panel_id panel, panel_id anchor, zone where);

  bool dock(panel_id panel, drop_target const& target);

  // The share of the first child of a split (clamped). `id` is a split's id.
  bool set_ratio(std::uint32_t split_id, float ratio) noexcept;
  // The same from sizes: the first child is `first` of the `available` room.
  bool set_first_size(std::uint32_t split_id, float first, float available) noexcept;
  [[nodiscard]] std::optional<float> ratio_of(std::uint32_t split_id) const noexcept;

  // Removes every panel that `keep` refuses. Returns how many went.
  template <typename predicate>
  std::size_t retain(predicate&& keep) {
    auto removed = std::size_t{0};
    for (auto const panel : panels()) {
      if (!keep(panel)) {
        removed += _remove_any(panel) ? 1U : 0U;
      }
    }
    return removed;
  }

  // Places the tree in `area`. The result is a value: it does not point into
  // the tree, so a change of the tree does not invalidate it.
  void layout(rect area, layout_options const& options, layout_result& out) const;

  // Structure check, for tests and the fuzz.
  [[nodiscard]] bool valid() const;

  // Builds a tab node (for the loader). Takes ownership.
  [[nodiscard]] std::unique_ptr<node> make_tabs(std::vector<panel_id> list, std::size_t active);
  [[nodiscard]] std::unique_ptr<node> make_split(direction dir, float ratio, std::unique_ptr<node> first,
                                                 std::unique_ptr<node> second);
  void set_root(std::unique_ptr<node> root) noexcept { _root = std::move(root); }

private:
  struct float_entry {
    rect area;
    std::unique_ptr<node> group;
  };
  std::unique_ptr<node> _root;
  std::vector<float_entry> _floats;
  std::uint32_t _next_id{1};

  [[nodiscard]] static bool _finite(rect r) noexcept;

  // The tab node that has `panel`, in the main tree or in a floating group.
  [[nodiscard]] node* _locate(panel_id panel) noexcept;
  [[nodiscard]] node const* _locate(panel_id panel) const noexcept;
  // The floating group that has `panel` as a tab.
  [[nodiscard]] node* _float_group(panel_id panel) noexcept;

  // Takes a panel out of the main tree or a floating group; a group left
  // empty goes away.
  bool _remove_any(panel_id panel);

  [[nodiscard]] std::unique_ptr<node> _make_tabs(panel_id panel);

  [[nodiscard]] static node* _find(node* n, panel_id panel) noexcept;
  [[nodiscard]] static node const* _find(node const* n, panel_id panel) noexcept;

  [[nodiscard]] static node* _first_group(node* n) noexcept;

  [[nodiscard]] static std::unique_ptr<node>* _slot_of(std::unique_ptr<node>& slot, panel_id panel) noexcept;

  [[nodiscard]] static node* _split_by_id(node* n, std::uint32_t id) noexcept;

  // Calls `visit` on every tab node, first child before second.
  template <typename function>
  static void _for_groups(node const* n, function&& visit) {
    if (n == nullptr) {
      return;
    }
    if (n->split) {
      _for_groups(n->first.get(), visit);
      _for_groups(n->second.get(), visit);
    } else {
      visit(*n);
    }
  }

  static bool _remove(std::unique_ptr<node>& slot, panel_id panel);

  static void _layout(node const& n, rect area, layout_options const& options, layout_result& out);

  static bool _valid(node const* n, std::vector<panel_id>& seen, std::vector<std::uint32_t>& ids);
};

#ifdef MM_UI_BODIES
MM_UI_INLINE bool tree::empty() const noexcept { return _root == nullptr && _floats.empty(); }

MM_UI_INLINE std::size_t tree::panel_count() const noexcept {
  auto n = std::size_t{0};
  _for_groups(_root.get(), [&n](node const& group) { n += group.panels.size(); });
  for (auto const& entry : _floats) {
    n += entry.group->panels.size();
  }
  return n;
}

MM_UI_INLINE auto tree::panels() const -> std::vector<panel_id> {
  std::vector<panel_id> out;
  _for_groups(_root.get(), [&out](node const& group) {
    out.insert(out.end(), group.panels.begin(), group.panels.end());
  });
  for (auto const& entry : _floats) {
    out.insert(out.end(), entry.group->panels.begin(), entry.group->panels.end());
  }
  return out;
}

MM_UI_INLINE bool tree::is_active(panel_id panel) const noexcept {
  auto const* group = _locate(panel);
  return group != nullptr && group->panels[group->active] == panel;
}

MM_UI_INLINE auto tree::group_of(panel_id panel) const -> std::vector<panel_id> {
  auto const* group = _locate(panel);
  return group != nullptr ? group->panels : std::vector<panel_id>{};
}

MM_UI_INLINE void tree::clear() noexcept {
  _root.reset();
  _floats.clear();
}

MM_UI_INLINE auto tree::float_area_at(std::size_t index) const noexcept -> rect {
  return index < _floats.size() ? _floats[index].area : rect{};
}

MM_UI_INLINE auto tree::float_node_at(std::size_t index) const noexcept -> node const* {
  return index < _floats.size() ? _floats[index].group.get() : nullptr;
}

MM_UI_INLINE std::uint32_t tree::float_of(panel_id panel) const noexcept {
  for (auto const& entry : _floats) {
    if (std::find(entry.group->panels.begin(), entry.group->panels.end(), panel) != entry.group->panels.end()) {
      return entry.group->id;
    }
  }
  return 0U;
}

MM_UI_INLINE auto tree::float_area(std::uint32_t id) const noexcept -> std::optional<rect> {
  for (auto const& entry : _floats) {
    if (entry.group->id == id) {
      return entry.area;
    }
  }
  return std::nullopt;
}

MM_UI_INLINE bool tree::float_panel(panel_id panel, rect area) {
  if (panel == 0U || !_finite(area)) {
    return false;
  }
  area.w = std::max(1.0F, area.w);
  area.h = std::max(1.0F, area.h);
  if (auto const id = float_of(panel); id != 0U) {
    for (auto& entry : _floats) {
      if (entry.group->id == id && entry.group->panels.size() == 1U) {
        entry.area = area;
        return false;
      }
    }
  }
  _remove_any(panel);
  _floats.push_back({area, make_tabs({panel}, 0U)});
  return true;
}

MM_UI_INLINE bool tree::set_float_area(std::uint32_t id, rect area) noexcept {
  if (!_finite(area)) {
    return false;
  }
  for (auto& entry : _floats) {
    if (entry.group->id == id) {
      entry.area = {area.x, area.y, std::max(1.0F, area.w), std::max(1.0F, area.h)};
      return true;
    }
  }
  return false;
}

MM_UI_INLINE bool tree::raise_float(std::uint32_t id) {
  for (auto it = _floats.begin(); it != _floats.end(); ++it) {
    if (it->group->id == id) {
      if (std::next(it) == _floats.end()) {
        return false;
      }
      std::rotate(it, std::next(it), _floats.end());
      return true;
    }
  }
  return false;
}

MM_UI_INLINE void tree::add_float(rect area, std::unique_ptr<node> group) {
  if (group != nullptr && !group->split && _finite(area)) {
    _floats.push_back({{area.x, area.y, std::max(1.0F, area.w), std::max(1.0F, area.h)}, std::move(group)});
  }
}

MM_UI_INLINE bool tree::set_active(panel_id panel) noexcept {
  auto* group = _locate(panel);
  if (group == nullptr) {
    return false;
  }
  auto const at = static_cast<std::size_t>(std::find(group->panels.begin(), group->panels.end(), panel) -
                                            group->panels.begin());
  auto const changed = group->active != at;
  group->active = at;
  return changed;
}

MM_UI_INLINE bool tree::move_tab(panel_id panel, std::size_t index) {
  auto* group = _locate(panel);
  if (group == nullptr) {
    return false;
  }
  auto& list = group->panels;
  auto const from = static_cast<std::size_t>(std::find(list.begin(), list.end(), panel) - list.begin());
  auto const to = std::min(index, list.size() - 1U);
  if (from == to) {
    return false;
  }
  auto const was_active = list[group->active];
  list.erase(list.begin() + static_cast<std::ptrdiff_t>(from));
  list.insert(list.begin() + static_cast<std::ptrdiff_t>(to), panel);
  group->active = static_cast<std::size_t>(std::find(list.begin(), list.end(), was_active) - list.begin());
  return true;
}

MM_UI_INLINE bool tree::dock(panel_id panel, panel_id anchor, zone where) {
  if (panel == 0U || where == zone::none || panel == anchor) {
    return false;
  }
  if (anchor != 0U) {
    // A floating group only takes tabs, also on an edge.
    if (auto* target = _float_group(anchor)) {
      if (_locate(panel) == target) {
        set_active(panel);
        return false;
      }
      _remove_any(panel);
      target->panels.push_back(panel);
      target->active = target->panels.size() - 1U;
      return true;
    }
  }
  if (_root == nullptr) {
    _remove_any(panel);
    _root = _make_tabs(panel);
    return true;
  }
  if (anchor != 0U && _find(_root.get(), anchor) == nullptr) {
    return false;
  }
  auto const* own = _find(_root.get(), panel);
  if (own != nullptr && anchor != 0U && _find(_root.get(), anchor) == own) {
    // Inside its own group: the middle only activates it, an edge needs a
    // second panel to split with.
    if (where == zone::center || own->panels.size() < 2U) {
      set_active(panel);
      return false;
    }
  }
  if (own != nullptr && own == _root.get() && own->panels.size() == 1U) {
    return false;  // the only panel of the tree
  }
  _remove_any(panel);
  if (_root == nullptr) {
    _root = _make_tabs(panel);
    return true;
  }
  if (where == zone::center) {
    auto* group = anchor != 0U ? _find(_root.get(), anchor) : _first_group(_root.get());
    if (group == nullptr) {
      return false;
    }
    group->panels.push_back(panel);
    group->active = group->panels.size() - 1U;
    return true;
  }
  auto* found = anchor != 0U ? _slot_of(_root, anchor) : &_root;
  if (found == nullptr) {
    return false;
  }
  auto& slot = *found;
  auto fresh = _make_tabs(panel);
  auto old = std::move(slot);
  auto parent = std::make_unique<node>();
  parent->id = _next_id++;
  parent->split = true;
  parent->dir = (where == zone::left || where == zone::right) ? direction::row : direction::column;
  parent->ratio = 0.5F;
  if (where == zone::left || where == zone::top) {
    parent->first = std::move(fresh);
    parent->second = std::move(old);
  } else {
    parent->first = std::move(old);
    parent->second = std::move(fresh);
  }
  slot = std::move(parent);
  return true;
}

MM_UI_INLINE bool tree::dock(panel_id panel, drop_target const& target) {
  return dock(panel, target.anchor, target.where);
}

MM_UI_INLINE bool tree::set_ratio(std::uint32_t split_id, float ratio) noexcept {
  auto* found = _split_by_id(_root.get(), split_id);
  if (found == nullptr || !std::isfinite(ratio)) {
    return false;
  }
  found->ratio = std::clamp(ratio, min_ratio, 1.0F - min_ratio);
  return true;
}

MM_UI_INLINE bool tree::set_first_size(std::uint32_t split_id, float first, float available) noexcept {
  if (!(available > 0.0F) || !std::isfinite(first)) {
    return false;
  }
  return set_ratio(split_id, first / available);
}

MM_UI_INLINE std::optional<float> tree::ratio_of(std::uint32_t split_id) const noexcept {
  auto const* found = _split_by_id(_root.get(), split_id);
  return found != nullptr ? std::optional<float>{found->ratio} : std::nullopt;
}

MM_UI_INLINE void tree::layout(rect area, layout_options const& options, layout_result& out) const {
  out.clear();
  if ((_root == nullptr && _floats.empty()) || !_finite(area)) {
    return;
  }
  area.w = std::max(0.0F, area.w);
  area.h = std::max(0.0F, area.h);
  if (_root != nullptr) {
    _layout(*_root, area, options, out);
  }
  for (auto const& entry : _floats) {
    auto const w = std::clamp(entry.area.w, std::min(std::max(0.0F, options.float_min.x), area.w), area.w);
    auto const h = std::clamp(entry.area.h, std::min(std::max(0.0F, options.float_min.y), area.h), area.h);
    auto const x = std::clamp(area.x + entry.area.x, area.x, area.x + area.w - w);
    auto const y = std::clamp(area.y + entry.area.y, area.y, area.y + area.h - h);
    out.groups.push_back({entry.group->id, {x, y, w, h}, entry.group->panels, entry.group->active, true});
  }
}

MM_UI_INLINE bool tree::valid() const {
  std::vector<panel_id> seen;
  std::vector<std::uint32_t> ids;
  if (!_valid(_root.get(), seen, ids)) {
    return false;
  }
  for (auto const& entry : _floats) {
    if (entry.group == nullptr || entry.group->split || !_finite(entry.area) || !(entry.area.w > 0.0F) ||
        !(entry.area.h > 0.0F) || !_valid(entry.group.get(), seen, ids)) {
      return false;
    }
  }
  std::sort(seen.begin(), seen.end());
  std::sort(ids.begin(), ids.end());
  return std::adjacent_find(seen.begin(), seen.end()) == seen.end() &&
         std::adjacent_find(ids.begin(), ids.end()) == ids.end();
}

MM_UI_INLINE auto tree::make_tabs(std::vector<panel_id> list, std::size_t active) -> std::unique_ptr<node> {
  auto n = std::make_unique<node>();
  n->id = _next_id++;
  n->panels = std::move(list);
  n->active = n->panels.empty() ? 0U : std::min(active, n->panels.size() - 1U);
  return n;
}

MM_UI_INLINE auto tree::make_split(
    direction dir,
    float ratio,
    std::unique_ptr<node> first,
    std::unique_ptr<node> second) -> std::unique_ptr<node> {
  auto n = std::make_unique<node>();
  n->id = _next_id++;
  n->split = true;
  n->dir = dir;
  n->ratio = std::isfinite(ratio) ? std::clamp(ratio, min_ratio, 1.0F - min_ratio) : 0.5F;
  n->first = std::move(first);
  n->second = std::move(second);
  return n;
}

MM_UI_INLINE bool tree::_finite(rect r) noexcept {
  return std::isfinite(r.x) && std::isfinite(r.y) && std::isfinite(r.w) && std::isfinite(r.h);
}

MM_UI_INLINE auto tree::_locate(panel_id panel) noexcept -> node* {
  if (auto* found = _find(_root.get(), panel)) {
    return found;
  }
  for (auto& entry : _floats) {
    if (std::find(entry.group->panels.begin(), entry.group->panels.end(), panel) != entry.group->panels.end()) {
      return entry.group.get();
    }
  }
  return nullptr;
}

MM_UI_INLINE auto tree::_locate(panel_id panel) const noexcept -> node const* {
  return const_cast<tree*>(this)->_locate(panel);
}

MM_UI_INLINE auto tree::_float_group(panel_id panel) noexcept -> node* {
  for (auto& entry : _floats) {
    if (std::find(entry.group->panels.begin(), entry.group->panels.end(), panel) != entry.group->panels.end()) {
      return entry.group.get();
    }
  }
  return nullptr;
}

MM_UI_INLINE bool tree::_remove_any(panel_id panel) {
  if (_remove(_root, panel)) {
    return true;
  }
  for (auto it = _floats.begin(); it != _floats.end(); ++it) {
    auto& group = *it->group;
    auto const found = std::find(group.panels.begin(), group.panels.end(), panel);
    if (found == group.panels.end()) {
      continue;
    }
    auto const at = static_cast<std::size_t>(found - group.panels.begin());
    group.panels.erase(found);
    if (group.panels.empty()) {
      _floats.erase(it);
    } else {
      if (group.active > at) {
        --group.active;
      }
      group.active = std::min(group.active, group.panels.size() - 1U);
    }
    return true;
  }
  return false;
}

MM_UI_INLINE auto tree::_make_tabs(panel_id panel) -> std::unique_ptr<node> {
  return make_tabs({panel}, 0U);
}

MM_UI_INLINE auto tree::_find(node* n, panel_id panel) noexcept -> node* {
  if (n == nullptr) {
    return nullptr;
  }
  if (!n->split) {
    return std::find(n->panels.begin(), n->panels.end(), panel) != n->panels.end() ? n : nullptr;
  }
  if (auto* found = _find(n->first.get(), panel)) {
    return found;
  }
  return _find(n->second.get(), panel);
}

MM_UI_INLINE auto tree::_find(node const* n, panel_id panel) noexcept -> node const* {
  return _find(const_cast<node*>(n), panel);
}

MM_UI_INLINE auto tree::_first_group(node* n) noexcept -> node* {
  while (n != nullptr && n->split) {
    n = n->first.get();
  }
  return n;
}

MM_UI_INLINE auto tree::_slot_of(
    std::unique_ptr<node>& slot,
    panel_id panel) noexcept -> std::unique_ptr<node>* {
  if (slot == nullptr) {
    return nullptr;
  }
  if (!slot->split) {
    return std::find(slot->panels.begin(), slot->panels.end(), panel) != slot->panels.end() ? &slot : nullptr;
  }
  if (auto* found = _slot_of(slot->first, panel)) {
    return found;
  }
  return _slot_of(slot->second, panel);
}

MM_UI_INLINE auto tree::_split_by_id(node* n, std::uint32_t id) noexcept -> node* {
  if (n == nullptr || !n->split) {
    return nullptr;
  }
  if (n->id == id) {
    return n;
  }
  if (auto* found = _split_by_id(n->first.get(), id)) {
    return found;
  }
  return _split_by_id(n->second.get(), id);
}

MM_UI_INLINE bool tree::_remove(std::unique_ptr<node>& slot, panel_id panel) {
  if (slot == nullptr) {
    return false;
  }
  if (!slot->split) {
    auto const found = std::find(slot->panels.begin(), slot->panels.end(), panel);
    if (found == slot->panels.end()) {
      return false;
    }
    auto const at = static_cast<std::size_t>(found - slot->panels.begin());
    slot->panels.erase(found);
    if (slot->panels.empty()) {
      slot.reset();
      return true;
    }
    if (slot->active > at) {
      --slot->active;
    }
    slot->active = std::min(slot->active, slot->panels.size() - 1U);
    return true;
  }
  if (!_remove(slot->first, panel) && !_remove(slot->second, panel)) {
    return false;
  }
  if (slot->first == nullptr) {
    auto keep = std::move(slot->second);
    slot = std::move(keep);
  } else if (slot->second == nullptr) {
    auto keep = std::move(slot->first);
    slot = std::move(keep);
  }
  return true;
}

MM_UI_INLINE void tree::_layout(node const& n, rect area, layout_options const& options, layout_result& out) {
  if (!n.split) {
    out.groups.push_back({n.id, area, n.panels, n.active});
    return;
  }
  auto const row = n.dir == direction::row;
  auto const extent = row ? area.w : area.h;
  auto const bar = std::min(std::max(0.0F, options.divider), extent);
  auto const available = extent - bar;
  auto const low = std::min(options.min_size, available * 0.5F);
  auto const high = available - low;
  auto const first = std::clamp(available * n.ratio, low, std::max(low, high));
  divider_box divider;
  divider.split = n.id;
  divider.dir = n.dir;
  divider.span = area;
  divider.first = first;
  divider.low = low;
  divider.high = std::max(low, high);
  divider.available = available;
  rect a;
  rect b;
  if (row) {
    a = {area.x, area.y, first, area.h};
    divider.area = {area.x + first, area.y, bar, area.h};
    b = {area.x + first + bar, area.y, available - first, area.h};
  } else {
    a = {area.x, area.y, area.w, first};
    divider.area = {area.x, area.y + first, area.w, bar};
    b = {area.x, area.y + first + bar, area.w, available - first};
  }
  out.dividers.push_back(divider);
  if (n.first != nullptr) {
    _layout(*n.first, a, options, out);
  }
  if (n.second != nullptr) {
    _layout(*n.second, b, options, out);
  }
}

MM_UI_INLINE bool tree::_valid(node const* n, std::vector<panel_id>& seen, std::vector<std::uint32_t>& ids) {
  if (n == nullptr) {
    return true;
  }
  ids.push_back(n->id);
  if (n->split) {
    return n->first != nullptr && n->second != nullptr && std::isfinite(n->ratio) &&
           n->ratio >= min_ratio && n->ratio <= 1.0F - min_ratio && _valid(n->first.get(), seen, ids) &&
           _valid(n->second.get(), seen, ids);
  }
  if (n->panels.empty() || n->active >= n->panels.size() || n->first != nullptr || n->second != nullptr) {
    return false;
  }
  for (auto const panel : n->panels) {
    if (panel == 0U) {
      return false;
    }
    seen.push_back(panel);
  }
  return true;
}
#endif

// Text form -----------------------------------------------------------------------
//
//   mm-dock 1
//   s r 0.3          split: r (row) or c (column), the ratio; two nodes follow
//   t 1 3f2a 77c0    tabs: the active index, then the panels in hex
//   t 0 91
//
// The nodes are in prefix order, one to a line. Loading is for files that may
// be old, edited or damaged: a version the code does not know, a bad line, too
// much nesting or size, and a missing child are refused as a whole (no tree).
// Floating groups (version 2, written only when there are some) follow the
// main tree, each as a line `f x y w h` (the rectangle in the space) and one
// tab line:
//
//   f 12.5 7 210 140
//   t 0 40 41
//
// Not finite numbers, a missing or split node, and more than 64 floating
// groups are refused as a whole. Inside what is accepted, a panel id of 0 and a repeated panel are skipped, an
// active index too big is brought into range, and a tab node left with no
// panel is dropped (its split gives way to the other child).

inline constexpr int save_version = 2;
inline constexpr std::size_t load_max_floats = 64U;
inline constexpr std::size_t load_max_bytes = 1U << 20U;
inline constexpr int load_max_depth = 48;
inline constexpr std::size_t load_max_nodes = 1024U;

[[nodiscard]] MM_UI_INLINE std::string save(tree const& t);
#ifdef MM_UI_BODIES
MM_UI_INLINE std::string save(tree const& t) {
  std::string out = "mm-dock " + std::string{t.float_count() > 0U ? "2" : "1"} + "\n";
  auto const write = [&out](auto&& self, node const* n) -> void {
    if (n == nullptr) {
      return;
    }
    char buffer[64];
    if (n->split) {
      out += n->dir == direction::row ? "s r " : "s c ";
      auto const done = std::to_chars(buffer, buffer + sizeof buffer, n->ratio);
      out.append(buffer, done.ptr);
      out += '\n';
      self(self, n->first.get());
      self(self, n->second.get());
      return;
    }
    out += "t " + std::to_string(n->active);
    for (auto const panel : n->panels) {
      auto const done = std::to_chars(buffer, buffer + sizeof buffer, panel, 16);
      out += ' ';
      out.append(buffer, done.ptr);
    }
    out += '\n';
  };
  write(write, t.root());
  for (auto i = std::size_t{0}; i < t.float_count(); ++i) {
    auto const area = t.float_area_at(i);
    out += "f";
    for (auto const v : {area.x, area.y, area.w, area.h}) {
      char buffer[64];
      auto const done = std::to_chars(buffer, buffer + sizeof buffer, v);
      out += ' ';
      out.append(buffer, done.ptr);
    }
    out += '\n';
    write(write, t.float_node_at(i));
  }
  return out;
}
#endif

namespace detail {

struct loader {
  std::string_view text;
  std::size_t at{0};
  std::size_t nodes{0};
  std::vector<panel_id> seen;
  tree* target{nullptr};
  bool failed{false};

  [[nodiscard]] std::optional<std::string_view> line();

  [[nodiscard]] static std::optional<std::string_view> word(std::string_view& row);

  template <typename number>
  [[nodiscard]] static std::optional<number> parse(std::string_view s, int base = 10) {
    number value{};
    auto const done = std::from_chars(s.data(), s.data() + s.size(), value, base);
    if (done.ec != std::errc{} || done.ptr != s.data() + s.size()) {
      return std::nullopt;
    }
    return value;
  }
  [[nodiscard]] static std::optional<float> parse_float(std::string_view s);

  // Returns the node (null: dropped as empty). `failed` says the text is bad.
  [[nodiscard]] std::unique_ptr<node> read(int depth);
};

#ifdef MM_UI_BODIES
MM_UI_INLINE std::optional<std::string_view> loader::line() {
  while (at < text.size()) {
    auto end = text.find('\n', at);
    if (end == std::string_view::npos) {
      end = text.size();
    }
    auto row = text.substr(at, end - at);
    at = std::min(text.size(), end + 1U);
    while (!row.empty() && (row.back() == '\r' || row.back() == ' ' || row.back() == '\t')) {
      row.remove_suffix(1);
    }
    while (!row.empty() && (row.front() == ' ' || row.front() == '\t')) {
      row.remove_prefix(1);
    }
    if (!row.empty()) {
      return row;
    }
  }
  return std::nullopt;
}

MM_UI_INLINE std::optional<std::string_view> loader::word(std::string_view& row) {
  while (!row.empty() && (row.front() == ' ' || row.front() == '\t')) {
    row.remove_prefix(1);
  }
  if (row.empty()) {
    return std::nullopt;
  }
  auto n = std::size_t{0};
  while (n < row.size() && row[n] != ' ' && row[n] != '\t') {
    ++n;
  }
  auto const out = row.substr(0, n);
  row.remove_prefix(n);
  return out;
}

MM_UI_INLINE std::optional<float> loader::parse_float(std::string_view s) {
  float value{};
  auto const done = std::from_chars(s.data(), s.data() + s.size(), value);
  if (done.ec != std::errc{} || done.ptr != s.data() + s.size() || !std::isfinite(value)) {
    return std::nullopt;
  }
  return value;
}

MM_UI_INLINE auto loader::read(int depth) -> std::unique_ptr<node> {
  if (depth > load_max_depth || ++nodes > load_max_nodes) {
    failed = true;
    return nullptr;
  }
  auto row = line();
  if (!row) {
    failed = true;
    return nullptr;
  }
  auto const kind = word(*row);
  if (kind && *kind == "s") {
    auto const axis = word(*row);
    auto const share = word(*row);
    auto const ratio = share ? parse_float(*share) : std::nullopt;
    if (!axis || (*axis != "r" && *axis != "c") || !ratio || word(*row)) {
      failed = true;
      return nullptr;
    }
    auto first = read(depth + 1);
    if (failed) {
      return nullptr;
    }
    auto second = read(depth + 1);
    if (failed) {
      return nullptr;
    }
    if (first == nullptr || second == nullptr) {
      return first != nullptr ? std::move(first) : std::move(second);
    }
    return target->make_split(*axis == "r" ? direction::row : direction::column, *ratio, std::move(first),
                              std::move(second));
  }
  if (kind && *kind == "t") {
    auto const index = word(*row);
    auto const active = index ? parse<std::size_t>(*index) : std::nullopt;
    if (!active) {
      failed = true;
      return nullptr;
    }
    std::vector<panel_id> list;
    while (auto const item = word(*row)) {
      auto const id = parse<panel_id>(*item, 16);
      if (!id) {
        failed = true;
        return nullptr;
      }
      if (*id == 0U || std::find(seen.begin(), seen.end(), *id) != seen.end()) {
        continue;
      }
      seen.push_back(*id);
      list.push_back(*id);
    }
    if (list.empty()) {
      return nullptr;
    }
    return target->make_tabs(std::move(list), *active);
  }
  failed = true;
  return nullptr;
}
#endif

}  // namespace detail

// A tree from text, or nothing if the text cannot be used.
[[nodiscard]] MM_UI_INLINE std::optional<tree> load(std::string_view text);
#ifdef MM_UI_BODIES
MM_UI_INLINE std::optional<tree> load(std::string_view text) {
  if (text.size() > load_max_bytes) {
    return std::nullopt;
  }
  tree result;
  detail::loader reader{text, 0U, 0U, {}, &result, false};
  auto header = reader.line();
  if (!header) {
    return std::nullopt;
  }
  auto const magic = detail::loader::word(*header);
  auto const number = detail::loader::word(*header);
  auto const version = number ? detail::loader::parse<int>(*number) : std::nullopt;
  if (!magic || *magic != "mm-dock" || !version || *version < 1 || *version > save_version ||
      detail::loader::word(*header)) {
    return std::nullopt;
  }
  // The main tree (it may be missing when only floating groups follow), then the floating groups.
  auto const peek = [&reader](std::string_view kind) {
    auto const at = reader.at;
    auto row = reader.line();
    auto const word = row ? detail::loader::word(*row) : std::nullopt;
    reader.at = at;
    return word && *word == kind;
  };
  auto const body = reader.at;
  if (!reader.line()) {
    return result;  // a saved empty tree
  }
  reader.at = body;
  if (!peek("f")) {
    auto root = reader.read(0);
    if (reader.failed) {
      return std::nullopt;
    }
    result.set_root(std::move(root));
  }
  auto floats = std::size_t{0};
  while (peek("f")) {
    auto row = reader.line();
    (void)detail::loader::word(*row);
    float v[4]{};
    for (auto& value : v) {
      auto const item = detail::loader::word(*row);
      auto const parsed = item ? detail::loader::parse_float(*item) : std::nullopt;
      if (!parsed) {
        return std::nullopt;
      }
      value = *parsed;
    }
    if (detail::loader::word(*row) || ++floats > load_max_floats) {
      return std::nullopt;
    }
    auto const at = reader.at;
    auto row_node = reader.line();
    auto const kind = row_node ? detail::loader::word(*row_node) : std::nullopt;
    if (!kind || *kind != "t") {
      return std::nullopt;
    }
    reader.at = at;
    auto group = reader.read(0);
    if (reader.failed) {
      return std::nullopt;
    }
    if (group != nullptr) {
      result.add_float({v[0], v[1], v[2], v[3]}, std::move(group));
    }
  }
  return result;
}
#endif

}  // namespace mm::ui::dock

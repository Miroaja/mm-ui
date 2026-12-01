#pragma once

// The pure parts of the data views (ui.tree, ui.table): no context, no
// drawing. Tested and fuzzed alone.
//   tree_index      the expanded nodes of a tree that the application owns, and
//                   the map from a row to a node (binary search, no list of all
//                   rows: a million nodes cost what is expanded)
//   data_cursor     the row that has the keyboard cursor and the anchor of a
//                   range, kept by key so a change of the data does not move them
//   select_row      single and multiple selection with Ctrl and Shift
//   next_sort, clamp_column_width, find_prefix

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>
#include <unordered_set>
#include <utility>
#include <vector>

#include "input.hpp"
#include "layout.hpp"

namespace mm::ui {

// A reference to a callable that lives longer than the call (a lambda of the
// caller). No allocation.
template <typename signature>
class fn_ref;

template <typename result, typename... arguments>
class fn_ref<result(arguments...)> {
 public:
  fn_ref() noexcept = default;

  template <typename callable>
    requires(!std::is_same_v<std::remove_cvref_t<callable>, fn_ref> &&
             std::is_invocable_r_v<result, std::remove_reference_t<callable>&, arguments...>)
  fn_ref(callable&& target) noexcept  // NOLINT(google-explicit-constructor)
      : _object{static_cast<void const*>(std::addressof(target))},
        _call{[](void const* object, arguments... values) -> result {
          return (*static_cast<std::remove_reference_t<callable>*>(const_cast<void*>(object)))(
            std::forward<arguments>(values)...);
        }} {}

  [[nodiscard]] explicit operator bool() const noexcept { return _call != nullptr; }

  result operator()(arguments... values) const { return _call(_object, std::forward<arguments>(values)...); }

 private:
  void const* _object{nullptr};
  result (*_call)(void const*, arguments...){nullptr};
};

enum class select_mode : std::uint8_t { none, single, multi };

inline constexpr auto no_row = ~std::size_t{0};

// The tree of the application, as two functions. A node is a non-zero 64-bit
// key that the application chooses and keeps stable; 0 is the invisible root.
struct tree_model {
  fn_ref<std::size_t(std::uint64_t)> count;                // children of a node
  fn_ref<std::uint64_t(std::uint64_t, std::size_t)> child;  // key of the child at an index
};

// What a row is.
struct tree_entry {
  std::uint64_t key{0};
  std::uint64_t parent{0};  // 0: a top level node
  std::size_t index{0};     // among its siblings
  std::size_t row{0};
  std::size_t parent_row{no_row};
  std::size_t depth{0};
  bool expanded{false};
};

struct tree_change {
  bool changed{false};
  bool expanded{false};    // the state after the change
  std::size_t removed{0};  // rows that a collapse took away
};

// The expanded nodes. Row r is the r-th visible node in pre-order. Only nodes
// that were expanded are stored (and the closed ones that still hold an
// expanded node below them: closing a node keeps what its children had), so
// the cost follows them and not the size of the tree. `refresh` must run
// before the other calls in a frame (the data may have changed): it checks
// each stored node against the model (the key must still be at its index;
// else the node is searched among its siblings; else it is dropped).
class tree_index {
 public:
  static constexpr std::size_t max_depth = 128;

  void refresh(tree_model const& model) { _refresh(_root, model); }

  [[nodiscard]] std::size_t rows() const noexcept { return _root.rows; }

  [[nodiscard]] std::size_t expanded_count() const noexcept { return _count(_root); }

  [[nodiscard]] std::optional<tree_entry> at(std::size_t row, tree_model const& model) const;

  // Expands (`want` true) or collapses the node at `row`. A node with no
  // children, a node too deep, and a row that is not there do nothing.
  tree_change set_expanded(std::size_t row, bool want, tree_model const& model);

  // Expands every node on the way of `path` (child indices from the top).
  // False: an index is out of range or the path is too deep (what was done
  // before it stays).
  bool expand_path(std::span<std::size_t const> path, tree_model const& model);

  void collapse_all(tree_model const& model);

 private:
  struct _node {
    std::uint64_t key{0};
    std::size_t index{0};
    std::size_t count{0};         // children
    bool open{true};              // a closed node keeps what it has expanded below it
    std::size_t rows{0};          // visible descendants (0 when closed)
    std::size_t start{0};         // row of this node, relative to the first child row of its parent
    std::size_t extra_before{0};  // visible descendants of the expanded siblings before it
    std::vector<_node> kids;      // expanded children, by index
  };

  static constexpr std::size_t _search_limit = std::size_t{1} << 20U;

  // The last kid whose start is at most `relative` (no_row: none).
  [[nodiscard]] static std::size_t _last_start_at_most(_node const& node, std::size_t relative) noexcept;

  static _node& _insert(_node& parent, std::uint64_t key, std::size_t index, std::size_t count);

  static void _refresh(_node& node, tree_model const& model);

  [[nodiscard]] static std::size_t _count(_node const& node) noexcept;

  _node _root;
};

#ifdef MM_UI_BODIES
MM_UI_INLINE auto tree_index::at(std::size_t row, tree_model const& model) const -> std::optional<tree_entry> {
  if (row >= _root.rows) {
    return std::nullopt;
  }
  _node const* node = &_root;
  auto base = std::size_t{0};
  auto parent_row = no_row;
  auto depth = std::size_t{0};
  for (;;) {
    auto const relative = row - base;
    auto const position = _last_start_at_most(*node, relative);
    auto extra = std::size_t{0};
    if (position != no_row) {
      auto const& kid = node->kids[position];
      if (relative < kid.start + 1U + kid.rows) {
        if (relative == kid.start) {
          return tree_entry{kid.key, node->key, kid.index, row, parent_row, depth, kid.open};
        }
        base += kid.start + 1U;
        parent_row = base - 1U;
        node = &kid;
        ++depth;
        continue;
      }
      extra = kid.extra_before + kid.rows;
    }
    if (relative < extra || relative - extra >= node->count) {
      return std::nullopt;
    }
    auto const index = relative - extra;
    return tree_entry{model.child(node->key, index), node->key, index, row, parent_row, depth, false};
  }
}

MM_UI_INLINE auto tree_index::set_expanded(std::size_t row, bool want, tree_model const& model) -> tree_change {
  if (row >= _root.rows) {
    return {};
  }
  _node* node = &_root;
  auto base = std::size_t{0};
  auto depth = std::size_t{0};
  for (;;) {
    auto const relative = row - base;
    auto const position = _last_start_at_most(*node, relative);
    auto extra = std::size_t{0};
    if (position != no_row) {
      auto& kid = node->kids[position];
      if (relative < kid.start + 1U + kid.rows) {
        if (relative == kid.start) {
          if (kid.open == want) {
            return {false, want, 0};
          }
          if (want && (kid.count == 0U || depth + 1U > max_depth)) {
            return {};
          }
          auto const removed = want ? std::size_t{0} : kid.rows;
          kid.open = want;
          _refresh(_root, model);
          return {true, want, removed};
        }
        base += kid.start + 1U;
        node = &kid;
        ++depth;
        continue;
      }
      extra = kid.extra_before + kid.rows;
    }
    if (!want) {
      return {false, false, 0};
    }
    if (relative < extra || relative - extra >= node->count || depth + 1U > max_depth) {
      return {};
    }
    auto const index = relative - extra;
    auto const key = model.child(node->key, index);
    if (model.count(key) == 0U) {
      return {};
    }
    _insert(*node, key, index, model.count(key));
    _refresh(_root, model);
    return {true, true, 0};
  }
}

MM_UI_INLINE bool tree_index::expand_path(std::span<std::size_t const> path, tree_model const& model) {
  if (path.size() > max_depth) {
    return false;
  }
  _node* node = &_root;
  _refresh(_root, model);
  auto complete = true;
  for (auto const index : path) {
    if (index >= node->count) {
      complete = false;
      break;
    }
    auto const found = std::find_if(node->kids.begin(), node->kids.end(),
                                    [&](_node const& kid) { return kid.index == index; });
    if (found != node->kids.end()) {
      if (!found->open && found->count == 0U) {
        complete = false;
        break;
      }
      found->open = true;
      node = &*found;
      continue;
    }
    auto const key = model.child(node->key, index);
    auto const children = model.count(key);
    if (children == 0U) {
      complete = false;
      break;
    }
    node = &_insert(*node, key, index, children);
  }
  _refresh(_root, model);
  return complete;
}

MM_UI_INLINE void tree_index::collapse_all(tree_model const& model) {
  _root.kids.clear();
  _refresh(_root, model);
}

MM_UI_INLINE std::size_t tree_index::_last_start_at_most(_node const& node, std::size_t relative) noexcept {
  auto low = std::size_t{0};
  auto high = node.kids.size();
  while (low < high) {
    auto const middle = low + (high - low) / 2U;
    if (node.kids[middle].start <= relative) {
      low = middle + 1U;
    } else {
      high = middle;
    }
  }
  return low == 0U ? no_row : low - 1U;
}

MM_UI_INLINE auto tree_index::_insert(
    _node& parent,
    std::uint64_t key,
    std::size_t index,
    std::size_t count) -> _node& {
  auto const at = std::lower_bound(parent.kids.begin(), parent.kids.end(), index,
                                   [](_node const& kid, std::size_t value) { return kid.index < value; });
  auto made = _node{};
  made.key = key;
  made.index = index;
  made.count = count;
  return *parent.kids.insert(at, std::move(made));
}

MM_UI_INLINE void tree_index::_refresh(_node& node, tree_model const& model) {
  node.count = model.count(node.key);
  for (std::size_t i = 0; i < node.kids.size();) {
    auto& kid = node.kids[i];
    auto found = kid.index < node.count && model.child(node.key, kid.index) == kid.key;
    if (!found) {
      auto const limit = std::min(node.count, _search_limit);
      for (std::size_t j = 0; j < limit; ++j) {
        if (model.child(node.key, j) == kid.key) {
          kid.index = j;
          found = true;
          break;
        }
      }
    }
    if (found) {
      ++i;
    } else {
      node.kids.erase(node.kids.begin() + static_cast<std::ptrdiff_t>(i));
    }
  }
  std::stable_sort(node.kids.begin(), node.kids.end(),
                   [](_node const& a, _node const& b) { return a.index < b.index; });
  for (std::size_t i = 1; i < node.kids.size();) {
    if (node.kids[i].index == node.kids[i - 1U].index) {
      node.kids.erase(node.kids.begin() + static_cast<std::ptrdiff_t>(i));
    } else {
      ++i;
    }
  }
  auto extra = std::size_t{0};
  for (auto& kid : node.kids) {
    _refresh(kid, model);
    kid.start = kid.index + extra;
    kid.extra_before = extra;
    extra += kid.rows;
  }
  node.rows = node.open ? node.count + extra : 0U;
}

MM_UI_INLINE std::size_t tree_index::_count(_node const& node) noexcept {
  auto total = std::size_t{0};
  for (auto const& kid : node.kids) {
    total += (kid.open ? 1U : 0U) + _count(kid);
  }
  return total;
}
#endif

// The keyboard cursor and the anchor of a range, by key and row. The row is
// where the key was last seen.
struct data_cursor {
  bool valid{false};
  std::uint64_t key{0};
  std::size_t row{0};
  bool anchor_valid{false};
  std::uint64_t anchor_key{0};
  std::size_t anchor_row{0};
};

// Makes the cursor and the anchor agree with the data again after it changed:
// if the key is not at the row, it is searched `reach` rows each side of the
// row; not found, the cursor stays at the row (clamped) and takes the key
// there, and the anchor is forgotten. `total` 0 clears both.
MM_UI_INLINE void fix_cursor(data_cursor& cursor, std::size_t total, std::size_t reach,
                       fn_ref<std::uint64_t(std::size_t)> key_at);
#ifdef MM_UI_BODIES
MM_UI_INLINE void fix_cursor(
    data_cursor& cursor,
    std::size_t total,
    std::size_t reach,
    fn_ref<std::uint64_t(std::size_t)> key_at) {
  if (total == 0U) {
    cursor = {};
    return;
  }
  auto const find = [&](std::uint64_t key, std::size_t row) -> std::optional<std::size_t> {
    if (row < total && key_at(row) == key) {
      return row;
    }
    for (std::size_t d = 1; d <= reach; ++d) {
      if (row + d < total && key_at(row + d) == key) {
        return row + d;
      }
      if (row >= d && row - d < total && key_at(row - d) == key) {
        return row - d;
      }
    }
    return std::nullopt;
  };
  if (cursor.valid) {
    if (auto const at = find(cursor.key, cursor.row)) {
      cursor.row = *at;
    } else {
      cursor.row = std::min(cursor.row, total - 1U);
      cursor.key = key_at(cursor.row);
    }
  }
  if (cursor.anchor_valid) {
    if (auto const at = find(cursor.anchor_key, cursor.anchor_row)) {
      cursor.anchor_row = *at;
    } else {
      cursor.anchor_valid = false;
    }
  }
}
#endif

// A click (or a key with Shift) on `row` whose key is `key`. Updates the
// cursor and the anchor, and changes `selected`. True: the selection changed.
//   single: the row alone; Ctrl on a selected row clears it.
//   multi:  plain: the row alone and it is the anchor; Ctrl: toggles the row
//           and it is the anchor; Shift: the rows from the anchor to this one
//           (with Ctrl the others stay; without they go). Without an anchor
//           Shift is a plain click.
MM_UI_INLINE bool select_row(select_mode mode, std::unordered_set<std::uint64_t>& selected, data_cursor& cursor,
                       std::size_t row, std::uint64_t key, modifiers mods,
                       fn_ref<std::uint64_t(std::size_t)> key_at);
#ifdef MM_UI_BODIES
MM_UI_INLINE bool select_row(
    select_mode mode,
    std::unordered_set<std::uint64_t>& selected,
    data_cursor& cursor,
    std::size_t row,
    std::uint64_t key,
    modifiers mods,
    fn_ref<std::uint64_t(std::size_t)> key_at) {
  cursor.valid = true;
  cursor.key = key;
  cursor.row = row;
  auto changed = false;
  auto const only = [&] {
    if (selected.size() == 1U && selected.contains(key)) {
      return;
    }
    selected.clear();
    selected.insert(key);
    changed = true;
  };
  auto const take_anchor = [&] {
    cursor.anchor_valid = true;
    cursor.anchor_key = key;
    cursor.anchor_row = row;
  };
  if (mode == select_mode::none) {
    return false;
  }
  if (mode == select_mode::single) {
    if (mods.control && selected.contains(key)) {
      selected.erase(key);
      changed = true;
    } else {
      only();
    }
    take_anchor();
    return changed;
  }
  if (mods.shift && cursor.anchor_valid && key_at(cursor.anchor_row) == cursor.anchor_key) {
    auto const low = std::min(cursor.anchor_row, row);
    auto const high = std::max(cursor.anchor_row, row);
    if (!mods.control) {
      auto same = selected.size() == high - low + 1U;
      for (auto r = low; r <= high && same; ++r) {
        same = selected.contains(key_at(r));
      }
      if (!same) {
        selected.clear();
        changed = true;
      }
    }
    for (auto r = low; r <= high; ++r) {
      changed = selected.insert(key_at(r)).second || changed;
    }
    return changed;
  }
  if (mods.control) {
    if (selected.erase(key) == 0U) {
      selected.insert(key);
    }
    changed = true;
  } else {
    only();
  }
  take_anchor();
  return changed;
}
#endif

// The next row after `from` (around, `no_row`: from before the first row) whose
// first letter is `letter` (already folded). `first_letter_at` gives the folded
// first letter of a row, 0 for none. At most `limit` rows are asked.
[[nodiscard]] MM_UI_INLINE std::optional<std::size_t> find_prefix(std::size_t total, std::size_t from, char32_t letter,
                                                            fn_ref<char32_t(std::size_t)> first_letter_at,
                                                            std::size_t limit);
#ifdef MM_UI_BODIES
MM_UI_INLINE std::optional<std::size_t> find_prefix(
    std::size_t total,
    std::size_t from,
    char32_t letter,
    fn_ref<char32_t(std::size_t)> first_letter_at,
    std::size_t limit) {
  if (total == 0U || letter == 0U) {
    return std::nullopt;
  }
  auto const steps = std::min(total, limit);
  for (std::size_t k = 1; k <= steps; ++k) {
    auto const row = from == no_row ? (k - 1U) % total : (from + k) % total;
    if (first_letter_at(row) == letter) {
      return row;
    }
  }
  return std::nullopt;
}
#endif

enum class sort_direction : std::uint8_t { none, ascending, descending };

// The sort of a table: the column key and the direction. The table does not
// sort: the application does, by this.
struct table_sort {
  std::uint64_t column{0};
  sort_direction direction{sort_direction::none};
};

// What a click on a header does: another column starts ascending; the same one
// goes ascending, descending, none (and then no column).
[[nodiscard]] constexpr table_sort next_sort(table_sort current, std::uint64_t column) noexcept {
  if (current.column != column || current.direction == sort_direction::none) {
    return {column, sort_direction::ascending};
  }
  if (current.direction == sort_direction::ascending) {
    return {column, sort_direction::descending};
  }
  return {0, sort_direction::none};
}

// The widest a column can be.
inline constexpr float max_column_width = 1.0e6F;

// A width inside the limits. A `low` that is NaN, infinite or negative is 0; a
// `high` that is NaN is no limit; nothing is wider than `max_column_width`;
// `high` below `low` is `low`; a NaN `width` is `low`.
[[nodiscard]] MM_UI_INLINE float clamp_column_width(float width, float low, float high) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE float clamp_column_width(float width, float low, float high) noexcept {
  auto const lo = std::isfinite(low) && low > 0.0F ? std::min(low, max_column_width) : 0.0F;
  auto const hi = std::isnan(high) ? max_column_width : std::clamp(std::max(high, lo), lo, max_column_width);
  if (std::isnan(width)) {
    return lo;
  }
  return std::clamp(width, lo, hi);
}
#endif

struct table_column {
  std::uint64_t key{0};  // stable; sort and the width are kept by it
  std::string_view title{};
  float width{120.0F};   // at first; the user's change is kept by the table
  float min_width{32.0F};
  float max_width{4096.0F};
  bool resizable{true};
  bool sortable{true};
  alignment align{alignment::start};
};

}  // namespace mm::ui

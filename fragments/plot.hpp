#pragma once

// Plots, the pure part: ticks, view arithmetic, decimation. No context, no
// drawing. The plot node in context.hpp uses these.
//   nice_ticks     tick values for a range, steps of 1, 2 or 5 times a power of ten
//   log_ticks      ticks on a log axis (decades, with 2 and 5 when there is room)
//   format_tick    the text of a tick with only the digits the step needs
//   plot_view      the visible range of both axes; fit, zoom about a point, pan
//   decimate       a series with many points becomes at most 2 points per pixel
//                  column (the lowest and the highest), so the cost follows the
//                  width of the plot and not the number of samples
//   time_ticks     ticks of a time axis (seconds since 1970 UTC) on calendar
//                  steps: seconds, minutes, hours, days, months, years
//   plot_ring      a ring buffer of (x, y) samples with contiguous views, no
//                  allocation after the constructor
//   color_ramp     a colour scale; heatmap_reduce: a big grid in few blocks
//   count_in_corners, least_covered: where a legend hides the least data

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <span>
#include <string>
#include <vector>

#include "math.hpp"

namespace mm::ui {

// The distance between ticks: 1, 2 or 5 times a power of ten, so that the
// range holds about `target` ticks (never fewer than 1, never NaN).
[[nodiscard]] MM_UI_INLINE double nice_step(double range, int target) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE double nice_step(double range, int target) noexcept {
  if (!(range > 0.0) || !std::isfinite(range) || target < 1) {
    return 1.0;
  }
  auto const raw = range / static_cast<double>(target);
  auto const power = std::pow(10.0, std::floor(std::log10(raw)));
  auto const unit = raw / power;
  auto const nice = unit < 1.5 ? 1.0 : (unit < 3.5 ? 2.0 : (unit < 7.5 ? 5.0 : 10.0));
  return nice * power;
}
#endif

// The tick values in [low, high], in order. At most `limit` values (a range
// that is wide against its step gets a coarser step). Empty for a bad range.
[[nodiscard]] MM_UI_INLINE std::vector<double> nice_ticks(double low, double high, int target, std::size_t limit = 256U);
#ifdef MM_UI_BODIES
MM_UI_INLINE std::vector<double> nice_ticks(double low, double high, int target, std::size_t limit) {
  std::vector<double> out;
  if (!(low < high) || !std::isfinite(low) || !std::isfinite(high)) {
    return out;
  }
  auto step = nice_step(high - low, target);
  while ((high - low) / step > static_cast<double>(limit)) {
    step *= 10.0;
  }
  auto const first = std::ceil(low / step - 1.0e-9);
  for (auto k = first; k * step <= high + step * 1.0e-9; k += 1.0) {
    // k * step, not a running sum: no drift
    auto const value = k * step;
    out.push_back(std::abs(value) < step * 1.0e-9 ? 0.0 : value);
    if (out.size() >= limit) {
      break;
    }
  }
  return out;
}
#endif

// Ticks of a log axis: the powers of ten in [low, high] (low > 0), plus 2 and 5
// times each power when the range is less than `dense` decades.
[[nodiscard]] MM_UI_INLINE std::vector<double> log_ticks(double low, double high, double dense = 3.0, std::size_t limit = 256U);
#ifdef MM_UI_BODIES
MM_UI_INLINE std::vector<double> log_ticks(double low, double high, double dense, std::size_t limit) {
  std::vector<double> out;
  if (!(low > 0.0) || !(high > low) || !std::isfinite(high)) {
    return out;
  }
  auto const decades = std::log10(high / low);
  auto const first = std::floor(std::log10(low));
  auto const last = std::ceil(std::log10(high));
  auto const multipliers = decades < dense ? std::vector<double>{1.0, 2.0, 5.0} : std::vector<double>{1.0};
  for (auto e = first; e <= last && out.size() < limit; e += 1.0) {
    for (auto const m : multipliers) {
      auto const value = m * std::pow(10.0, e);
      if (value >= low * (1.0 - 1.0e-12) && value <= high * (1.0 + 1.0e-12)) {
        out.push_back(value);
      }
    }
  }
  return out;
}
#endif

// "12", "0.25", "1.5e6": as few digits as the step needs.
[[nodiscard]] MM_UI_INLINE std::string format_tick(double value, double step);
#ifdef MM_UI_BODIES
MM_UI_INLINE std::string format_tick(double value, double step) {
  if (!std::isfinite(value)) {
    return "nan";
  }
  if (std::abs(value) >= 1.0e7 || (std::fpclassify(value) != FP_ZERO && std::abs(value) < 1.0e-4)) {
    char buffer[32];
    std::snprintf(buffer, sizeof buffer, "%.3g", value);
    return buffer;
  }
  auto decimals = 0;
  if (step > 0.0 && std::isfinite(step)) {
    decimals = std::clamp(static_cast<int>(std::ceil(-std::log10(step) - 1.0e-9)), 0, 9);
  }
  char buffer[48];
  std::snprintf(buffer, sizeof buffer, "%.*f", decimals, std::fpclassify(value) == FP_ZERO ? 0.0 : value);
  return buffer;
}
#endif

// The visible range of a plot, in data units.
struct plot_view {
  double x0{0.0};
  double x1{1.0};
  double y0{0.0};
  double y1{1.0};

  [[nodiscard]] bool valid() const noexcept;
  [[nodiscard]] bool operator==(plot_view const& other) const noexcept;
};

#ifdef MM_UI_BODIES
MM_UI_INLINE bool plot_view::valid() const noexcept {
  return std::isfinite(x0) && std::isfinite(x1) && std::isfinite(y0) && std::isfinite(y1) && x0 < x1 && y0 < y1;
}

MM_UI_INLINE bool plot_view::operator==(plot_view const& other) const noexcept {
  return detail::same_bits(x0, other.x0) && detail::same_bits(x1, other.x1) && detail::same_bits(y0, other.y0) &&
         detail::same_bits(y1, other.y1);
}
#endif

// The smallest range that is still a range (a view of one value gets a width).
[[nodiscard]] MM_UI_INLINE plot_view fix_view(plot_view v) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE plot_view fix_view(plot_view v) noexcept {
  auto widen = [](double& low, double& high) {
    if (!std::isfinite(low) || !std::isfinite(high)) {
      low = 0.0;
      high = 1.0;
    } else if (low > high) {
      std::swap(low, high);
    }
    if (!(low < high)) {
      auto const half = std::max(std::abs(low) * 0.05, 0.5);
      low -= half;
      high += half;
    }
  };
  widen(v.x0, v.x1);
  widen(v.y0, v.y1);
  return v;
}
#endif

// The view of data: its extremes with `margin` (a share of the range) on every side.
// NaN and infinite values are skipped. No data: [0, 1].
[[nodiscard]] MM_UI_INLINE plot_view fit_view(std::span<double const> xs, std::span<double const> ys, double margin = 0.05) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE plot_view fit_view(
    std::span<double const> xs,
    std::span<double const> ys,
    double margin) noexcept {
  plot_view v{std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity(),
              std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity()};
  auto const n = std::min(xs.size(), ys.size());
  for (std::size_t i = 0; i < n; ++i) {
    if (!std::isfinite(xs[i]) || !std::isfinite(ys[i])) {
      continue;
    }
    v.x0 = std::min(v.x0, xs[i]);
    v.x1 = std::max(v.x1, xs[i]);
    v.y0 = std::min(v.y0, ys[i]);
    v.y1 = std::max(v.y1, ys[i]);
  }
  if (!(v.x0 <= v.x1) || !(v.y0 <= v.y1)) {
    return {0.0, 1.0, 0.0, 1.0};
  }
  v = fix_view(v);
  auto const mx = (v.x1 - v.x0) * margin;
  auto const my = (v.y1 - v.y0) * margin;
  return {v.x0 - mx, v.x1 + mx, v.y0 - my, v.y1 + my};
}
#endif

// Zoom by `factor_x` across and `factor_y` up (> 1 shows more, < 1 less) about the point at `fx`,
// `fy` (0 to 1 across the plot, y up): that point stays where it is. A bad factor leaves its axis.
[[nodiscard]] MM_UI_INLINE plot_view zoom_view_axes(plot_view v, double fx, double fy, double factor_x, double factor_y) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE plot_view zoom_view_axes(
    plot_view v,
    double fx,
    double fy,
    double factor_x,
    double factor_y) noexcept {
  auto const good = [](double f) { return f > 0.0 && std::isfinite(f); };
  fx = std::clamp(fx, 0.0, 1.0);
  fy = std::clamp(fy, 0.0, 1.0);
  if (good(factor_x)) {
    auto const w = (v.x1 - v.x0) * factor_x;
    auto const ax = v.x0 + (v.x1 - v.x0) * fx;
    v.x0 = ax - w * fx;
    v.x1 = ax + w * (1.0 - fx);
  }
  if (good(factor_y)) {
    auto const h = (v.y1 - v.y0) * factor_y;
    auto const ay = v.y0 + (v.y1 - v.y0) * fy;
    v.y0 = ay - h * fy;
    v.y1 = ay + h * (1.0 - fy);
  }
  return fix_view(v);
}
#endif

// The same factor on both axes. A bad factor changes nothing.
[[nodiscard]] MM_UI_INLINE plot_view zoom_view(plot_view v, double fx, double fy, double factor) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE plot_view zoom_view(plot_view v, double fx, double fy, double factor) noexcept {
  if (!(factor > 0.0) || !std::isfinite(factor)) {
    return v;
  }
  return zoom_view_axes(v, fx, fy, factor, factor);
}
#endif

// Move the view by a share of its size (positive dx: the content moves left, the view right).
[[nodiscard]] MM_UI_INLINE plot_view pan_view(plot_view v, double dx, double dy) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE plot_view pan_view(plot_view v, double dx, double dy) noexcept {
  auto const w = v.x1 - v.x0;
  auto const h = v.y1 - v.y0;
  return {v.x0 + w * dx, v.x1 + w * dx, v.y0 + h * dy, v.y1 + h * dy};
}
#endif

// Data to logical units in `area` (y up in the data, down on the screen).
[[nodiscard]] MM_UI_INLINE vec2 view_to_area(plot_view const& v, rect area, double x, double y) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE vec2 view_to_area(plot_view const& v, rect area, double x, double y) noexcept {
  return {static_cast<float>(static_cast<double>(area.x) + (x - v.x0) / (v.x1 - v.x0) * static_cast<double>(area.w)),
          static_cast<float>(static_cast<double>(area.y) + (1.0 - (y - v.y0) / (v.y1 - v.y0)) * static_cast<double>(area.h))};
}
#endif

// The other way round.
[[nodiscard]] MM_UI_INLINE std::pair<double, double> area_to_view(plot_view const& v, rect area, vec2 p) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE std::pair<double, double> area_to_view(plot_view const& v, rect area, vec2 p) noexcept {
  auto const fx = area.w > 0.0F ? static_cast<double>(p.x - area.x) / static_cast<double>(area.w) : 0.0;
  auto const fy = area.h > 0.0F ? static_cast<double>(p.y - area.y) / static_cast<double>(area.h) : 0.0;
  return {v.x0 + fx * (v.x1 - v.x0), v.y0 + (1.0 - fy) * (v.y1 - v.y0)};
}
#endif

// Fewer points for a long series. The x values must not decrease (a function of
// x); then every pixel column of `columns` keeps its first, lowest, highest and last
// point, in the order they came, so the picture is the same as with all of them.
// A series with up to 4 points per column, or one that is not ordered, is copied.
// Only points inside [x0, x1] and their neighbours are kept. NaN points break
// the line: they are kept (as a gap marker) so the caller can lift the pen.
MM_UI_INLINE void decimate(std::span<double const> xs, std::span<double const> ys, double x0, double x1, std::size_t columns,
                     std::vector<std::pair<double, double>>& out);
#ifdef MM_UI_BODIES
MM_UI_INLINE void decimate(
    std::span<double const> xs,
    std::span<double const> ys,
    double x0,
    double x1,
    std::size_t columns,
    std::vector<std::pair<double, double>>& out) {
  out.clear();
  auto const n = std::min(xs.size(), ys.size());
  if (n == 0U) {
    return;
  }
  auto ordered = true;
  for (std::size_t i = 1; i < n && ordered; ++i) {
    ordered = !(xs[i] < xs[i - 1U]);  // NaN compares false: not a reason to stop
  }
  if (!ordered || columns == 0U || !(x0 < x1) || n <= columns * 4U) {
    for (std::size_t i = 0; i < n; ++i) {
      out.emplace_back(xs[i], ys[i]);
    }
    return;
  }
  // The first point at or after x0 (one before it, for the line that enters) and the last one before x1 (plus one).
  auto const lo = static_cast<std::size_t>(std::lower_bound(xs.begin(), xs.begin() + static_cast<std::ptrdiff_t>(n), x0) - xs.begin());
  auto const hi = static_cast<std::size_t>(std::upper_bound(xs.begin(), xs.begin() + static_cast<std::ptrdiff_t>(n), x1) - xs.begin());
  auto const begin = lo > 0U ? lo - 1U : 0U;
  auto const end = std::min(n, hi + 1U);
  auto const per_column = static_cast<double>(columns) / (x1 - x0);
  auto column_of = [&](double x) { return static_cast<std::int64_t>(std::floor((x - x0) * per_column)); };
  std::size_t i = begin;
  while (i < end) {
    if (!std::isfinite(ys[i]) || !std::isfinite(xs[i])) {
      out.emplace_back(xs[i], std::numeric_limits<double>::quiet_NaN());
      ++i;
      continue;
    }
    auto const column = column_of(xs[i]);
    auto first = i;
    auto low = i;
    auto high = i;
    auto last = i;
    while (i < end && std::isfinite(ys[i]) && std::isfinite(xs[i]) && column_of(xs[i]) == column) {
      if (ys[i] < ys[low]) {
        low = i;
      }
      if (ys[i] > ys[high]) {
        high = i;
      }
      last = i;
      ++i;
    }
    // first, low, high, last in index order, each once
    std::size_t keep[4] = {first, low, high, last};
    std::sort(keep, keep + 4);
    for (auto k = 0; k < 4; ++k) {
      if (k == 0 || keep[k] != keep[k - 1]) {
        out.emplace_back(xs[keep[k]], ys[keep[k]]);
      }
    }
  }
}
#endif

// Time axis ---------------------------------------------------------------------

struct civil_time {
  std::int64_t year{1970};
  int month{1};  // 1 to 12
  int day{1};    // 1 to 31
  int hour{0};
  int minute{0};
  int second{0};
  [[nodiscard]] bool operator==(civil_time const&) const noexcept = default;
};

// Time values beyond this (about 31 million years) are not calendar dates.
inline constexpr double time_limit = 1.0e15;

// Days since 1970-01-01 of a calendar date (proleptic Gregorian).
[[nodiscard]] constexpr std::int64_t days_from_civil(std::int64_t year, int month, int day) noexcept {
  year -= month <= 2 ? 1 : 0;
  auto const era = (year >= 0 ? year : year - 399) / 400;
  auto const year_of_era = year - era * 400;
  auto const shifted = static_cast<std::int64_t>(month > 2 ? month - 3 : month + 9);
  auto const day_of_year = (153 * shifted + 2) / 5 + day - 1;
  auto const day_of_era = year_of_era * 365 + year_of_era / 4 - year_of_era / 100 + day_of_year;
  return era * 146097 + day_of_era - 719468;
}

// The calendar date of a count of days since 1970-01-01.
[[nodiscard]] constexpr civil_time civil_from_days(std::int64_t days) noexcept {
  days += 719468;
  auto const era = (days >= 0 ? days : days - 146096) / 146097;
  auto const day_of_era = days - era * 146097;
  auto const year_of_era = (day_of_era - day_of_era / 1460 + day_of_era / 36524 - day_of_era / 146096) / 365;
  auto const day_of_year = day_of_era - (365 * year_of_era + year_of_era / 4 - year_of_era / 100);
  auto const shifted = (5 * day_of_year + 2) / 153;
  civil_time out;
  out.day = static_cast<int>(day_of_year - (153 * shifted + 2) / 5 + 1);
  out.month = static_cast<int>(shifted < 10 ? shifted + 3 : shifted - 9);
  out.year = year_of_era + era * 400 + (out.month <= 2 ? 1 : 0);
  return out;
}

// Seconds since 1970-01-01 00:00:00 UTC to a calendar time (the seconds are cut down).
[[nodiscard]] MM_UI_INLINE civil_time civil_from_seconds(double t) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE civil_time civil_from_seconds(double t) noexcept {
  if (!std::isfinite(t)) {
    return {};
  }
  t = std::clamp(t, -time_limit, time_limit);
  auto const days = std::floor(t / 86400.0);
  auto const rest = static_cast<std::int64_t>(std::floor(t - days * 86400.0));
  auto out = civil_from_days(static_cast<std::int64_t>(days));
  out.hour = static_cast<int>(std::clamp<std::int64_t>(rest / 3600, 0, 23));
  out.minute = static_cast<int>(std::clamp<std::int64_t>(rest / 60 % 60, 0, 59));
  out.second = static_cast<int>(std::clamp<std::int64_t>(rest % 60, 0, 59));
  return out;
}
#endif

[[nodiscard]] MM_UI_INLINE double seconds_from_civil(civil_time const& c) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE double seconds_from_civil(civil_time const& c) noexcept {
  return static_cast<double>(days_from_civil(c.year, c.month, c.day)) * 86400.0 + c.hour * 3600.0 + c.minute * 60.0 + c.second;
}
#endif

enum class time_unit : std::uint8_t { second, minute, hour, day, month, year };

// A step of `count` units.
struct time_step {
  time_unit unit{time_unit::second};
  std::int64_t count{1};
  [[nodiscard]] bool operator==(time_step const&) const noexcept = default;
};

struct time_tick {
  double value{0.0};
  bool major{false};  // the start of the next bigger unit (a minute tick on the hour, a month tick in January)
  [[nodiscard]] bool operator==(time_tick const&) const noexcept = default;
};

// The length of a unit in seconds (a month is the mean one, only for choosing a step).
[[nodiscard]] constexpr double unit_seconds(time_unit u) noexcept {
  switch (u) {
    case time_unit::second: return 1.0;
    case time_unit::minute: return 60.0;
    case time_unit::hour: return 3600.0;
    case time_unit::day: return 86400.0;
    case time_unit::month: return 2629746.0;
    case time_unit::year: return 31556952.0;
  }
  return 1.0;
}

// The smallest calendar step that gives at most about `target` ticks in `range` seconds.
[[nodiscard]] MM_UI_INLINE time_step time_step_for(double range, int target) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE time_step time_step_for(double range, int target) noexcept {
  if (!(range > 0.0) || !std::isfinite(range) || target < 1) {
    return {};
  }
  struct entry {
    time_unit unit;
    std::int64_t count;
  };
  static constexpr entry table[] = {
      {time_unit::second, 1}, {time_unit::second, 2}, {time_unit::second, 5}, {time_unit::second, 10},
      {time_unit::second, 15}, {time_unit::second, 30}, {time_unit::minute, 1}, {time_unit::minute, 2},
      {time_unit::minute, 5}, {time_unit::minute, 10}, {time_unit::minute, 15}, {time_unit::minute, 30},
      {time_unit::hour, 1}, {time_unit::hour, 2}, {time_unit::hour, 3}, {time_unit::hour, 6},
      {time_unit::hour, 12}, {time_unit::day, 1}, {time_unit::day, 2}, {time_unit::day, 7},
      {time_unit::month, 1}, {time_unit::month, 3}, {time_unit::month, 6}, {time_unit::year, 1}};
  auto const wanted = range / static_cast<double>(target);
  for (auto const& e : table) {
    if (static_cast<double>(e.count) * unit_seconds(e.unit) >= wanted * 0.999) {
      return {e.unit, e.count};
    }
  }
  auto const years = std::max(1.0, nice_step(range / unit_seconds(time_unit::year), target));
  return {time_unit::year, static_cast<std::int64_t>(std::min(years, 1.0e12))};
}
#endif

// Ticks in [low, high] on calendar steps: a second, minute and hour step starts
// at multiples of the step since midnight UTC; days count from 1970-01-01 (so a
// 7 day step starts on a Thursday); months of 3 and 6 start in January; years
// are multiples of the count. At most `limit` ticks. Empty for a bad range or
// one beyond `time_limit`. `used` gets the step.
[[nodiscard]] MM_UI_INLINE std::vector<time_tick> time_ticks(double low, double high, int target, std::size_t limit = 256U,
                                                       time_step* used = nullptr);
#ifdef MM_UI_BODIES
MM_UI_INLINE std::vector<time_tick> time_ticks(
    double low,
    double high,
    int target,
    std::size_t limit,
    time_step* used) {
  std::vector<time_tick> out;
  if (!(low < high) || !std::isfinite(low) || !std::isfinite(high) || std::abs(low) > time_limit || std::abs(high) > time_limit) {
    return out;
  }
  auto step = time_step_for(high - low, target);
  while ((high - low) / (static_cast<double>(step.count) * unit_seconds(step.unit)) > static_cast<double>(limit)) {
    step = step.unit == time_unit::year ? time_step{time_unit::year, step.count * 10} : time_step{time_unit::year, 1};
    if (step.count > 1000000000000LL) {
      return out;
    }
  }
  if (used != nullptr) {
    *used = step;
  }
  auto const eps = 1.0e-9;
  if (step.unit == time_unit::month || step.unit == time_unit::year) {
    auto const first = civil_from_seconds(low);
    auto const months = step.unit == time_unit::month ? step.count : step.count * 12;
    auto index = first.year * 12 + (first.month - 1);
    index = (index >= 0 ? index / months : -((-index + months - 1) / months)) * months;
    for (; out.size() < limit; index += months) {
      auto const year = index >= 0 ? index / 12 : -((-index + 11) / 12);
      auto const month = static_cast<int>(index - year * 12) + 1;
      auto const value = static_cast<double>(days_from_civil(year, month, 1)) * 86400.0;
      if (value > high + eps) {
        break;
      }
      if (value >= low - eps) {
        out.push_back({value, month == 1});
      }
    }
    return out;
  }
  auto const length = static_cast<double>(step.count) * unit_seconds(step.unit);
  auto const bigger =
      unit_seconds(step.unit == time_unit::second ? time_unit::minute : (step.unit == time_unit::minute ? time_unit::hour : time_unit::day));
  for (auto k = std::ceil(low / length - eps); out.size() < limit; k += 1.0) {
    auto const value = k * length;
    if (value > high + length * eps) {
      break;
    }
    auto const major = step.unit == time_unit::day ? civil_from_seconds(value).day == 1 : std::abs(value - std::floor(value / bigger) * bigger) < 1.0e-6;
    out.push_back({value, major});
  }
  return out;
}
#endif

inline constexpr char const* month_names[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

// The label of a tick: "12:30:15", "12:30", "Nov 30", "Nov", "2026".
[[nodiscard]] MM_UI_INLINE std::string format_time(double t, time_unit unit);
#ifdef MM_UI_BODIES
MM_UI_INLINE std::string format_time(double t, time_unit unit) {
  auto const c = civil_from_seconds(t);
  char buffer[64];
  switch (unit) {
    case time_unit::second:
      std::snprintf(buffer, sizeof buffer, "%02d:%02d:%02d", c.hour, c.minute, c.second);
      break;
    case time_unit::minute:
    case time_unit::hour:
      std::snprintf(buffer, sizeof buffer, "%02d:%02d", c.hour, c.minute);
      break;
    case time_unit::day:
      std::snprintf(buffer, sizeof buffer, "%s %d", month_names[c.month - 1], c.day);
      break;
    case time_unit::month:
      if (c.month == 1) {
        std::snprintf(buffer, sizeof buffer, "%lld", static_cast<long long>(c.year));
      } else {
        std::snprintf(buffer, sizeof buffer, "%s", month_names[c.month - 1]);
      }
      break;
    case time_unit::year:
      std::snprintf(buffer, sizeof buffer, "%lld", static_cast<long long>(c.year));
      break;
  }
  return buffer;
}
#endif

// "2026-11-30 12:30:15", for a readout.
[[nodiscard]] MM_UI_INLINE std::string format_time_full(double t);
#ifdef MM_UI_BODIES
MM_UI_INLINE std::string format_time_full(double t) {
  auto const c = civil_from_seconds(t);
  char buffer[64];
  std::snprintf(buffer, sizeof buffer, "%04lld-%02d-%02d %02d:%02d:%02d", static_cast<long long>(c.year), c.month, c.day, c.hour, c.minute,
                c.second);
  return buffer;
}
#endif

// Ring buffer ---------------------------------------------------------------------

// The newest `capacity` samples of a stream, oldest first. Every sample is
// written twice (at i and i + capacity), so the samples in order are always one
// contiguous run: `xs()` and `ys()` are spans, nothing is copied or allocated
// after the constructor (or `set_capacity`).
class plot_ring {
public:
  static constexpr std::size_t max_capacity = std::size_t{1} << 24U;

  explicit plot_ring(std::size_t capacity = 1024U) { set_capacity(capacity); }

  // A new capacity drops all samples (the same capacity changes nothing).
  void set_capacity(std::size_t capacity);
  void push(double x, double y) noexcept;
  void clear() noexcept {
    _head = 0U;
    _size = 0U;
  }
  [[nodiscard]] std::size_t size() const noexcept { return _size; }
  [[nodiscard]] std::size_t capacity() const noexcept { return _capacity; }
  // Samples pushed since the start (`clear` does not reduce it).
  [[nodiscard]] std::uint64_t pushed() const noexcept { return _pushed; }
  [[nodiscard]] std::span<double const> xs() const noexcept;
  [[nodiscard]] std::span<double const> ys() const noexcept;

private:
  [[nodiscard]] std::size_t _oldest() const noexcept;
  std::vector<double> _xs;
  std::vector<double> _ys;
  std::size_t _capacity{0};
  std::size_t _head{0};  // where the next sample goes
  std::size_t _size{0};
  std::uint64_t _pushed{0};
};

#ifdef MM_UI_BODIES
MM_UI_INLINE void plot_ring::set_capacity(std::size_t capacity) {
  capacity = std::clamp<std::size_t>(capacity, 1U, max_capacity);
  if (capacity == _capacity) {
    return;
  }
  _capacity = capacity;
  _xs.assign(capacity * 2U, 0.0);
  _ys.assign(capacity * 2U, 0.0);
  _head = 0U;
  _size = 0U;
}

MM_UI_INLINE void plot_ring::push(double x, double y) noexcept {
  _xs[_head] = _xs[_head + _capacity] = x;
  _ys[_head] = _ys[_head + _capacity] = y;
  _head = _head + 1U == _capacity ? 0U : _head + 1U;
  _size = std::min(_size + 1U, _capacity);
  ++_pushed;
}

MM_UI_INLINE std::span<double const> plot_ring::xs() const noexcept { return {_xs.data() + _oldest(), _size}; }

MM_UI_INLINE std::span<double const> plot_ring::ys() const noexcept { return {_ys.data() + _oldest(), _size}; }

MM_UI_INLINE std::size_t plot_ring::_oldest() const noexcept { return (_head + _capacity - _size) % _capacity; }
#endif

// Colour scale and heatmap ---------------------------------------------------------

// The colour at `t` (0 to 1, clamped) on a ramp of evenly spaced stops. NaN gives the first stop.
[[nodiscard]] MM_UI_INLINE color color_ramp(std::span<color const> stops, double t) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE color color_ramp(std::span<color const> stops, double t) noexcept {
  if (stops.empty()) {
    return {};
  }
  if (stops.size() == 1U || !(t > 0.0)) {
    return stops.front();
  }
  if (t >= 1.0) {
    return stops.back();
  }
  auto const scaled = t * static_cast<double>(stops.size() - 1U);
  auto const k = std::min(static_cast<std::size_t>(scaled), stops.size() - 2U);
  return lerp(stops[k], stops[k + 1U], static_cast<float>(scaled - static_cast<double>(k)));
}
#endif

// Where `v` lies between `low` and `high` (0 to 1, clamped; on a log scale in log10). NaN for a
// value that is not finite (or not positive on a log scale). A range of no width gives 0.5.
[[nodiscard]] MM_UI_INLINE double scale_fraction(double v, double low, double high, bool log = false) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE double scale_fraction(double v, double low, double high, bool log) noexcept {
  if (!std::isfinite(v) || !std::isfinite(low) || !std::isfinite(high)) {
    return std::numeric_limits<double>::quiet_NaN();
  }
  if (log) {
    if (!(v > 0.0) || !(low > 0.0) || !(high > 0.0)) {
      return std::numeric_limits<double>::quiet_NaN();
    }
    v = std::log10(v);
    low = std::log10(low);
    high = std::log10(high);
  }
  if (!(low < high)) {
    return 0.5;
  }
  return std::clamp((v - low) / (high - low), 0.0, 1.0);
}
#endif

// The extremes of the finite values (NaN, NaN when there is none).
[[nodiscard]] MM_UI_INLINE std::pair<double, double> value_range(std::span<double const> values) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE std::pair<double, double> value_range(std::span<double const> values) noexcept {
  auto low = std::numeric_limits<double>::infinity();
  auto high = -std::numeric_limits<double>::infinity();
  for (auto const v : values) {
    if (std::isfinite(v)) {
      low = std::min(low, v);
      high = std::max(high, v);
    }
  }
  if (low > high) {
    return {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::quiet_NaN()};
  }
  return {low, high};
}
#endif

// The cells [first, last) of `count` cells (cell k covers [origin + k size, origin + (k + 1) size))
// that meet [v0, v1]. Empty (first == last) for a view with no cell or a bad value.
[[nodiscard]] MM_UI_INLINE std::pair<std::size_t, std::size_t> cell_range(double origin, double size, std::size_t count, double v0,
                                                                    double v1) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE std::pair<std::size_t, std::size_t> cell_range(
    double origin,
    double size,
    std::size_t count,
    double v0,
    double v1) noexcept {
  if (count == 0U || !(size > 0.0) || !std::isfinite(origin) || !std::isfinite(size) || !std::isfinite(v0) || !std::isfinite(v1) ||
      !(v0 <= v1)) {
    return {0U, 0U};
  }
  auto const a = std::floor((v0 - origin) / size);
  auto const b = std::ceil((v1 - origin) / size);
  auto const n = static_cast<double>(count);
  if (!(b > 0.0) || !(a < n)) {
    return {0U, 0U};
  }
  auto const first = static_cast<std::size_t>(std::max(a, 0.0));
  auto const last = static_cast<std::size_t>(std::min(b, n));
  return {first, std::max(first, last)};
}
#endif

// The cells [c0, c1) x [r0, r1) of a grid (`grid_cols` x `grid_rows`, row major) as blocks: at most
// `max_x` x `max_y` of them, each the mean of the finite values it covers (NaN when there is none).
// A grid that fits stays as it is (blocks of 1 x 1).
struct heat_grid {
  std::size_t cols{0};
  std::size_t rows{0};
  std::size_t step_c{1};  // cells across in a block
  std::size_t step_r{1};
  std::vector<double> values;  // rows x cols
};
MM_UI_INLINE void heatmap_reduce(std::span<double const> values, std::size_t grid_cols, std::size_t grid_rows, std::size_t c0, std::size_t c1,
                           std::size_t r0, std::size_t r1, std::size_t max_x, std::size_t max_y, heat_grid& out);
#ifdef MM_UI_BODIES
MM_UI_INLINE void heatmap_reduce(
    std::span<double const> values,
    std::size_t grid_cols,
    std::size_t grid_rows,
    std::size_t c0,
    std::size_t c1,
    std::size_t r0,
    std::size_t r1,
    std::size_t max_x,
    std::size_t max_y,
    heat_grid& out) {
  out.cols = out.rows = 0U;
  out.step_c = out.step_r = 1U;
  out.values.clear();
  c1 = std::min(c1, grid_cols);
  r1 = std::min(r1, grid_rows);
  if (grid_cols == 0U || grid_rows == 0U || grid_cols > values.size() / grid_rows || c0 >= c1 || r0 >= r1 || max_x == 0U || max_y == 0U) {
    return;
  }
  auto const across = c1 - c0;
  auto const down = r1 - r0;
  out.step_c = (across + max_x - 1U) / max_x;
  out.step_r = (down + max_y - 1U) / max_y;
  out.cols = (across + out.step_c - 1U) / out.step_c;
  out.rows = (down + out.step_r - 1U) / out.step_r;
  out.values.resize(out.cols * out.rows);
  for (std::size_t j = 0; j < out.rows; ++j) {
    for (std::size_t i = 0; i < out.cols; ++i) {
      auto sum = 0.0;
      auto n = std::size_t{0};
      auto const rb = r0 + j * out.step_r;
      auto const cb = c0 + i * out.step_c;
      for (auto r = rb; r < std::min(r1, rb + out.step_r); ++r) {
        for (auto c = cb; c < std::min(c1, cb + out.step_c); ++c) {
          auto const v = values[r * grid_cols + c];
          if (std::isfinite(v)) {
            sum += v;
            ++n;
          }
        }
      }
      out.values[j * out.cols + i] = n == 0U ? std::numeric_limits<double>::quiet_NaN() : sum / static_cast<double>(n);
    }
  }
}
#endif

// The points of a sparkline: `values` at evenly spaced places in [0, 1] (the first at 0, the last at 1)
// as (place, value). More than 2 values per column: each of `columns` columns keeps its lowest and
// highest value, in the order they came. A column with no finite value gives one (place, NaN) gap.
MM_UI_INLINE void sparkline_points(std::span<double const> values, std::size_t columns, std::vector<std::pair<double, double>>& out);
#ifdef MM_UI_BODIES
MM_UI_INLINE void sparkline_points(
    std::span<double const> values,
    std::size_t columns,
    std::vector<std::pair<double, double>>& out) {
  out.clear();
  auto const n = values.size();
  if (n == 0U) {
    return;
  }
  auto const place = [&](std::size_t i) { return n > 1U ? static_cast<double>(i) / static_cast<double>(n - 1U) : 0.5; };
  auto const nan = std::numeric_limits<double>::quiet_NaN();
  if (columns == 0U || n <= columns * 2U) {
    for (std::size_t i = 0; i < n; ++i) {
      out.emplace_back(place(i), std::isfinite(values[i]) ? values[i] : nan);
    }
    return;
  }
  for (std::size_t c = 0; c < columns; ++c) {
    auto const begin = c * n / columns;
    auto const end = (c + 1U) * n / columns;
    auto low = end;
    auto high = end;
    for (auto i = begin; i < end; ++i) {
      if (!std::isfinite(values[i])) {
        continue;
      }
      if (low == end || values[i] < values[low]) {
        low = i;
      }
      if (high == end || values[i] > values[high]) {
        high = i;
      }
    }
    if (low == end) {
      out.emplace_back(place(begin), nan);
      continue;
    }
    auto const first = std::min(low, high);
    auto const second = std::max(low, high);
    out.emplace_back(place(first), values[first]);
    if (second != first) {
      out.emplace_back(place(second), values[second]);
    }
  }
}
#endif

// Legend placement ------------------------------------------------------------------

enum class plot_corner : std::uint8_t { top_right, top_left, bottom_right, bottom_left };

// How many finite points fall in each corner box of the view (each `fw` x `fh` of the view, shares 0
// to 1), added to `counts`. About `budget` points are looked at (a stride over the series).
MM_UI_INLINE void count_in_corners(std::span<double const> xs, std::span<double const> ys, plot_view const& v, double fw, double fh,
                             std::array<std::size_t, 4>& counts, std::size_t budget = 4096U) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE void count_in_corners(
    std::span<double const> xs,
    std::span<double const> ys,
    plot_view const& v,
    double fw,
    double fh,
    std::array<std::size_t, 4>& counts,
    std::size_t budget) noexcept {
  auto const n = std::min(xs.size(), ys.size());
  if (n == 0U || !v.valid()) {
    return;
  }
  auto const stride = std::max<std::size_t>(1U, n / std::max<std::size_t>(budget, 1U));
  auto const right = v.x1 - (v.x1 - v.x0) * fw;
  auto const left = v.x0 + (v.x1 - v.x0) * fw;
  auto const top = v.y1 - (v.y1 - v.y0) * fh;
  auto const bottom = v.y0 + (v.y1 - v.y0) * fh;
  for (std::size_t i = 0; i < n; i += stride) {
    auto const x = xs[i];
    auto const y = ys[i];
    if (!std::isfinite(x) || !std::isfinite(y) || x < v.x0 || x > v.x1 || y < v.y0 || y > v.y1) {
      continue;
    }
    auto const is_right = x >= right;
    auto const is_left = x <= left;
    auto const is_top = y >= top;
    auto const is_bottom = y <= bottom;
    counts[static_cast<std::size_t>(plot_corner::top_right)] += is_right && is_top ? 1U : 0U;
    counts[static_cast<std::size_t>(plot_corner::top_left)] += is_left && is_top ? 1U : 0U;
    counts[static_cast<std::size_t>(plot_corner::bottom_right)] += is_right && is_bottom ? 1U : 0U;
    counts[static_cast<std::size_t>(plot_corner::bottom_left)] += is_left && is_bottom ? 1U : 0U;
  }
}
#endif

// The corner with the fewest points; a tie goes to the earlier one (top right first). Corners
// in `excluded` (a bit set by corner number) are not taken, unless all are excluded.
[[nodiscard]] MM_UI_INLINE plot_corner least_covered(std::array<std::size_t, 4> const& counts, unsigned excluded = 0U) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE plot_corner least_covered(std::array<std::size_t, 4> const& counts, unsigned excluded) noexcept {
  auto best = std::size_t{4};
  for (std::size_t k = 0; k < 4U; ++k) {
    if ((excluded >> k & 1U) != 0U) {
      continue;
    }
    if (best == 4U || counts[k] < counts[best]) {
      best = k;
    }
  }
  return best == 4U ? plot_corner::top_right : static_cast<plot_corner>(best);
}
#endif

// Gauge --------------------------------------------------------------------------------

// Where `value` lies between `low` and `high` (0 to 1, clamped; NaN and a bad range give 0).
[[nodiscard]] MM_UI_INLINE double gauge_fraction(double value, double low, double high) noexcept;
#ifdef MM_UI_BODIES
MM_UI_INLINE double gauge_fraction(double value, double low, double high) noexcept {
  if (!std::isfinite(value) || !std::isfinite(low) || !std::isfinite(high) || !(low < high)) {
    return 0.0;
  }
  return std::clamp((value - low) / (high - low), 0.0, 1.0);
}
#endif

// `count` + 1 points on an arc (angles in radians, 0 to the right, positive clockwise on the screen).
MM_UI_INLINE void arc_points(vec2 centre, float radius, double a0, double a1, int count, std::vector<vec2>& out);
#ifdef MM_UI_BODIES
MM_UI_INLINE void arc_points(
    vec2 centre,
    float radius,
    double a0,
    double a1,
    int count,
    std::vector<vec2>& out) {
  out.clear();
  count = std::clamp(count, 1, 1024);
  for (auto k = 0; k <= count; ++k) {
    auto const a = a0 + (a1 - a0) * static_cast<double>(k) / static_cast<double>(count);
    out.push_back({centre.x + radius * static_cast<float>(std::cos(a)), centre.y + radius * static_cast<float>(std::sin(a))});
  }
}
#endif

}  // namespace mm::ui

#pragma once

#include <bit>
#include <cmath>
#include <cstdint>

namespace mm::ui {

// How a spring arrives. Both characters are exact, linear and settle in the
// same `response` time (5 % band, see spring::settle_constant_for).
//   settle: critically damped (zeta = 1), no overshoot. Layout must use it:
//           rectangles never overlap.
//   lively: underdamped (zeta = 0.65), one overshoot of 6.8 % of the distance
//           and a small swing back. For things where overshoot of a size or a
//           position is harmless (a drop preview, a glass pane). Never for
//           opacity (alpha would leave 0..1) unless the user clamps it.
enum class character : std::uint8_t { settle, lively };

inline constexpr float lively_zeta = 0.65F;

// Per frame values, computed once for a (dt, response, character) and shared
// by all springs with that triple, so a spring step is a few multiply-adds.
// The critical coefficients are the old (omega, decay), which keeps the
// critical results bit-identical to the old step. For lively a 2x2 matrix
// maps (offset, velocity) to the new ones.
struct spring_coeffs {
  float dt{0.0F};
  float omega{0.0F};  // natural frequency, 1 / s
  float decay{0.0F};  // settle: exp(-omega dt)
  float ee{0.0F}, ev{0.0F}, ve{0.0F}, vv{0.0F};  // lively matrix
  bool is_lively{false};
};

// Critically damped spring with an exact solution. The result does not
// depend on how the time is split into steps: step(a) then step(b) gives the
// same state as step(a + b), up to rounding. The velocity is kept when the
// target changes, so an interrupted motion does not jump.
//
// `response` is the time in which the distance to the target falls to 5 %
// of its start value (for a start at rest).
struct spring {
  float value{0.0F};
  float velocity{0.0F};
  float target{0.0F};

  // (1 + x) * exp(-x) = 0.05 at x = 4.744.
  static constexpr float settle_constant = 4.744F;
  // Lively: omega * T where T is the last time (from rest) the distance is
  // still >= 5 % of the start, for zeta = 0.65 (bisected: 5.030634).
  static constexpr float lively_constant = 5.0306F;

  [[nodiscard]] static constexpr float settle_constant_for(character c) noexcept {
    return c == character::lively ? lively_constant : settle_constant;
  }

  // dt <= 0 or response <= 0 give an all-zero struct (callers check these).
  [[nodiscard]] static spring_coeffs make_coeffs(float dt, float response,
                                                 character c = character::settle) noexcept {
    spring_coeffs k;
    k.dt = dt;
    if (!(dt > 0.0F) || !(response > 0.0F)) {
      return k;
    }
    k.omega = settle_constant_for(c) / response;
    if (c == character::settle) {
      k.decay = std::exp(-k.omega * dt);
      return k;
    }
    // e' = E (e c + (v + a e) s / wd), v' = E (v c - (a v + w^2 e) s / wd)
    auto const a = lively_zeta * k.omega;
    auto const wd = k.omega * std::sqrt(1.0F - lively_zeta * lively_zeta);
    auto const decay = std::exp(-a * dt);
    auto const ec = decay * std::cos(wd * dt);
    auto const es = decay * std::sin(wd * dt) / wd;
    k.decay = decay;
    k.ee = ec + a * es;
    k.ev = es;
    k.ve = -k.omega * k.omega * es;
    k.vv = ec - a * es;
    k.is_lively = true;
    return k;
  }

  void step(float dt, float response, character c) noexcept {
    if (!(dt > 0.0F)) {
      return;
    }
    if (!(response > 0.0F)) {
      value = target;
      velocity = 0.0F;
      return;
    }
    step_exact(make_coeffs(dt, response, c));
  }

  void step_exact(spring_coeffs const& k) noexcept {
    if (!k.is_lively) {
      step_exact(k.dt, k.omega, k.decay);
      return;
    }
    auto const offset = value - target;
    value = target + k.ee * offset + k.ev * velocity;
    velocity = k.ve * offset + k.vv * velocity;
  }

  void snap(float v) noexcept {
    value = v;
    velocity = 0.0F;
    target = v;
  }

  void step(float dt, float response) noexcept { step(dt, response, character::settle); }

  // Same step with the exponential factor given: `omega` is
  // settle_constant / response and `decay` is exp(-omega * dt). The caller
  // computes them once for many springs.
  void step_exact(float dt, float omega, float decay) noexcept {
    auto const offset = value - target;
    auto const slope = velocity + omega * offset;
    value = target + (offset + slope * dt) * decay;
    velocity = (velocity - omega * slope * dt) * decay;
  }

  // Exactly at the target and not moving.
  [[nodiscard]] bool resting() const noexcept {
    return std::bit_cast<std::uint32_t>(value) == std::bit_cast<std::uint32_t>(target) &&
           std::bit_cast<std::uint32_t>(velocity) == 0U;
  }

  [[nodiscard]] bool at_rest(float epsilon) const noexcept {
    return std::abs(value - target) < epsilon &&
           std::abs(velocity) < epsilon * 10.0F;
  }

  // Snaps to the target when it is close and slow. Returns true if the
  // spring still moves.
  bool settle(float epsilon) noexcept {
    if (at_rest(epsilon)) {
      snap(target);
      return false;
    }
    return true;
  }
};

}  // namespace mm::ui

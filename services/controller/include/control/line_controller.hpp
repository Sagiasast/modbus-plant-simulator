#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "control/pi.hpp"

namespace control {

inline constexpr std::size_t kPressZones = 3;

/// What the controller is asked to hold: the recipe of the product. It can be
/// changed while the controller runs.
struct Setpoints {
  double line_speed = 0.1;                                     ///< m/s, 6 m/min
  double oven = 333.15;                                        ///< K
  std::array<double, kPressZones> belt{328.15, 333.15, 333.15};  ///< K

  friend constexpr bool operator==(const Setpoints&, const Setpoints&) = default;

  /// Temperatures a line of this kind can be asked for: 0 to 200 degC.
  [[nodiscard]] constexpr bool valid() const noexcept {
    const auto in_range = [](double kelvin) { return kelvin >= 273.15 && kelvin <= 473.15; };
    return line_speed >= 0.0 && in_range(oven) && in_range(belt[0]) && in_range(belt[1]) &&
           in_range(belt[2]);
  }
};

/// What the controller reads from the plant each cycle.
///
/// Only the equipment temperatures are fed back. They are what a real line
/// measures. The cure of the foam is in here for the log and the tests: no
/// sensor reaches it on a real line, so it must not be a feedback signal.
struct Measurements {
  bool lockstep = false;         ///< the plant only runs granted steps
  bool comm_timeout = false;     ///< the plant has forced its heaters off
  double sim_time = 0.0;         ///< s
  std::uint32_t step_count = 0;  ///< simulation steps since the plant started
  double oven = 0.0;             ///< K
  std::array<double, kPressZones> belt{};  ///< K
  double face_press_exit = 0.0;  ///< K, bottom facing
  double cure_min_press_exit = 0.0;  ///< 0..1
};

/// What the controller writes to the plant each cycle.
struct Commands {
  double line_speed = 0.0;                         ///< m/s
  double oven_heater = 0.0;                        ///< 0..1
  std::array<double, kPressZones> press_heater{};  ///< 0..1
};

struct Gains {
  PiGains oven;
  PiGains belt;

  /// Tuned for the generic line of the plant model, by the SIMC rule for a
  /// process that is close to an integrator: full power heats the oven air by
  /// 0.15 K/s and a belt zone by 0.028 K/s.
  ///
  ///   kp = 1 / (rate * lambda),   Ti = 4 * lambda,   ki = kp / Ti
  ///
  /// with a closed-loop time constant lambda of 20 s for the oven and 30 s
  /// for the belts. Both are far above the 1 s control period.
  [[nodiscard]] static constexpr Gains reference() noexcept {
    return {.oven = {.kp = 0.33, .ki = 0.33 / 80.0}, .belt = {.kp = 1.2, .ki = 1.2 / 120.0}};
  }
};

/// Temperature control of the line: one PI loop for the oven and one for each
/// press zone. The line speed is passed through from the recipe.
///
/// The heaters can only heat. Where the curing foam warms a belt above its
/// setpoint the loop sits at 0 and the temperature stays above the setpoint.
class LineController {
 public:
  constexpr explicit LineController(Setpoints setpoints, Gains gains = Gains::reference()) noexcept
      : setpoints_{setpoints},
        oven_{gains.oven},
        belt_{PiController{gains.belt}, PiController{gains.belt}, PiController{gains.belt}} {}

  /// One control cycle. `dt` is the simulated time since the previous one [s].
  [[nodiscard]] constexpr Commands update(const Measurements& m, double dt) noexcept {
    Commands c;
    c.line_speed = setpoints_.line_speed;
    c.oven_heater = oven_.update(setpoints_.oven, m.oven, dt);
    for (std::size_t z = 0; z < kPressZones; ++z) {
      c.press_heater[z] = belt_[z].update(setpoints_.belt[z], m.belt[z], dt);
    }
    return c;
  }

  [[nodiscard]] constexpr const Setpoints& setpoints() const noexcept { return setpoints_; }

  /// New setpoints from the next cycle on. The integrators keep their state:
  /// a loop that is holding its temperature carries on from where it is.
  constexpr void set_setpoints(const Setpoints& setpoints) noexcept { setpoints_ = setpoints; }

 private:
  Setpoints setpoints_;
  PiController oven_;
  std::array<PiController, kPressZones> belt_;
};

}  // namespace control

#pragma once

namespace control {

/// Gains of one PI loop. The output is a heater command, 0..1.
struct PiGains {
  double kp;  ///< command per kelvin of error
  double ki;  ///< command per kelvin of error per second
};

/// PI controller with a limited output and anti-windup.
///
///   u = kp * e + I,   dI/dt = ki * e,   u limited to [0, 1]
///
/// A heater cannot do more than full power or less than nothing. While the
/// output sits at a limit the integral must not keep growing, or the loop
/// overshoots by however long the heat-up took. So the integral only moves
/// when the output is inside its range, or when the error drives it back
/// towards the range.
///
/// Plain arithmetic on a few doubles: no heap, no clock, no I/O. The same
/// code runs on a microcontroller.
class PiController {
 public:
  constexpr explicit PiController(PiGains gains) noexcept : gains_{gains} {}

  /// One control cycle. `dt` is the time since the previous cycle [s]; with
  /// dt = 0 only the proportional part acts.
  [[nodiscard]] constexpr double update(double setpoint, double measured, double dt) noexcept {
    const double error = setpoint - measured;
    const double candidate = integral_ + gains_.ki * error * dt;
    const double output = gains_.kp * error + candidate;
    if (output > 1.0) {
      if (error < 0.0) integral_ = candidate;  // on its way back down
      return 1.0;
    }
    if (output < 0.0) {
      if (error > 0.0) integral_ = candidate;  // on its way back up
      return 0.0;
    }
    integral_ = candidate;
    return output;
  }

  constexpr void reset() noexcept { integral_ = 0.0; }
  [[nodiscard]] constexpr double integral() const noexcept { return integral_; }

 private:
  PiGains gains_;
  double integral_ = 0.0;
};

}  // namespace control

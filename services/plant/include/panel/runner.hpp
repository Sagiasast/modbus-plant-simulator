#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <optional>

#include "panel/exchange.hpp"
#include "panel/line.hpp"
#include "panel/saw.hpp"

namespace panel {

/// Monotonic clock as the runner sees it. The real one sleeps; tests inject
/// one they move by hand, so timing behaviour is tested without waiting and
/// without depending on how busy the machine is.
class Clock {
 public:
  using time_point = std::chrono::steady_clock::time_point;
  using duration = std::chrono::steady_clock::duration;

  virtual ~Clock() = default;
  [[nodiscard]] virtual time_point now() = 0;
  virtual void sleep_until(time_point deadline) = 0;
};

class SteadyClock final : public Clock {
 public:
  [[nodiscard]] time_point now() override;
  void sleep_until(time_point deadline) override;
};

/// The foam formulation a register value stands for, if any.
[[nodiscard]] std::optional<Recipe> foam_recipe(std::uint16_t code);

struct RunnerStats {
  std::uint64_t steps = 0;
  std::uint32_t overruns = 0;   ///< steps that finished after their deadline
  double worst_lateness = 0.0;  ///< s
  bool comm_timeout = false;    ///< heaters currently forced off
};

/// Drives the plant model at a fixed step.
///
/// Free-running mode keeps an absolute schedule: deadline k is start +
/// k * period, so sleep jitter does not accumulate into drift. A step that
/// finishes late is counted. If it is more than one period late the schedule
/// is re-anchored instead of bursting through the missed steps.
///
/// Lockstep mode ignores the clock: the plant runs exactly the steps a
/// client has granted and then stands still. This is what makes
/// software-in-the-loop tests repeatable.
///
/// The model is only ever touched from the thread that calls iterate().
class Runner {
 public:
  /// @param step simulated time per step [s]
  Runner(PanelLine& line, Exchange& exchange, Clock& clock, double step = 0.1);

  /// One pass: fetch commands, run one step if one is due, publish the
  /// measurements, wait for the deadline. Returns false if no step ran
  /// (lockstep mode with nothing granted).
  ///
  /// With `stop` given, the wait for the deadline is cut into short pieces
  /// and ends early once it is set, so a long period (a slow time scale)
  /// does not delay shutdown.
  bool iterate(const std::atomic<bool>* stop = nullptr);

  /// Call iterate() until `stop` is set.
  void run(const std::atomic<bool>& stop);

  [[nodiscard]] const RunnerStats& stats() const noexcept { return stats_; }
  [[nodiscard]] std::uint32_t steps_pending() const noexcept { return budget_; }
  [[nodiscard]] const Saw& saw() const noexcept { return saw_; }

 private:
  void apply(const Exchange::HoldingImage& holding, std::uint64_t commands);
  void wait_until(Clock::time_point deadline, const std::atomic<bool>* stop);
  void publish(bool lockstep);

  PanelLine& line_;
  Exchange& exchange_;
  Clock& clock_;
  double step_;
  Saw saw_;

  // Sensor positions along the line [m].
  double oven_exit_;
  double before_laydown_;
  double press_exit_;

  std::uint32_t budget_ = 0;  ///< granted steps not yet run
  bool anchored_ = false;     ///< a free-running schedule is in progress
  Clock::time_point deadline_{};
  std::uint64_t seen_writes_ = 0;
  std::uint64_t seen_commands_ = 0;
  double last_command_time_ = 0.0;  ///< simulated time of the last command write
  std::uint16_t foam_;              ///< the foam register as last acted on
  RunnerStats stats_;
};

}  // namespace panel

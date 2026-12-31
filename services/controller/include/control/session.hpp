#pragma once

#include <cstdint>
#include <span>
#include <stdexcept>

#include "control/codec.hpp"
#include "control/line_controller.hpp"

namespace control {

/// The connection to the plant failed or the plant answered with something
/// the controller cannot work with.
class LinkError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

/// The plant as the controller reaches it. Modbus TCP in the service, a fake
/// in the tests, Modbus RTU on the microcontroller later.
class PlantLink {
 public:
  virtual ~PlantLink() = default;
  /// Every input register, from one simulation step. @throws LinkError
  virtual void read_inputs(InputImage& out) = 0;
  /// Write holding registers starting at `address`. @throws LinkError
  virtual void write_holding(std::uint16_t address, std::span<const std::uint16_t> values) = 0;
  /// Read holding registers starting at `address`. @throws LinkError
  virtual void read_holding(std::uint16_t address, std::span<std::uint16_t> out) = 0;
};

struct SessionConfig {
  /// Plant steps per control cycle: 10 steps of 0.1 s make a 1 s period.
  std::uint32_t period_steps = 10;
  /// Written to the plant's `comm_timeout` [s]: without a command for this
  /// long the plant switches its heaters off by itself. 0 turns that off.
  double comm_timeout = 5.0;
  /// Write the controller's own setpoints to the plant when it first
  /// connects, whatever the plant holds. For a recipe given at start-up.
  /// Otherwise setpoints the plant already holds are taken over.
  bool publish_setpoints = false;
  /// Stop once the plant has reached this simulated time [s], leaving the
  /// commands as they are. 0: run until stopped. For test scenarios.
  double until = 0.0;
};

/// The controller's cycle against a plant, without sockets or a clock.
///
/// **The controller takes its time from the plant.** It never looks at a
/// clock of its own: a cycle is due when the plant's step count has advanced
/// by `period_steps`, and the time step of the control law is the simulated
/// time that has passed. So it behaves the same at any `time_scale`.
///
/// **In lockstep the controller owns time.** After writing its commands it
/// grants the plant exactly one period of steps and waits for them. Commands
/// then always land on the same step, and a run of plant and controller is
/// repeatable bit for bit. Nothing else should grant steps while it runs.
///
/// **Commands are written every cycle**, changed or not. That write is the
/// sign of life the plant's communication timeout watches.
///
/// **Setpoints live in the plant's registers.** The controller reads them
/// before every cycle, so whoever operates the line can change them while it
/// runs, and the registers always show what the controller is working to:
/// it writes its own there if the plant has none, or holds impossible ones.
class Session {
 public:
  enum class Poll {
    Waiting,   ///< no cycle due yet
    Cycled,    ///< read, computed, wrote
    Finished,  ///< `until` reached, nothing written
  };

  Session(PlantLink& link, LineController& controller, SessionConfig config);

  /// Read the plant once and run a control cycle if one is due. The first
  /// call after construction or restart() also checks the register map
  /// version and sets the plant's communication timeout.
  /// @throws LinkError
  Poll poll();

  /// The link was lost and re-established: greet the plant again and run the
  /// next cycle at once. The integrators keep their state.
  void restart() noexcept { greeted_ = false; }

  /// Orderly stop: heaters off, line speed as it is. @throws LinkError
  void shut_down();

  [[nodiscard]] const Measurements& measurements() const noexcept { return last_; }
  [[nodiscard]] const Commands& commands() const noexcept { return commands_; }
  [[nodiscard]] std::uint64_t cycles() const noexcept { return cycles_; }
  /// How often new setpoints were taken over from the plant.
  [[nodiscard]] std::uint64_t setpoint_changes() const noexcept { return setpoint_changes_; }

 private:
  /// Bring the controller and the plant's setpoint registers in line.
  void sync_setpoints(bool greeting);
  void publish_setpoints();

  PlantLink& link_;
  LineController& controller_;
  SessionConfig config_;

  bool greeted_ = false;
  bool first_cycle_ = true;
  std::uint32_t cycle_step_ = 0;  ///< plant step count at the last cycle
  double cycle_time_ = 0.0;       ///< simulated time at the last cycle
  Measurements last_;
  Commands commands_;
  std::uint64_t cycles_ = 0;
  std::uint64_t setpoint_changes_ = 0;
};

}  // namespace control

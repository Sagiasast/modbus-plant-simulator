#include "control/session.hpp"

#include <string>

namespace control {

namespace reg = panel::reg;

Session::Session(PlantLink& link, LineController& controller, SessionConfig config)
    : link_{link}, controller_{controller}, config_{config} {
  if (config_.period_steps == 0 || config_.period_steps > 60000) {
    throw std::invalid_argument{"Session: the period must be 1 to 60000 steps"};
  }
  if (config_.comm_timeout < 0.0 || config_.until < 0.0) {
    throw std::invalid_argument{"Session: times must not be negative"};
  }
}

Session::Poll Session::poll() {
  InputImage raw{};
  link_.read_inputs(raw);

  if (!greeted_) {
    if (raw[reg::input::kMapVersion] != reg::kMapVersion) {
      throw LinkError{"the plant speaks register map version " +
                      std::to_string(raw[reg::input::kMapVersion]) + ", this controller version " +
                      std::to_string(reg::kMapVersion)};
    }
    const std::uint16_t timeout = reg::encode(config_.comm_timeout, reg::kTimeoutScale);
    link_.write_holding(reg::holding::kCommTimeout, {&timeout, 1});
    greeted_ = true;
    first_cycle_ = true;
  }

  const Measurements m = decode(raw);
  last_ = m;

  // A step count that went backwards is a plant that was restarted.
  if (m.step_count < cycle_step_) first_cycle_ = true;
  if (!first_cycle_ && m.step_count - cycle_step_ < config_.period_steps) return Poll::Waiting;

  if (config_.until > 0.0 && m.sim_time >= config_.until) return Poll::Finished;

  const double dt = first_cycle_ ? 0.0 : m.sim_time - cycle_time_;
  commands_ = controller_.update(m, dt > 0.0 ? dt : 0.0);
  const CommandImage image = encode(commands_);
  link_.write_holding(reg::holding::kLineSpeed, image);
  if (m.lockstep) {
    // The plant stands still until this grant, so the commands above are in
    // place before the first of these steps.
    const auto grant = static_cast<std::uint16_t>(config_.period_steps);
    link_.write_holding(reg::holding::kStepGrant, {&grant, 1});
  }

  first_cycle_ = false;
  cycle_step_ = m.step_count;
  cycle_time_ = m.sim_time;
  ++cycles_;
  return Poll::Cycled;
}

void Session::shut_down() {
  commands_.oven_heater = 0.0;
  commands_.press_heater.fill(0.0);
  const std::array<std::uint16_t, 1 + kPressZones> off{};
  link_.write_holding(reg::holding::kOvenHeater, off);
}

}  // namespace control

#pragma once

#include <array>
#include <cstdint>
#include <span>

#include "control/line_controller.hpp"
#include "panel/registers.hpp"

/// The controller's side of the register map: raw registers to engineering
/// values and back. The map itself is the plant's `panel/registers.hpp`, the
/// one contract both services are built from.
namespace control {

static_assert(kPressZones == panel::reg::kPressZones);

using InputImage = std::array<std::uint16_t, panel::reg::input::kCount>;

/// Line speed and the four heater commands, as they sit in holding registers
/// 0 to 4.
inline constexpr std::size_t kCommandRegisters = 2 + kPressZones;
using CommandImage = std::array<std::uint16_t, kCommandRegisters>;

[[nodiscard]] constexpr Measurements decode(const InputImage& raw) noexcept {
  namespace reg = panel::reg;
  Measurements m;
  m.lockstep = (raw[reg::input::kStatus] & reg::kStatusLockstep) != 0;
  m.comm_timeout = (raw[reg::input::kStatus] & reg::kStatusCommTimeout) != 0;
  m.sim_time =
      reg::decode32(raw[reg::input::kSimTime], raw[reg::input::kSimTime + 1]) / reg::kSimTimeScale;
  m.step_count = reg::decode32(raw[reg::input::kStepCount], raw[reg::input::kStepCount + 1]);
  m.oven = reg::decode(raw[reg::input::kOvenTemperature], reg::kTemperatureScale);
  for (std::size_t z = 0; z < kPressZones; ++z) {
    m.belt[z] = reg::decode(raw[reg::input::kBeltTemperature + z], reg::kTemperatureScale);
  }
  m.face_press_exit = reg::decode(raw[reg::input::kFaceBottomPressExit], reg::kTemperatureScale);
  m.cure_min_press_exit = reg::decode(raw[reg::input::kCureMinPressExit], reg::kFractionScale);
  return m;
}

/// Commands as holding registers, starting at `reg::holding::kLineSpeed`.
/// Values outside their range are saturated, so the plant never refuses them,
/// and a value that is not a number becomes 0: heater off.
[[nodiscard]] constexpr CommandImage encode(const Commands& c) noexcept {
  namespace reg = panel::reg;
  const auto fraction = [](double value) {
    return reg::encode(value > 1.0 ? 1.0 : value, reg::kFractionScale);
  };
  CommandImage raw{};
  raw[reg::holding::kLineSpeed] = reg::encode(c.line_speed, reg::kSpeedScale);
  raw[reg::holding::kOvenHeater] = fraction(c.oven_heater);
  for (std::size_t z = 0; z < kPressZones; ++z) {
    raw[reg::holding::kPressHeater + z] = fraction(c.press_heater[z]);
  }
  return raw;
}

}  // namespace control

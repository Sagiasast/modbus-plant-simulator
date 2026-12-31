#pragma once

#include <array>
#include <cstdint>
#include <optional>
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

/// Line speed, oven and belt setpoints, as they sit in holding registers 9 to
/// 13.
inline constexpr std::size_t kSetpointRegisters = 2 + kPressZones;
using SetpointImage = std::array<std::uint16_t, kSetpointRegisters>;

/// Setpoints as holding registers, starting at `reg::holding::kSetpointLineSpeed`.
[[nodiscard]] constexpr SetpointImage encode(const Setpoints& s) noexcept {
  namespace reg = panel::reg;
  SetpointImage raw{};
  raw[0] = reg::encode(s.line_speed, reg::kSpeedScale);
  raw[1] = reg::encode(s.oven, reg::kTemperatureScale);
  for (std::size_t z = 0; z < kPressZones; ++z) {
    raw[2 + z] = reg::encode(s.belt[z], reg::kTemperatureScale);
  }
  return raw;
}

/// The setpoints the plant holds, or nothing if nobody has set them yet: the
/// temperature registers are then all 0.
[[nodiscard]] constexpr std::optional<Setpoints> decode(const SetpointImage& raw) noexcept {
  namespace reg = panel::reg;
  if (raw[1] == 0 && raw[2] == 0 && raw[3] == 0 && raw[4] == 0) return std::nullopt;
  Setpoints s;
  s.line_speed = reg::decode(raw[0], reg::kSpeedScale);
  s.oven = reg::decode(raw[1], reg::kTemperatureScale);
  for (std::size_t z = 0; z < kPressZones; ++z) {
    s.belt[z] = reg::decode(raw[2 + z], reg::kTemperatureScale);
  }
  return s;
}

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

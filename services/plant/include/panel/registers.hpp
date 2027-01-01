#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <string_view>

/// The Modbus register map of the plant.
///
/// This is the contract between the plant and everything that talks to it:
/// controller, gateway, test scenarios and the ESP32. Change it only together
/// with kMapVersion and docs/register-map.md (written by
/// `plant_server --print-register-map`).
///
/// Conventions:
///   - a register holds an unsigned 16-bit integer: value * scale, rounded,
///     saturated to 0..65535;
///   - a 32-bit value takes two registers, high word first;
///   - temperatures are absolute, in 0.01 K.
namespace panel::reg {

inline constexpr std::uint16_t kMapVersion = 3;
inline constexpr std::size_t kPressZones = 3;

/// Holding registers (function codes 03, 06, 16): the commands the controller
/// writes, the settings of the plant service, and the recipe of the line.
///
/// The recipe is what the operator of the line chooses: the setpoints and the
/// foam. The setpoints are not used by the plant. It only keeps them:
/// whoever operates the line writes them, the controller reads them every
/// cycle. They are 0 until somebody has set them. The foam is used by the
/// plant itself: it is what the foam head lays from then on.
namespace holding {
inline constexpr std::uint16_t kLineSpeed = 0;
inline constexpr std::uint16_t kOvenHeater = 1;
inline constexpr std::uint16_t kPressHeater = 2;  ///< first of kPressZones
inline constexpr std::uint16_t kRunMode = 5;
inline constexpr std::uint16_t kStepGrant = 6;
inline constexpr std::uint16_t kTimeScale = 7;
inline constexpr std::uint16_t kCommTimeout = 8;
inline constexpr std::uint16_t kSetpointLineSpeed = 9;
inline constexpr std::uint16_t kSetpointOven = 10;
inline constexpr std::uint16_t kSetpointBelt = 11;  ///< first of kPressZones
inline constexpr std::uint16_t kFoam = 14;          ///< kFoamPur or kFoamPir
inline constexpr std::uint16_t kCount = 15;
}  // namespace holding

/// Input registers, measured by the plant (function code 04).
namespace input {
inline constexpr std::uint16_t kMapVersion = 0;
inline constexpr std::uint16_t kStatus = 1;
inline constexpr std::uint16_t kSimTime = 2;    ///< 2 registers
inline constexpr std::uint16_t kStepCount = 4;  ///< 2 registers
inline constexpr std::uint16_t kStepsPending = 6;
inline constexpr std::uint16_t kOvenTemperature = 7;
inline constexpr std::uint16_t kBeltTemperature = 8;  ///< first of kPressZones
inline constexpr std::uint16_t kSheetOvenExit = 11;
inline constexpr std::uint16_t kSheetLaydown = 12;
inline constexpr std::uint16_t kFaceBottomPressExit = 13;
inline constexpr std::uint16_t kFaceTopPressExit = 14;
inline constexpr std::uint16_t kCorePressExit = 15;
inline constexpr std::uint16_t kCureMinPressExit = 16;
inline constexpr std::uint16_t kCureCorePressExit = 17;
inline constexpr std::uint16_t kOvenPower = 18;
inline constexpr std::uint16_t kPressPower = 19;  ///< first of kPressZones
inline constexpr std::uint16_t kLineSpeed = 22;
inline constexpr std::uint16_t kProducedLength = 23;  ///< 2 registers
inline constexpr std::uint16_t kOverruns = 25;
inline constexpr std::uint16_t kWorstLateness = 26;
inline constexpr std::uint16_t kFoamLaydown = 27;
inline constexpr std::uint16_t kFoamPressExit = 28;
inline constexpr std::uint16_t kCount = 29;
}  // namespace input

// register = value * scale
inline constexpr double kTemperatureScale = 100.0;  ///< K        -> 0.01 K
inline constexpr double kSpeedScale = 1000.0;       ///< m/s      -> mm/s
inline constexpr double kFractionScale = 10000.0;   ///< 0..1     -> 0.01 %
inline constexpr double kPowerScale = 0.1;          ///< W        -> 10 W
inline constexpr double kTimeScaleScale = 100.0;    ///< factor   -> percent
inline constexpr double kTimeoutScale = 10.0;       ///< s        -> 0.1 s
inline constexpr double kSimTimeScale = 1000.0;     ///< s        -> ms
inline constexpr double kLengthScale = 100.0;       ///< m        -> cm
inline constexpr double kLatenessScale = 10000.0;   ///< s        -> 0.1 ms

inline constexpr std::uint16_t kStatusLockstep = 1U << 0;     ///< run mode is lockstep
inline constexpr std::uint16_t kStatusCommTimeout = 1U << 1;  ///< heaters forced off

inline constexpr std::uint16_t kModeFreeRunning = 0;
inline constexpr std::uint16_t kModeLockstep = 1;

/// Foam formulations, as the registers name them.
inline constexpr std::uint16_t kFoamNone = 0;  ///< no foam chemistry, or bare sheets
inline constexpr std::uint16_t kFoamPur = 1;
inline constexpr std::uint16_t kFoamPir = 2;

/// Engineering value to register: scaled, rounded, saturated. NaN gives 0.
[[nodiscard]] constexpr std::uint16_t encode(double value, double scale) noexcept {
  const double scaled = value * scale + 0.5;
  if (!(scaled > 0.0)) return 0;
  if (scaled >= 65535.0) return 65535;
  return static_cast<std::uint16_t>(scaled);
}

[[nodiscard]] constexpr double decode(std::uint16_t raw, double scale) noexcept {
  return static_cast<double>(raw) / scale;
}

/// 32-bit value into two registers, high word first, saturated.
constexpr void encode32(double value, double scale, std::uint16_t& high,
                        std::uint16_t& low) noexcept {
  const double scaled = value * scale + 0.5;
  std::uint32_t raw = 0;
  if (scaled >= 4294967295.0) {
    raw = 4294967295U;
  } else if (scaled > 0.0) {
    raw = static_cast<std::uint32_t>(scaled);
  }
  high = static_cast<std::uint16_t>(raw >> 16);
  low = static_cast<std::uint16_t>(raw & 0xFFFFU);
}

[[nodiscard]] constexpr std::uint32_t decode32(std::uint16_t high, std::uint16_t low) noexcept {
  return (static_cast<std::uint32_t>(high) << 16) | low;
}

/// One line of the documented map.
struct RegisterInfo {
  std::uint16_t address;
  std::uint16_t width;  ///< registers occupied
  std::string_view name;
  std::string_view unit;
  std::string_view description;
};

[[nodiscard]] const std::array<RegisterInfo, 11>& holding_map() noexcept;
[[nodiscard]] const std::array<RegisterInfo, 22>& input_map() noexcept;

/// The map as the Markdown document kept in docs/register-map.md.
void print_markdown(std::ostream& out);

/// The map as Go source, kept in
/// services/gateway/internal/registers/registers_gen.go. The gateway is built
/// from that file, so the Go service cannot drift from this header.
void print_go(std::ostream& out);

}  // namespace panel::reg

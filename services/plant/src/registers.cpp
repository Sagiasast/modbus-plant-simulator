#include "panel/registers.hpp"

#include <ostream>
#include <string>

namespace panel::reg {

const std::array<RegisterInfo, 13>& holding_map() noexcept {
  static constexpr std::array<RegisterInfo, 13> map{{
      {holding::kLineSpeed, 1, "line_speed", "mm/s",
       "Line speed command. The plant clamps it to its maximum."},
      {holding::kOvenHeater, 1, "oven_heater", "0.01 %", "Oven heater command, 0 to 10000."},
      {holding::kPressHeater, kPressZones, "press_heater[0..2]", "0.01 %",
       "Heater command of each press zone, 0 to 10000."},
      {holding::kRunMode, 1, "run_mode", "-",
       "0: free running against the clock. 1: lockstep, the plant only runs granted steps."},
      {holding::kStepGrant, 1, "step_grant", "steps",
       "Write N to let the plant run N more steps in lockstep mode. Grants add up. Reads 0."},
      {holding::kTimeScale, 1, "time_scale", "%",
       "Speed of simulated time in free-running mode. 100: real time. 0: as fast as possible."},
      {holding::kCommTimeout, 1, "comm_timeout", "0.1 s",
       "Simulated time without a write to `line_speed` or a heater command after which the "
       "heaters are forced off. Reads do not count. 0: never."},
      {holding::kSetpointLineSpeed, 1, "setpoint_line_speed", "mm/s",
       "Line speed the controller is asked to run. Kept by the plant, not used by it."},
      {holding::kSetpointOven, 1, "setpoint_oven", "0.01 K",
       "Oven temperature the controller is asked to hold. 0: not set yet."},
      {holding::kSetpointBelt, kPressZones, "setpoint_belt[0..2]", "0.01 K",
       "Belt temperature of each press zone the controller is asked to hold. 0: not set yet."},
      {holding::kFoam, 1, "foam", "-",
       "Foam that is laid from now on. 1: PUR. 2: PIR. What is already in the press keeps its "
       "own. Reads 0 on a plant started without foam chemistry, which refuses 1 and 2."},
      {holding::kPanelLength, 1, "panel_length", "cm",
       "Length the saw cuts the panels to, 200 to 1200. The panel that is being cut keeps the "
       "length it was begun with."},
      {holding::kCureRequired, 1, "cure_required", "0.01 %",
       "Cure a panel needs at its least cured point when it is cut, 0 to 10000. A panel below "
       "it is counted as rejected."},
  }};
  return map;
}

const std::array<RegisterInfo, 32>& input_map() noexcept {
  static constexpr std::array<RegisterInfo, 32> map{{
      {input::kMapVersion, 1, "map_version", "-", "Version of this register map."},
      {input::kStatus, 1, "status", "bits",
       "Bit 0: lockstep mode. Bit 1: communication timeout, heaters forced off."},
      {input::kSimTime, 2, "sim_time", "ms", "Simulated time since start."},
      {input::kStepCount, 2, "step_count", "steps", "Simulation steps since start."},
      {input::kStepsPending, 1, "steps_pending", "steps",
       "Granted steps not yet run (lockstep mode)."},
      {input::kOvenTemperature, 1, "oven_temperature", "0.01 K",
       "Air temperature in the preheating oven."},
      {input::kBeltTemperature, kPressZones, "belt_temperature[0..2]", "0.01 K",
       "Belt temperature of each press zone."},
      {input::kSheetOvenExit, 1, "sheet_oven_exit", "0.01 K", "Bottom sheet at the oven exit."},
      {input::kSheetLaydown, 1, "sheet_laydown", "0.01 K",
       "Bottom sheet just before the foam lay-down."},
      {input::kFaceBottomPressExit, 1, "face_bottom_press_exit", "0.01 K",
       "Bottom facing at the press exit."},
      {input::kFaceTopPressExit, 1, "face_top_press_exit", "0.01 K",
       "Top facing at the press exit."},
      {input::kCorePressExit, 1, "core_press_exit", "0.01 K",
       "Foam mid-plane at the press exit. Simulator only: no sensor reaches it on a real line."},
      {input::kCureMinPressExit, 1, "cure_min_press_exit", "0.01 %",
       "Gelling conversion at the least cured point through the thickness, at the press exit. "
       "Simulator only."},
      {input::kCureCorePressExit, 1, "cure_core_press_exit", "0.01 %",
       "Gelling conversion at the mid-plane, at the press exit. Simulator only."},
      {input::kOvenPower, 1, "oven_power", "10 W", "Oven heater power."},
      {input::kPressPower, kPressZones, "press_power[0..2]", "10 W",
       "Heater power of each press zone."},
      {input::kLineSpeed, 1, "line_speed_actual", "mm/s", "Line speed after clamping."},
      {input::kProducedLength, 2, "produced_length", "cm",
       "Panel that has left the line since start."},
      {input::kOverruns, 1, "overruns", "steps",
       "Steps that finished after their deadline (free-running mode)."},
      {input::kWorstLateness, 1, "worst_lateness", "0.1 ms", "Largest lateness of a step so far."},
      {input::kFoamLaydown, 1, "foam_laydown", "-",
       "Foam that is being laid. 0: none. 1: PUR. 2: PIR."},
      {input::kFoamPressExit, 1, "foam_press_exit", "-",
       "Foam of the panel at the press exit, same values. After a change it follows "
       "`foam_laydown` one pass through the press later."},
      {input::kPanelsCut, 2, "panels_cut", "panels", "Panels the saw has cut since start."},
      {input::kPanelsRejected, 2, "panels_rejected", "panels",
       "Panels among them that were cut below `cure_required`."},
      {input::kStrandPastSaw, 1, "strand_past_saw", "cm",
       "Strand that has passed the saw since its last cut. The saw stands 1.5 m behind the "
       "press exit."},
      {input::kPanelLength, kPanelsKept, "panel_length[0..3]", "cm",
       "Length of the last four panels cut, the last one first. 0: no panel yet."},
      {input::kPanelCure, kPanelsKept, "panel_cure[0..3]", "0.01 %",
       "Gelling conversion of the same panels at their least cured point, as it passed the "
       "saw. Simulator only."},
      {input::kPanelStatus, kPanelsKept, "panel_status[0..3]", "-",
       "What became of the same panels. 0: no panel yet. 1: good. 2: rejected."},
      {input::kProfileFace, kProfilePoints, "profile_face[0..22]", "0.01 K",
       "Bottom sheet or facing along the line: a point every 2 m, the first at the oven "
       "entry, the last 44 m behind it."},
      {input::kProfileCore, kProfilePoints, "profile_core[0..22]", "0.01 K",
       "Foam mid-plane at the same places. Before the foam lay-down it is the bottom sheet. "
       "Simulator only."},
      {input::kProfileCure, kProfilePoints, "profile_cure[0..22]", "0.01 %",
       "Gelling conversion at the least cured point through the thickness, at the same "
       "places. Simulator only."},
      {input::kFoamFront, 1, "foam_front", "cm",
       "Where on the line the foam changes from `foam_laydown` to the one before it, from the "
       "oven entry. 0: all the foam on the line is the same."},
  }};
  return map;
}

namespace {

/// "belt_temperature[0..2]" to "BeltTemperature".
std::string go_name(std::string_view name) {
  std::string out;
  bool upper = true;
  for (const char c : name) {
    if (c == '[') break;
    if (c == '_') {
      upper = true;
      continue;
    }
    out += upper && c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
    upper = false;
  }
  return out;
}

template <std::size_t N>
void print_go_addresses(std::ostream& out, std::string_view prefix,
                        const std::array<RegisterInfo, N>& map) {
  for (const RegisterInfo& r : map) {
    out << "// " << prefix << go_name(r.name) << " [" << r.unit << "]: " << r.description;
    if (r.width > 1) out << " First of " << r.width << " registers.";
    out << "\nconst " << prefix << go_name(r.name) << " = " << r.address << "\n\n";
  }
}

void print_go_scale(std::ostream& out, std::string_view name, double scale,
                    std::string_view meaning) {
  out << "// " << name << ": " << meaning << ".\nconst " << name << " = " << scale;
  if (scale == static_cast<double>(static_cast<long long>(scale))) out << ".0";
  out << "\n\n";
}

template <std::size_t N>
void print_table(std::ostream& out, const std::array<RegisterInfo, N>& map) {
  out << "| Address | Name | Unit | Description |\n|---|---|---|---|\n";
  for (const RegisterInfo& r : map) {
    out << "| " << r.address;
    if (r.width > 1) out << " to " << r.address + r.width - 1;
    out << " | `" << r.name << "` | " << r.unit << " | " << r.description << " |\n";
  }
}

}  // namespace

void print_markdown(std::ostream& out) {
  out << "# Register map\n\n"
         "Version "
      << kMapVersion
      << ". Written by `plant_server --print-register-map`, do not edit by hand.\n\n"
         "The plant is a Modbus TCP server. This map is the contract between the plant and\n"
         "everything that talks to it: controller, gateway, test scenarios and the ESP32.\n\n"
         "- A register holds an unsigned 16-bit integer: the value in the unit given below,\n"
         "  rounded and saturated to 0 to 65535.\n"
         "- A 32-bit value takes two registers, high word first.\n"
         "- Temperatures are absolute. 0.01 K reaches 655.35 K, far above anything on the line.\n"
         "- Addresses are zero-based, as they appear in the protocol.\n\n"
         "## Holding registers: commands, settings and the recipe\n\n"
         "Read with function code 03, written with 06 or 16. A write of a value outside the\n"
         "stated range is refused with exception 03 and changes nothing.\n\n"
         "- Registers 0 to 4 are the commands. The controller writes them every cycle, and\n"
         "  only a write to them counts as a sign of life for `comm_timeout`.\n"
         "- Registers 5 to 8 are settings of the plant service.\n"
         "- Registers 9 to 13 are the setpoints. The plant does not use them. It keeps them\n"
         "  for the controller, which reads them every cycle, so they can be changed while\n"
         "  the controller runs. Writing them is not a sign of life.\n"
         "- Register 14 is the foam. Together with the setpoints it is the recipe of the line,\n"
         "  what its operator chooses. The plant acts on it itself: it is its foam head that\n"
         "  lays the foam. Writing it is not a sign of life either.\n"
         "- Registers 15 and 16 are the panel: what the saw behind the press cuts and what\n"
         "  it takes for good. The plant acts on them itself too.\n\n";
  print_table(out, holding_map());
  out << "\n## Input registers: measurements\n\n"
         "Read with function code 04. One read returns values from the same simulation step.\n\n";
  print_table(out, input_map());
  out << "\n## Running a test in lockstep\n\n"
         "1. Start the plant with `--lockstep`, so it stands at step 0. Writing `run_mode` = 1\n"
         "   to a running plant also works, but it stops at whatever step it had reached.\n"
         "2. Write the commands for the next interval.\n"
         "3. Write `step_grant` = N.\n"
         "4. Read the input registers until `steps_pending` is 0 and `step_count` has grown by "
         "N.\n\n"
         "The plant then stands still at an exact step, so the same sequence of writes gives\n"
         "the same measurements on every run.\n";
}

void print_go(std::ostream& out) {
  out << "// Code generated by `plant_server --print-register-map-go`. DO NOT EDIT.\n\n"
         "// Package registers is the Modbus register map of the plant, as Go constants.\n"
         "//\n"
         "// The source is services/plant/include/panel/registers.hpp. A test of the plant\n"
         "// fails if this file differs from what that header generates.\n"
         "//\n"
         "// A register holds an unsigned 16-bit integer: value * scale, rounded. A 32-bit\n"
         "// value takes two registers, high word first. Temperatures are absolute.\n"
         "package registers\n\n"
         "// MapVersion is the version of this register map.\n"
         "const MapVersion = "
      << kMapVersion
      << "\n\n"
         "// PressZones is the number of press zones the map has room for.\n"
         "const PressZones = "
      << kPressZones
      << "\n\n"
         "// Holding registers: commands, settings and the recipe. Function codes 03, 06\n"
         "// and 16.\n\n";
  print_go_addresses(out, "Holding", holding_map());
  out << "// HoldingCount is the number of holding registers.\nconst HoldingCount = "
      << holding::kCount
      << "\n\n"
         "// Input registers: measurements. Function code 04.\n\n";
  print_go_addresses(out, "Input", input_map());
  out << "// InputCount is the number of input registers.\nconst InputCount = " << input::kCount
      << "\n\n"
         "// Scales: register = value * scale.\n\n";
  print_go_scale(out, "TemperatureScale", kTemperatureScale, "K to 0.01 K");
  print_go_scale(out, "SpeedScale", kSpeedScale, "m/s to mm/s");
  print_go_scale(out, "FractionScale", kFractionScale, "0..1 to 0.01 %");
  print_go_scale(out, "PowerScale", kPowerScale, "W to 10 W");
  print_go_scale(out, "TimeScaleScale", kTimeScaleScale, "factor to percent");
  print_go_scale(out, "TimeoutScale", kTimeoutScale, "s to 0.1 s");
  print_go_scale(out, "SimTimeScale", kSimTimeScale, "s to ms");
  print_go_scale(out, "LengthScale", kLengthScale, "m to cm");
  print_go_scale(out, "LatenessScale", kLatenessScale, "s to 0.1 ms");
  out << "// StatusLockstep is the status bit for lockstep mode.\nconst StatusLockstep = "
      << kStatusLockstep
      << "\n\n"
         "// StatusCommTimeout is the status bit for heaters forced off by the\n"
         "// communication timeout.\nconst StatusCommTimeout = "
      << kStatusCommTimeout
      << "\n\n"
         "// ModeFreeRunning is the run mode that follows the clock.\nconst ModeFreeRunning = "
      << kModeFreeRunning
      << "\n\n"
         "// ModeLockstep is the run mode that only runs granted steps.\nconst ModeLockstep = "
      << kModeLockstep
      << "\n\n"
         "// FoamNone is the foam code of a plant without foam chemistry, and of bare sheets.\n"
         "const FoamNone = "
      << kFoamNone << "\n\n// FoamPur is the foam code of the PUR formulation.\nconst FoamPur = "
      << kFoamPur << "\n\n// FoamPir is the foam code of the PIR formulation.\nconst FoamPir = "
      << kFoamPir
      << "\n\n"
         "// PanelsKept is the number of cut panels the plant remembers, the last one first.\n"
         "const PanelsKept = "
      << kPanelsKept
      << "\n\n"
         "// ProfilePoints is the number of places along the line the profiles are taken at.\n"
         "const ProfilePoints = "
      << kProfilePoints << "\n\n";
  print_go_scale(out, "ProfileSpacing", kProfileSpacing,
                 "metres between two places of a profile, the first at the oven entry");
  out << "// PanelNone is the status of a place for a panel that has not been cut yet.\n"
         "const PanelNone = "
      << kPanelNone << "\n\n// PanelGood is the status of a panel that passed.\nconst PanelGood = "
      << kPanelGood
      << "\n\n// PanelRejected is the status of a panel cut below the required cure.\n"
         "const PanelRejected = "
      << kPanelRejected
      << "\n\n// PanelLengthMin is the shortest panel the saw cuts, in cm.\n"
         "const PanelLengthMin = "
      << kPanelLengthMin
      << "\n\n// PanelLengthMax is the longest panel the saw cuts, in cm.\n"
         "const PanelLengthMax = "
      << kPanelLengthMax << "\n";
}

}  // namespace panel::reg

#include "panel/runner.hpp"

#include <algorithm>
#include <stdexcept>
#include <thread>

namespace panel {

Clock::time_point SteadyClock::now() { return std::chrono::steady_clock::now(); }

void SteadyClock::sleep_until(time_point deadline) { std::this_thread::sleep_until(deadline); }

std::optional<Recipe> foam_recipe(std::uint16_t code) {
  switch (code) {
    case reg::kFoamPur:
      return Recipe::pur();
    case reg::kFoamPir:
      return Recipe::pir();
    default:
      return std::nullopt;
  }
}

Runner::Runner(PanelLine& line, Exchange& exchange, Clock& clock, double step)
    : line_{line},
      exchange_{exchange},
      clock_{clock},
      step_{step},
      saw_{line, reg::decode(reg::kPanelLengthDefault, reg::kLengthScale),
           reg::decode(reg::kCureRequiredDefault, reg::kFractionScale)},
      foam_{line.recipe_id()} {
  if (!(step > 0.0)) throw std::invalid_argument{"Runner: the step must be positive"};
  if (line.press_zone_count() > reg::kPressZones) {
    throw std::invalid_argument{"Runner: the register map has room for three press zones"};
  }
  const LineParams& p = line.params();
  oven_exit_ = p.oven.length;
  // One slice inside the section, so both slices a reading is interpolated
  // from are in it: the value never flips between bare sheet and panel.
  before_laydown_ = p.laydown_position() - p.slice_length;
  press_exit_ = p.laydown_position() + p.press_length() - p.slice_length;
  publish(false);
}

void Runner::apply(const Exchange::HoldingImage& holding, std::uint64_t commands) {
  using namespace reg;

  // Communication timeout. It lives here, on the plant side, because a
  // controller that has lost the link has no way left to switch anything off.
  // Only writes of line speed or heaters count. Reads and step grants do
  // not, so neither a polling gateway nor a test harness can keep it quiet,
  // and a lockstep run stays repeatable with a timeout set.
  if (commands != seen_commands_) {
    seen_commands_ = commands;
    last_command_time_ = line_.time();
  }
  const double timeout = decode(holding[holding::kCommTimeout], kTimeoutScale);
  stats_.comm_timeout = timeout > 0.0 && line_.time() - last_command_time_ > timeout;
  const double enable = stats_.comm_timeout ? 0.0 : 1.0;

  // The foam head. A change takes effect with the next cross-section that
  // reaches it; the panel already in the press is not touched. A line
  // without foam chemistry has nothing to change to, and its register is 0.
  if (holding[holding::kFoam] != foam_ && line_.params().recipe) {
    if (const std::optional<Recipe> recipe = foam_recipe(holding[holding::kFoam])) {
      foam_ = holding[holding::kFoam];
      line_.set_recipe(*recipe, foam_);
    }
  }

  // The saw. A register that is out of range cannot get here: the exchange
  // refuses the write.
  saw_.set_panel_length(decode(holding[holding::kPanelLength], kLengthScale));
  saw_.set_cure_required(decode(holding[holding::kCureRequired], kFractionScale));

  line_.set_line_speed(decode(holding[holding::kLineSpeed], kSpeedScale));
  line_.set_oven_heater(enable * decode(holding[holding::kOvenHeater], kFractionScale));
  for (std::size_t z = 0; z < line_.press_zone_count(); ++z) {
    line_.set_press_heater(z, enable * decode(holding[holding::kPressHeater + z], kFractionScale));
  }
}

void Runner::publish(bool lockstep) {
  using namespace reg;
  Exchange::InputImage image{};
  image[input::kMapVersion] = kMapVersion;
  image[input::kStatus] = static_cast<std::uint16_t>(
      (lockstep ? kStatusLockstep : 0U) | (stats_.comm_timeout ? kStatusCommTimeout : 0U));
  encode32(line_.time(), kSimTimeScale, image[input::kSimTime], image[input::kSimTime + 1]);
  encode32(static_cast<double>(stats_.steps), 1.0, image[input::kStepCount],
           image[input::kStepCount + 1]);
  image[input::kStepsPending] =
      static_cast<std::uint16_t>(std::min<std::uint32_t>(budget_, 65535U));

  image[input::kOvenTemperature] = encode(line_.oven().temperature, kTemperatureScale);
  image[input::kOvenPower] = encode(line_.oven().heater_power, kPowerScale);
  for (std::size_t z = 0; z < line_.press_zone_count(); ++z) {
    image[input::kBeltTemperature + z] = encode(line_.press_zone(z).temperature, kTemperatureScale);
    image[input::kPressPower + z] = encode(line_.press_zone(z).heater_power, kPowerScale);
  }

  image[input::kSheetOvenExit] = encode(line_.sample(oven_exit_).bottom, kTemperatureScale);
  image[input::kSheetLaydown] = encode(line_.sample(before_laydown_).bottom, kTemperatureScale);
  const ProductSample exit = line_.sample(press_exit_);
  image[input::kFaceBottomPressExit] = encode(exit.bottom, kTemperatureScale);
  image[input::kFaceTopPressExit] = encode(exit.top, kTemperatureScale);
  image[input::kCorePressExit] = encode(exit.core, kTemperatureScale);
  image[input::kCureMinPressExit] = encode(exit.cure_min, kFractionScale);
  image[input::kCureCorePressExit] = encode(exit.cure_core, kFractionScale);
  image[input::kFoamLaydown] = line_.recipe_id();
  image[input::kFoamPressExit] = exit.recipe_id;

  image[input::kLineSpeed] = encode(line_.line_speed(), kSpeedScale);
  encode32(line_.produced_length(), kLengthScale, image[input::kProducedLength],
           image[input::kProducedLength + 1]);
  image[input::kOverruns] =
      static_cast<std::uint16_t>(std::min<std::uint32_t>(stats_.overruns, 65535U));
  image[input::kWorstLateness] = encode(stats_.worst_lateness, kLatenessScale);

  encode32(static_cast<double>(saw_.cut()), 1.0, image[input::kPanelsCut],
           image[input::kPanelsCut + 1]);
  encode32(static_cast<double>(saw_.rejected()), 1.0, image[input::kPanelsRejected],
           image[input::kPanelsRejected + 1]);
  image[input::kStrandPastSaw] = encode(saw_.strand_past(), kLengthScale);
  for (std::size_t i = 0; i < kPanelsKept; ++i) {
    const CutPanel& panel = saw_.panel(i);
    image[input::kPanelLength + i] = encode(panel.length, kLengthScale);
    image[input::kPanelCure + i] = encode(panel.cure_min, kFractionScale);
    image[input::kPanelStatus + i] =
        !(panel.length > 0.0) ? kPanelNone : panel.rejected ? kPanelRejected : kPanelGood;
  }

  // The product along the line. Places behind the end of a short line read
  // as its end.
  for (std::size_t i = 0; i < kProfilePoints; ++i) {
    const ProductSample here = line_.sample(static_cast<double>(i) * kProfileSpacing);
    image[input::kProfileFace + i] = encode(here.bottom, kTemperatureScale);
    image[input::kProfileCore + i] = encode(here.core, kTemperatureScale);
    image[input::kProfileCure + i] = encode(here.cure_min, kFractionScale);
  }
  image[input::kFoamFront] = encode(line_.foam_front(), kLengthScale);

  exchange_.publish(image);
}

void Runner::wait_until(Clock::time_point deadline, const std::atomic<bool>* stop) {
  if (stop == nullptr) {
    clock_.sleep_until(deadline);
    return;
  }
  // In pieces, so a stop request is seen within one of them.
  constexpr auto kSlice = std::chrono::milliseconds{100};
  while (!stop->load(std::memory_order_relaxed)) {
    const Clock::time_point now = clock_.now();
    if (now >= deadline) return;
    clock_.sleep_until(std::min(deadline, now + kSlice));
  }
}

bool Runner::iterate(const std::atomic<bool>* stop) {
  const Exchange::Fetched fetched = exchange_.fetch();
  seen_writes_ = fetched.writes;
  budget_ += std::min<std::uint32_t>(fetched.granted, 0xFFFFFFFFU - budget_);

  const bool lockstep = fetched.holding[reg::holding::kRunMode] == reg::kModeLockstep;
  if (lockstep) {
    anchored_ = false;  // leaving lockstep later starts a fresh schedule
    if (budget_ == 0) {
      publish(true);  // show the mode and the empty budget
      return false;
    }
    --budget_;
  } else {
    budget_ = 0;  // grants only count in lockstep mode
  }

  apply(fetched.holding, fetched.commands);
  line_.step(step_);
  saw_.step(line_, step_);
  ++stats_.steps;

  if (lockstep) {
    publish(true);
    return true;
  }

  // Free running: hold the schedule.
  const double scale = reg::decode(fetched.holding[reg::holding::kTimeScale], reg::kTimeScaleScale);
  if (!(scale > 0.0)) {
    anchored_ = false;  // unthrottled: as fast as the machine goes
    publish(false);
    return true;
  }
  const auto period =
      std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(step_ / scale));
  const Clock::time_point now = clock_.now();
  if (!anchored_) {
    anchored_ = true;
    deadline_ = now + period;
  } else {
    deadline_ += period;
  }
  if (now > deadline_) {
    const Clock::duration late = now - deadline_;
    ++stats_.overruns;
    stats_.worst_lateness =
        std::max(stats_.worst_lateness, std::chrono::duration<double>(late).count());
    if (late > period) deadline_ = now;  // too far behind: do not burst to catch up
    publish(false);
    return true;
  }
  publish(false);
  wait_until(deadline_, stop);
  return true;
}

void Runner::run(const std::atomic<bool>& stop) {
  while (!stop.load(std::memory_order_relaxed)) {
    // In lockstep with nothing granted, sleep until a client writes. The
    // short limit keeps the stop flag responsive.
    if (!iterate(&stop)) exchange_.wait_for_write(seen_writes_, std::chrono::milliseconds{50});
  }
}

}  // namespace panel

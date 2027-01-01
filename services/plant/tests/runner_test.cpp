#include "panel/runner.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <thread>
#include <vector>

#include "panel/registers.hpp"

namespace {

using namespace std::chrono_literals;
using panel::Clock;
using panel::Exchange;
using panel::LineParams;
using panel::PanelLine;
using panel::Runner;
namespace reg = panel::reg;

// A clock the test moves by hand. Every look at it first adds `work`, the
// time the simulation step is pretending to have taken, and sleeping jumps
// straight to the deadline.
class FakeClock final : public Clock {
 public:
  duration work{0};
  std::vector<duration> sleeps;  ///< deadlines slept to, measured from the start

  [[nodiscard]] time_point now() override {
    current_ += work;
    return current_;
  }
  void sleep_until(time_point deadline) override {
    sleeps.push_back(deadline - time_point{});
    if (deadline > current_) current_ = deadline;
  }

 private:
  time_point current_{};
};

void write(Exchange& exchange, std::uint16_t address, std::uint16_t value) {
  ASSERT_EQ(exchange.write_holding(address, {&value, 1}), Exchange::WriteResult::Ok);
}

std::uint16_t input(const Exchange& exchange, std::uint16_t address) {
  std::uint16_t value = 0;
  EXPECT_TRUE(exchange.read_input(address, {&value, 1}));
  return value;
}

std::uint32_t input32(const Exchange& exchange, std::uint16_t address) {
  return reg::decode32(input(exchange, address), input(exchange, address + 1));
}

// Run every granted step.
void drain(Runner& runner) {
  while (runner.iterate()) {
  }
}

struct Rig {
  PanelLine line{LineParams::reference()};
  Exchange exchange;
  FakeClock clock;
  Runner runner{line, exchange, clock, 0.1};
};

// ---- free running: the schedule ------------------------------------------

TEST(Runner, HoldsAnAbsoluteScheduleWithoutDrift) {
  Rig rig;
  rig.clock.work = 10ms;  // each step takes 10 ms of the 100 ms period
  for (int k = 0; k < 5; ++k) EXPECT_TRUE(rig.runner.iterate());

  // The first deadline is one period after the first step finished. From then
  // on deadlines are exactly one period apart, whatever the step cost.
  const std::vector<Clock::duration> expected{110ms, 210ms, 310ms, 410ms, 510ms};
  EXPECT_EQ(rig.clock.sleeps, expected);
  EXPECT_EQ(rig.runner.stats().overruns, 0U);
  EXPECT_NEAR(rig.line.time(), 0.5, 1e-12);
}

TEST(Runner, CountsALateStepAndCatchesUp) {
  Rig rig;
  rig.clock.work = 10ms;
  rig.runner.iterate();  // sleeps to 110 ms
  rig.clock.work = 150ms;
  rig.runner.iterate();  // done at 260 ms, deadline was 210 ms
  EXPECT_EQ(rig.runner.stats().overruns, 1U);
  EXPECT_NEAR(rig.runner.stats().worst_lateness, 0.050, 1e-9);
  EXPECT_EQ(rig.clock.sleeps.size(), 1U);  // no sleep after the late step

  rig.clock.work = 10ms;
  rig.runner.iterate();  // done at 270 ms: back on the original grid
  EXPECT_EQ(rig.clock.sleeps.back(), Clock::duration{310ms});
  EXPECT_EQ(rig.runner.stats().overruns, 1U);
  EXPECT_EQ(input(rig.exchange, reg::input::kOverruns), 1);
  EXPECT_EQ(input(rig.exchange, reg::input::kWorstLateness), 500);  // 50.0 ms
}

TEST(Runner, ReanchorsInsteadOfBurstingWhenFarBehind) {
  Rig rig;
  rig.clock.work = 10ms;
  rig.runner.iterate();  // sleeps to 110 ms
  rig.clock.work = 500ms;
  rig.runner.iterate();  // done at 610 ms, deadline was 210 ms: four periods behind
  EXPECT_EQ(rig.runner.stats().overruns, 1U);

  rig.clock.work = 10ms;
  rig.runner.iterate();  // done at 620 ms
  // A burst would run with no sleep until 610 ms is caught up. Instead the
  // schedule restarts from where the late step ended.
  EXPECT_EQ(rig.clock.sleeps.back(), Clock::duration{710ms});
  EXPECT_EQ(rig.runner.stats().overruns, 1U);
}

TEST(Runner, TimeScaleChangesThePeriodNotTheStep) {
  Rig rig;
  write(rig.exchange, reg::holding::kTimeScale, 200);  // twice real time
  rig.clock.work = 1ms;
  for (int k = 0; k < 3; ++k) rig.runner.iterate();
  const std::vector<Clock::duration> expected{51ms, 101ms, 151ms};
  EXPECT_EQ(rig.clock.sleeps, expected);
  EXPECT_NEAR(rig.line.time(), 0.3, 1e-12);  // still 0.1 s of simulation per step
}

TEST(Runner, UnthrottledNeverSleeps) {
  Rig rig;
  write(rig.exchange, reg::holding::kTimeScale, 0);
  for (int k = 0; k < 100; ++k) EXPECT_TRUE(rig.runner.iterate());
  EXPECT_TRUE(rig.clock.sleeps.empty());
  EXPECT_EQ(rig.runner.stats().steps, 100U);
  EXPECT_EQ(rig.runner.stats().overruns, 0U);
}

// ---- lockstep ---------------------------------------------------------------

TEST(Runner, LockstepRunsExactlyTheGrantedSteps) {
  Rig rig;
  write(rig.exchange, reg::holding::kRunMode, reg::kModeLockstep);
  EXPECT_FALSE(rig.runner.iterate());  // nothing granted: stands still
  EXPECT_EQ(rig.runner.stats().steps, 0U);
  EXPECT_EQ(input(rig.exchange, reg::input::kStatus) & reg::kStatusLockstep, reg::kStatusLockstep);

  write(rig.exchange, reg::holding::kStepGrant, 5);
  int ran = 0;
  while (rig.runner.iterate()) ++ran;
  EXPECT_EQ(ran, 5);
  EXPECT_FALSE(rig.runner.iterate());
  EXPECT_TRUE(rig.clock.sleeps.empty());  // the clock plays no part

  EXPECT_EQ(input32(rig.exchange, reg::input::kStepCount), 5U);
  EXPECT_EQ(input32(rig.exchange, reg::input::kSimTime), 500U);  // ms
  EXPECT_EQ(input(rig.exchange, reg::input::kStepsPending), 0);
  EXPECT_EQ(input(rig.exchange, reg::input::kMapVersion), reg::kMapVersion);
}

TEST(Runner, GrantsWrittenWhileRunningAreAdded) {
  Rig rig;
  write(rig.exchange, reg::holding::kRunMode, reg::kModeLockstep);
  write(rig.exchange, reg::holding::kStepGrant, 3);
  EXPECT_TRUE(rig.runner.iterate());
  EXPECT_EQ(input(rig.exchange, reg::input::kStepsPending), 2);
  write(rig.exchange, reg::holding::kStepGrant, 4);
  drain(rig.runner);
  EXPECT_EQ(rig.runner.stats().steps, 7U);
}

TEST(Runner, LeavingLockstepDropsUnusedGrants) {
  Rig rig;
  write(rig.exchange, reg::holding::kRunMode, reg::kModeLockstep);
  write(rig.exchange, reg::holding::kStepGrant, 1000);
  rig.runner.iterate();
  write(rig.exchange, reg::holding::kRunMode, reg::kModeFreeRunning);
  rig.runner.iterate();
  EXPECT_EQ(rig.runner.steps_pending(), 0U);
  write(rig.exchange, reg::holding::kRunMode, reg::kModeLockstep);
  EXPECT_FALSE(rig.runner.iterate());  // the old grant is gone
}

TEST(Runner, SameCommandScriptGivesIdenticalMeasurements) {
  const auto run = [] {
    Rig rig;
    std::vector<Exchange::InputImage> images;
    write(rig.exchange, reg::holding::kRunMode, reg::kModeLockstep);
    write(rig.exchange, reg::holding::kLineSpeed, 100);
    for (int round = 0; round < 20; ++round) {
      write(rig.exchange, reg::holding::kOvenHeater, static_cast<std::uint16_t>(500 * round));
      write(rig.exchange, reg::holding::kPressHeater + 1,
            static_cast<std::uint16_t>(10000 - 400 * round));
      write(rig.exchange, reg::holding::kStepGrant, static_cast<std::uint16_t>(37 + round));
      drain(rig.runner);
      Exchange::InputImage image{};
      EXPECT_TRUE(rig.exchange.read_input(0, image));
      images.push_back(image);
    }
    return images;
  };
  EXPECT_EQ(run(), run());
}

// ---- commands and measurements ----------------------------------------------

TEST(Runner, HeaterCommandWarmsItsBeltAndShowsInTheRegisters) {
  Rig rig;
  write(rig.exchange, reg::holding::kRunMode, reg::kModeLockstep);
  write(rig.exchange, reg::holding::kPressHeater + 1, 10000);
  rig.runner.iterate();
  const std::uint16_t before = input(rig.exchange, reg::input::kBeltTemperature + 1);
  EXPECT_EQ(before, 29315);  // 293.15 K

  write(rig.exchange, reg::holding::kStepGrant, 600);  // 60 s at full power
  drain(rig.runner);
  // 40 kW into 1.44 MJ/K for 60 s is 1.67 K, less a little loss.
  const int rise = input(rig.exchange, reg::input::kBeltTemperature + 1) - before;
  EXPECT_GT(rise, 150);
  EXPECT_LT(rise, 167);
  EXPECT_EQ(input(rig.exchange, reg::input::kPressPower + 1), 4000);  // 40 kW in units of 10 W
  EXPECT_EQ(input(rig.exchange, reg::input::kPressPower), 0);
  EXPECT_NEAR(input(rig.exchange, reg::input::kBeltTemperature), before, 2);
}

TEST(Runner, LineSpeedIsScaledAndClamped) {
  Rig rig;
  write(rig.exchange, reg::holding::kRunMode, reg::kModeLockstep);
  write(rig.exchange, reg::holding::kLineSpeed, 100);
  write(rig.exchange, reg::holding::kStepGrant, 1);
  drain(rig.runner);
  EXPECT_DOUBLE_EQ(rig.line.line_speed(), 0.1);
  EXPECT_EQ(input(rig.exchange, reg::input::kLineSpeed), 100);

  write(rig.exchange, reg::holding::kLineSpeed, 9000);  // 9 m/s: far beyond the line
  write(rig.exchange, reg::holding::kStepGrant, 1);
  drain(rig.runner);
  EXPECT_EQ(input(rig.exchange, reg::input::kLineSpeed), 250);
}

TEST(Runner, ProductMeasurementsAppearOnceFoamReachesThePressExit) {
  Rig rig;
  write(rig.exchange, reg::holding::kRunMode, reg::kModeLockstep);
  write(rig.exchange, reg::holding::kLineSpeed, 200);
  write(rig.exchange, reg::holding::kStepGrant, 2500);  // 250 s: 50 m of travel
  drain(rig.runner);
  // Fresh foam has passed the whole press: hot core, cured, panel produced.
  EXPECT_GT(input(rig.exchange, reg::input::kCorePressExit), 38000);     // above 380 K
  EXPECT_GT(input(rig.exchange, reg::input::kCureCorePressExit), 9000);  // above 90 %
  EXPECT_LE(input(rig.exchange, reg::input::kCureMinPressExit),
            input(rig.exchange, reg::input::kCureCorePressExit));
  EXPECT_NEAR(input32(rig.exchange, reg::input::kProducedLength), 5000U, 50U);  // cm
}

// ---- the foam ------------------------------------------------------------------

// A plant started with PUR, as plant_server builds it.
struct FoamRig {
  static LineParams params() {
    LineParams p = LineParams::reference();
    p.recipe_id = reg::kFoamPur;
    return p;
  }
  PanelLine line{params()};
  Exchange exchange{reg::kFoamPur};
  FakeClock clock;
  Runner runner{line, exchange, clock, 0.1};
};

TEST(Runner, EveryFoamOfTheRegisterIsAFormulation) {
  EXPECT_TRUE(panel::foam_recipe(reg::kFoamPur).has_value());
  EXPECT_TRUE(panel::foam_recipe(reg::kFoamPir).has_value());
  EXPECT_FALSE(panel::foam_recipe(reg::kFoamNone).has_value());
  EXPECT_FALSE(panel::foam_recipe(3).has_value());
  EXPECT_GT(panel::foam_recipe(reg::kFoamPir)->index(),
            panel::foam_recipe(reg::kFoamPur)->index());
}

TEST(Runner, ReportsTheFoamItStartedWith) {
  FoamRig rig;
  EXPECT_EQ(input(rig.exchange, reg::input::kFoamLaydown), reg::kFoamPur);
  EXPECT_EQ(input(rig.exchange, reg::input::kFoamPressExit), reg::kFoamPur);
}

TEST(Runner, ANewFoamIsLaidAtOnceAndLeavesThePressOnePassLater) {
  FoamRig rig;
  write(rig.exchange, reg::holding::kRunMode, reg::kModeLockstep);
  write(rig.exchange, reg::holding::kLineSpeed, 100);  // 6 m/min: 240 s through the press
  write(rig.exchange, reg::holding::kStepGrant, 3000);
  drain(rig.runner);

  write(rig.exchange, reg::holding::kFoam, reg::kFoamPir);
  write(rig.exchange, reg::holding::kStepGrant, 1);
  drain(rig.runner);
  EXPECT_EQ(input(rig.exchange, reg::input::kFoamLaydown), reg::kFoamPir);
  EXPECT_EQ(input(rig.exchange, reg::input::kFoamPressExit), reg::kFoamPur);

  write(rig.exchange, reg::holding::kStepGrant, 2200);  // 220 s: not there yet
  drain(rig.runner);
  EXPECT_EQ(input(rig.exchange, reg::input::kFoamPressExit), reg::kFoamPur);
  const std::uint16_t core_pur = input(rig.exchange, reg::input::kCorePressExit);

  write(rig.exchange, reg::holding::kStepGrant, 400);  // 260 s in all
  drain(rig.runner);
  EXPECT_EQ(input(rig.exchange, reg::input::kFoamPressExit), reg::kFoamPir);
  // And it is the other foam that arrives: PIR leaves the press hotter.
  EXPECT_GT(input(rig.exchange, reg::input::kCorePressExit), core_pur + 1000);  // 10 K
}

TEST(Runner, APlantWithoutFoamChemistryReportsNoFoam) {
  LineParams p = LineParams::reference();
  p.recipe.reset();
  PanelLine line{p};
  Exchange exchange;
  FakeClock clock;
  Runner runner{line, exchange, clock, 0.1};
  write(exchange, reg::holding::kRunMode, reg::kModeLockstep);
  write(exchange, reg::holding::kLineSpeed, 100);
  write(exchange, reg::holding::kStepGrant, 100);
  drain(runner);
  EXPECT_EQ(input(exchange, reg::input::kFoamLaydown), reg::kFoamNone);
  EXPECT_EQ(input(exchange, reg::input::kFoamPressExit), reg::kFoamNone);
}

// ---- the saw and the product along the line -----------------------------------

TEST(Runner, TheSawCutsToTheLengthOfItsRegister) {
  Rig rig;
  write(rig.exchange, reg::holding::kRunMode, reg::kModeLockstep);
  write(rig.exchange, reg::holding::kLineSpeed, 100);
  write(rig.exchange, reg::holding::kStepGrant, 700);  // 7 m
  drain(rig.runner);
  EXPECT_EQ(input32(rig.exchange, reg::input::kPanelsCut), 2U);
  EXPECT_EQ(input32(rig.exchange, reg::input::kPanelsRejected), 0U);
  EXPECT_EQ(input(rig.exchange, reg::input::kStrandPastSaw), 100);  // cm
  EXPECT_EQ(input(rig.exchange, reg::input::kPanelLength), 300);
  EXPECT_EQ(input(rig.exchange, reg::input::kPanelCure), 10000);  // the threaded panel
  EXPECT_EQ(input(rig.exchange, reg::input::kPanelStatus), reg::kPanelGood);
  EXPECT_EQ(input(rig.exchange, reg::input::kPanelStatus + 1), reg::kPanelGood);
  EXPECT_EQ(input(rig.exchange, reg::input::kPanelStatus + 2), reg::kPanelNone);
  EXPECT_EQ(input(rig.exchange, reg::input::kPanelLength + 2), 0);

  write(rig.exchange, reg::holding::kPanelLength, 250);
  write(rig.exchange, reg::holding::kStepGrant, 500);  // 12 m: 3, 3, 3, 2.5
  drain(rig.runner);
  EXPECT_EQ(input32(rig.exchange, reg::input::kPanelsCut), 4U);
  EXPECT_EQ(input(rig.exchange, reg::input::kPanelLength), 250);
  EXPECT_EQ(input(rig.exchange, reg::input::kPanelLength + 1), 300);
  EXPECT_EQ(input(rig.exchange, reg::input::kStrandPastSaw), 50);
}

TEST(Runner, CountsThePanelsCutBelowTheRequiredCure) {
  Rig rig;  // cold belts: what is laid now is not cured when it is cut
  write(rig.exchange, reg::holding::kRunMode, reg::kModeLockstep);
  write(rig.exchange, reg::holding::kLineSpeed, 100);
  write(rig.exchange, reg::holding::kStepGrant, 3650);  // 36.5 m
  drain(rig.runner);
  EXPECT_EQ(input32(rig.exchange, reg::input::kPanelsCut), 12U);
  const std::uint32_t rejected = input32(rig.exchange, reg::input::kPanelsRejected);
  EXPECT_GT(rejected, 0U);
  EXPECT_LT(rejected, 12U);
  EXPECT_EQ(input(rig.exchange, reg::input::kPanelStatus), reg::kPanelRejected);
  EXPECT_LT(input(rig.exchange, reg::input::kPanelCure), 9000);

  write(rig.exchange, reg::holding::kCureRequired, 0);
  write(rig.exchange, reg::holding::kStepGrant, 300);
  drain(rig.runner);
  EXPECT_EQ(input32(rig.exchange, reg::input::kPanelsRejected), rejected);
  EXPECT_EQ(input(rig.exchange, reg::input::kPanelStatus), reg::kPanelGood);
}

TEST(Runner, ProducedLengthIsCountedInCentimetres) {
  Rig rig;
  write(rig.exchange, reg::holding::kRunMode, reg::kModeLockstep);
  write(rig.exchange, reg::holding::kLineSpeed, 100);
  write(rig.exchange, reg::holding::kStepGrant, 7);
  drain(rig.runner);
  EXPECT_EQ(input32(rig.exchange, reg::input::kProducedLength), 7U);  // 0.1 s at 0.1 m/s each
}

TEST(Runner, TheProfilesFollowTheProductAlongTheLine) {
  Rig rig;
  write(rig.exchange, reg::holding::kRunMode, reg::kModeLockstep);
  write(rig.exchange, reg::holding::kLineSpeed, 100);
  write(rig.exchange, reg::holding::kOvenHeater, 10000);
  write(rig.exchange, reg::holding::kStepGrant, 4000);  // 400 s: fresh foam all along the press
  drain(rig.runner);
  const auto face = [&](std::size_t i) {
    return input(rig.exchange, static_cast<std::uint16_t>(reg::input::kProfileFace + i));
  };
  const auto core = [&](std::size_t i) {
    return input(rig.exchange, static_cast<std::uint16_t>(reg::input::kProfileCore + i));
  };
  const auto cure = [&](std::size_t i) {
    return input(rig.exchange, static_cast<std::uint16_t>(reg::input::kProfileCure + i));
  };
  // The sheets warm up through the oven: 0, 2, 4, 6 m.
  EXPECT_NEAR(face(0), 29315, 50);  // just in: still at 20 degC
  EXPECT_GT(face(1), face(0));
  EXPECT_GT(face(3), face(1));
  // Bare sheets have no core of their own and no cure.
  EXPECT_EQ(core(2), face(2));
  EXPECT_EQ(cure(3), 0);
  // The foam reacts on its way through the press: 10 m, 20 m, 30 m.
  EXPECT_GT(core(10), core(5) + 2000);
  EXPECT_GT(cure(10), cure(5));
  EXPECT_GE(cure(15), cure(10));
  // The point at the oven exit is the sensor that stands there.
  EXPECT_EQ(face(3), input(rig.exchange, reg::input::kSheetOvenExit));
  // The last point is the end of the line.
  EXPECT_GT(face(reg::kProfilePoints - 1), 0);
}

TEST(Runner, TheFoamFrontTravelsFromTheFoamHead) {
  FoamRig rig;
  write(rig.exchange, reg::holding::kRunMode, reg::kModeLockstep);
  write(rig.exchange, reg::holding::kLineSpeed, 100);
  write(rig.exchange, reg::holding::kStepGrant, 100);
  drain(rig.runner);
  EXPECT_EQ(input(rig.exchange, reg::input::kFoamFront), 0);

  write(rig.exchange, reg::holding::kFoam, reg::kFoamPir);
  write(rig.exchange, reg::holding::kStepGrant, 1000);  // 10 m behind the lay-down at 8 m
  drain(rig.runner);
  EXPECT_NEAR(input(rig.exchange, reg::input::kFoamFront), 1800, 50);  // cm
}

// ---- communication timeout ----------------------------------------------------

TEST(Runner, HeatersDropOutWhenTheControllerGoesQuiet) {
  Rig rig;
  write(rig.exchange, reg::holding::kRunMode, reg::kModeLockstep);
  write(rig.exchange, reg::holding::kOvenHeater, 10000);
  write(rig.exchange, reg::holding::kCommTimeout, 50);  // 5.0 s of simulated time

  write(rig.exchange, reg::holding::kStepGrant, 40);  // 4 s: still inside the limit
  drain(rig.runner);
  EXPECT_EQ(input(rig.exchange, reg::input::kOvenPower), 3000);
  EXPECT_EQ(input(rig.exchange, reg::input::kStatus) & reg::kStatusCommTimeout, 0);

  write(rig.exchange, reg::holding::kStepGrant, 40);  // 8 s with no command in between
  // What a gateway or a test harness does is not a sign of life.
  EXPECT_EQ(input(rig.exchange, reg::input::kStepsPending), 0);
  drain(rig.runner);
  EXPECT_EQ(input(rig.exchange, reg::input::kOvenPower), 0);
  EXPECT_EQ(input(rig.exchange, reg::input::kStatus) & reg::kStatusCommTimeout,
            reg::kStatusCommTimeout);
  EXPECT_TRUE(rig.runner.stats().comm_timeout);

  // The next command write brings the heater back.
  write(rig.exchange, reg::holding::kOvenHeater, 10000);
  write(rig.exchange, reg::holding::kStepGrant, 1);
  drain(rig.runner);
  EXPECT_EQ(input(rig.exchange, reg::input::kOvenPower), 3000);
  EXPECT_EQ(input(rig.exchange, reg::input::kStatus) & reg::kStatusCommTimeout, 0);
}

TEST(Runner, WithoutATimeoutTheLastCommandIsHeld) {
  Rig rig;
  write(rig.exchange, reg::holding::kRunMode, reg::kModeLockstep);
  write(rig.exchange, reg::holding::kOvenHeater, 10000);  // comm_timeout stays 0
  write(rig.exchange, reg::holding::kStepGrant, 3000);    // 5 min, never another command
  drain(rig.runner);
  EXPECT_EQ(input(rig.exchange, reg::input::kOvenPower), 3000);
}

// A slow time scale makes the period long. The wait for it must not hold up
// a stop request.
TEST(Runner, AStopRequestCutsALongWaitShort) {
  Rig rig;
  write(rig.exchange, reg::holding::kTimeScale, 1);  // 1 %: a period of 10 s
  std::atomic<bool> stop{false};
  rig.runner.iterate(&stop);
  ASSERT_GT(rig.clock.sleeps.size(), 1U);  // waited in pieces
  EXPECT_EQ(rig.clock.sleeps.back(), 10s);  // and still to the full deadline
  for (std::size_t i = 1; i < rig.clock.sleeps.size(); ++i) {
    EXPECT_LE(rig.clock.sleeps[i] - rig.clock.sleeps[i - 1], 100ms);
  }

  const std::size_t before = rig.clock.sleeps.size();
  stop = true;
  rig.runner.iterate(&stop);
  EXPECT_EQ(rig.clock.sleeps.size(), before);  // no waiting once stop is set
}

// ---- the real clock -------------------------------------------------------------

// One loose check against real time. Everything exact is tested above with
// the fake clock, so this only has to show that the pieces work together.
TEST(Runner, RunsNearRealTimeWithTheSteadyClock) {
  PanelLine line{LineParams::reference()};
  Exchange exchange;
  panel::SteadyClock clock;
  Runner runner{line, exchange, clock, 0.01};  // 10 ms steps
  std::atomic<bool> stop{false};
  std::thread loop{[&] { runner.run(stop); }};
  std::this_thread::sleep_for(300ms);
  stop = true;
  loop.join();
  EXPECT_GT(runner.stats().steps, 10U);  // 30 expected
  EXPECT_LT(runner.stats().steps, 45U);
}

TEST(Runner, RejectsANonPositiveStep) {
  PanelLine line{LineParams::reference()};
  Exchange exchange;
  FakeClock clock;
  EXPECT_THROW((Runner{line, exchange, clock, 0.0}), std::invalid_argument);
}

}  // namespace

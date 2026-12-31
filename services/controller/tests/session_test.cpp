#include "control/session.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <vector>

namespace {

namespace reg = panel::reg;
using control::Gains;
using control::InputImage;
using control::LineController;
using control::LinkError;
using control::Session;
using control::SessionConfig;
using control::Setpoints;

// A plant that only counts steps, keeps its holding registers and remembers
// every write.
class FakePlant final : public control::PlantLink {
 public:
  struct Write {
    std::uint16_t address;
    std::vector<std::uint16_t> values;
  };

  InputImage input{};
  std::array<std::uint16_t, reg::holding::kCount> holding{};
  std::vector<Write> writes;
  int reads = 0;

  FakePlant() {
    input[reg::input::kMapVersion] = reg::kMapVersion;
    input[reg::input::kOvenTemperature] = 30000;
    for (std::size_t z = 0; z < 3; ++z) input[reg::input::kBeltTemperature + z] = 30000;
  }

  void advance(std::uint32_t steps, double step = 0.1) {
    steps_ += steps;
    set_steps(steps_, step);
  }
  void set_steps(std::uint32_t steps, double step = 0.1) {
    steps_ = steps;
    reg::encode32(steps, 1.0, input[reg::input::kStepCount], input[reg::input::kStepCount + 1]);
    reg::encode32(steps * step, reg::kSimTimeScale, input[reg::input::kSimTime],
                  input[reg::input::kSimTime + 1]);
  }

  void read_inputs(InputImage& out) override {
    ++reads;
    out = input;
  }
  void write_holding(std::uint16_t address, std::span<const std::uint16_t> values) override {
    writes.push_back({address, {values.begin(), values.end()}});
    std::copy(values.begin(), values.end(), holding.begin() + address);
  }
  void read_holding(std::uint16_t address, std::span<std::uint16_t> out) override {
    std::copy_n(holding.begin() + address, out.size(), out.begin());
  }
  void set_setpoints(std::uint16_t speed, std::uint16_t oven, std::uint16_t b0, std::uint16_t b1,
                     std::uint16_t b2) {
    const std::array<std::uint16_t, 5> image{speed, oven, b0, b1, b2};
    std::copy(image.begin(), image.end(), holding.begin() + reg::holding::kSetpointLineSpeed);
  }

 private:
  std::uint32_t steps_ = 0;
};

struct Rig {
  FakePlant plant;
  LineController controller{Setpoints{}};
  Session session;
  explicit Rig(SessionConfig config = {}) : session{plant, controller, config} {}
};

TEST(Session, GreetsThePlantBeforeItsFirstCommand) {
  Rig rig{{.comm_timeout = 5.0}};
  EXPECT_EQ(rig.session.poll(), Session::Poll::Cycled);
  ASSERT_EQ(rig.plant.writes.size(), 3U);
  EXPECT_EQ(rig.plant.writes[0].address, reg::holding::kCommTimeout);
  EXPECT_EQ(rig.plant.writes[0].values, (std::vector<std::uint16_t>{50}));  // 0.1 s units
  // The plant held no setpoints, so the controller shows the ones it uses.
  EXPECT_EQ(rig.plant.writes[1].address, reg::holding::kSetpointLineSpeed);
  EXPECT_EQ(rig.plant.writes[1].values,
            (std::vector<std::uint16_t>{100, 33315, 32815, 33315, 33315}));
  EXPECT_EQ(rig.plant.writes[2].address, reg::holding::kLineSpeed);
}

TEST(Session, RefusesAPlantWithAnotherRegisterMap) {
  Rig rig;
  rig.plant.input[reg::input::kMapVersion] = reg::kMapVersion + 1;
  EXPECT_THROW(rig.session.poll(), LinkError);
  EXPECT_TRUE(rig.plant.writes.empty());  // nothing is written to a plant it does not know
}

TEST(Session, FirstCycleWritesLineSpeedAndFullHeatToAColdLine) {
  Rig rig;
  ASSERT_EQ(rig.session.poll(), Session::Poll::Cycled);
  const FakePlant::Write& commands = rig.plant.writes.back();
  EXPECT_EQ(commands.address, reg::holding::kLineSpeed);
  EXPECT_EQ(commands.values, (std::vector<std::uint16_t>{100, 10000, 10000, 10000, 10000}));
  EXPECT_EQ(rig.session.cycles(), 1U);
}

TEST(Session, ACycleIsDueEveryPeriodOfPlantSteps) {
  Rig rig{{.period_steps = 10}};
  ASSERT_EQ(rig.session.poll(), Session::Poll::Cycled);
  const std::size_t written = rig.plant.writes.size();

  rig.plant.advance(9);
  EXPECT_EQ(rig.session.poll(), Session::Poll::Waiting);
  EXPECT_EQ(rig.plant.writes.size(), written);  // nothing written while waiting

  rig.plant.advance(1);
  EXPECT_EQ(rig.session.poll(), Session::Poll::Cycled);
  EXPECT_EQ(rig.session.poll(), Session::Poll::Waiting);  // and only once
  EXPECT_EQ(rig.session.cycles(), 2U);
}

// The commands are the controller's sign of life: the plant's communication
// timeout only counts command writes, so they go out even when unchanged.
TEST(Session, WritesItsCommandsEveryCycleEvenWhenUnchanged) {
  Rig rig;
  (void)rig.session.poll();
  for (int cycle = 0; cycle < 5; ++cycle) {
    const std::size_t written = rig.plant.writes.size();
    rig.plant.advance(10);
    ASSERT_EQ(rig.session.poll(), Session::Poll::Cycled);
    ASSERT_EQ(rig.plant.writes.size(), written + 1);
    EXPECT_EQ(rig.plant.writes.back().values,
              (std::vector<std::uint16_t>{100, 10000, 10000, 10000, 10000}));
  }
}

// The time step of the control law is the simulated time that passed, read
// from the plant. Integral gain only, 1 K of error: the output is the time.
TEST(Session, TakesItsTimeStepFromThePlant) {
  FakePlant plant;
  Setpoints sp;
  sp.oven = 301.0;  // the fake plant reads 300.00 K
  LineController controller{sp, Gains{.oven = {.kp = 0.0, .ki = 0.001}, .belt = {0.0, 0.0}}};
  Session session{plant, controller, {.period_steps = 10}};

  (void)session.poll();  // first cycle: no time has passed
  EXPECT_DOUBLE_EQ(session.commands().oven_heater, 0.0);
  plant.advance(10);  // 1.0 s
  (void)session.poll();
  EXPECT_NEAR(session.commands().oven_heater, 0.001, 1e-12);
  plant.advance(25);  // a late cycle: 2.5 s
  (void)session.poll();
  EXPECT_NEAR(session.commands().oven_heater, 0.0035, 1e-12);
}

TEST(Session, FreeRunningNeverGrantsSteps) {
  Rig rig;
  (void)rig.session.poll();
  rig.plant.advance(10);
  (void)rig.session.poll();
  for (const FakePlant::Write& w : rig.plant.writes) {
    EXPECT_NE(w.address, reg::holding::kStepGrant);
  }
}

// In lockstep the controller owns time: commands first, then exactly one
// period of steps, then it waits for them.
TEST(Session, InLockstepGrantsOnePeriodAfterItsCommands) {
  Rig rig{{.period_steps = 10}};
  rig.plant.input[reg::input::kStatus] = reg::kStatusLockstep;
  ASSERT_EQ(rig.session.poll(), Session::Poll::Cycled);
  ASSERT_EQ(rig.plant.writes.size(), 4U);  // timeout, setpoints, commands, grant
  EXPECT_EQ(rig.plant.writes[2].address, reg::holding::kLineSpeed);
  EXPECT_EQ(rig.plant.writes[3].address, reg::holding::kStepGrant);
  EXPECT_EQ(rig.plant.writes[3].values, (std::vector<std::uint16_t>{10}));

  // Until the plant has run them, no second grant.
  EXPECT_EQ(rig.session.poll(), Session::Poll::Waiting);
  rig.plant.advance(4);
  EXPECT_EQ(rig.session.poll(), Session::Poll::Waiting);
  EXPECT_EQ(rig.plant.writes.size(), 4U);

  rig.plant.advance(6);
  EXPECT_EQ(rig.session.poll(), Session::Poll::Cycled);
  EXPECT_EQ(rig.plant.writes.size(), 6U);
  EXPECT_EQ(rig.plant.writes[5].address, reg::holding::kStepGrant);
}

TEST(Session, StopsAtTheRequestedTimeAndLeavesThePlantAsItIs) {
  Rig rig{{.period_steps = 10, .until = 2.0}};
  rig.plant.input[reg::input::kStatus] = reg::kStatusLockstep;
  EXPECT_EQ(rig.session.poll(), Session::Poll::Cycled);  // t = 0
  rig.plant.advance(10);
  EXPECT_EQ(rig.session.poll(), Session::Poll::Cycled);  // t = 1
  rig.plant.advance(10);
  const std::size_t written = rig.plant.writes.size();
  EXPECT_EQ(rig.session.poll(), Session::Poll::Finished);  // t = 2
  EXPECT_EQ(rig.plant.writes.size(), written);  // no command, no grant
  EXPECT_EQ(rig.session.cycles(), 2U);
}

TEST(Session, APlantThatWasRestartedGetsAFreshFirstCycle) {
  FakePlant plant;
  Setpoints sp;
  sp.oven = 301.0;
  LineController controller{sp, Gains{.oven = {.kp = 0.0, .ki = 0.001}, .belt = {0.0, 0.0}}};
  Session session{plant, controller, {}};
  (void)session.poll();
  plant.advance(10);
  (void)session.poll();
  EXPECT_NEAR(session.commands().oven_heater, 0.001, 1e-12);

  plant.set_steps(3);  // the step count went backwards
  EXPECT_EQ(session.poll(), Session::Poll::Cycled);  // at once, not after 10 more
  EXPECT_NEAR(session.commands().oven_heater, 0.001, 1e-12);  // and with no time passed
}

TEST(Session, AfterAReconnectItGreetsAgainAndCyclesAtOnce) {
  Rig rig;
  (void)rig.session.poll();
  rig.plant.advance(3);
  rig.plant.writes.clear();
  rig.session.restart();
  EXPECT_EQ(rig.session.poll(), Session::Poll::Cycled);
  ASSERT_EQ(rig.plant.writes.size(), 2U);
  EXPECT_EQ(rig.plant.writes[0].address, reg::holding::kCommTimeout);
  EXPECT_EQ(rig.plant.writes[1].address, reg::holding::kLineSpeed);
}

// ---- setpoints ----------------------------------------------------------------

// A controller that is restarted without a recipe carries on with what the
// line was running.
TEST(Session, TakesOverSetpointsThePlantAlreadyHolds) {
  Rig rig;
  rig.plant.set_setpoints(150, 33815, 33315, 33815, 33815);
  ASSERT_EQ(rig.session.poll(), Session::Poll::Cycled);
  EXPECT_EQ(rig.controller.setpoints(),
            (Setpoints{.line_speed = 0.15, .oven = 338.15, .belt = {333.15, 338.15, 338.15}}));
  EXPECT_EQ(rig.session.commands().line_speed, 0.15);
  for (const FakePlant::Write& w : rig.plant.writes) {
    EXPECT_NE(w.address, reg::holding::kSetpointLineSpeed);  // left as they were
  }
}

// A recipe given at start-up wins over what the plant holds, once.
TEST(Session, ARecipeGivenAtStartIsWrittenToThePlant) {
  Rig rig{{.publish_setpoints = true}};
  rig.plant.set_setpoints(150, 33815, 33315, 33815, 33815);
  ASSERT_EQ(rig.session.poll(), Session::Poll::Cycled);
  EXPECT_EQ(rig.controller.setpoints(), Setpoints{});
  EXPECT_EQ(rig.plant.holding[reg::holding::kSetpointOven], 33315);

  // After a lost link the operator's later change is taken over, not undone.
  rig.plant.set_setpoints(100, 34315, 32815, 33315, 33315);
  rig.session.restart();
  ASSERT_EQ(rig.session.poll(), Session::Poll::Cycled);
  EXPECT_EQ(rig.controller.setpoints().oven, 343.15);
  EXPECT_EQ(rig.plant.holding[reg::holding::kSetpointOven], 34315);
}

// The reason for all this: new setpoints while the controller runs, without
// a restart. Integral gain only, so the output shows the integrator's state.
TEST(Session, FollowsSetpointsChangedWhileItRunsAndKeepsItsIntegrators) {
  FakePlant plant;  // reads 300.00 K
  Setpoints sp;
  sp.oven = 301.0;
  LineController controller{sp, Gains{.oven = {.kp = 0.0, .ki = 0.001}, .belt = {0.0, 0.0}}};
  Session session{plant, controller, {}};
  (void)session.poll();
  plant.advance(10);
  (void)session.poll();
  EXPECT_NEAR(session.commands().oven_heater, 0.001, 1e-12);  // 1 K for 1 s
  EXPECT_EQ(session.setpoint_changes(), 0U);

  plant.set_setpoints(100, 30200, 32815, 33315, 33315);  // oven to 302 K
  EXPECT_EQ(session.poll(), Session::Poll::Waiting);  // not before the next cycle
  EXPECT_EQ(controller.setpoints().oven, 301.0);
  plant.advance(10);
  ASSERT_EQ(session.poll(), Session::Poll::Cycled);
  EXPECT_EQ(controller.setpoints().oven, 302.0);
  EXPECT_EQ(session.setpoint_changes(), 1U);
  EXPECT_NEAR(session.commands().oven_heater, 0.003, 1e-12);  // carried on: + 2 K for 1 s

  plant.advance(10);
  (void)session.poll();
  EXPECT_EQ(session.setpoint_changes(), 1U);  // unchanged registers are no change
}

TEST(Session, ANewLineSpeedGoesOutWithTheNextCommands) {
  Rig rig;
  (void)rig.session.poll();
  rig.plant.set_setpoints(150, 33315, 32815, 33315, 33315);
  rig.plant.advance(10);
  (void)rig.session.poll();
  EXPECT_EQ(rig.plant.holding[reg::holding::kLineSpeed], 150);
}

// Setpoints nobody could mean, or registers that were cleared: the controller
// keeps what it has and writes that back, so the registers never show a
// setpoint that is not in use.
TEST(Session, RefusesImpossibleSetpointsAndShowsWhatItUsesInstead) {
  Rig rig;
  (void)rig.session.poll();
  for (const std::uint16_t oven : {std::uint16_t{100}, std::uint16_t{60000}}) {  // 1 K, 600 K
    rig.plant.set_setpoints(100, oven, 32815, 33315, 33315);
    rig.plant.advance(10);
    ASSERT_EQ(rig.session.poll(), Session::Poll::Cycled);
    EXPECT_EQ(rig.controller.setpoints(), Setpoints{});
    EXPECT_EQ(rig.plant.holding[reg::holding::kSetpointOven], 33315);
  }
  rig.plant.set_setpoints(0, 0, 0, 0, 0);  // a plant that was restarted
  rig.plant.advance(10);
  (void)rig.session.poll();
  EXPECT_EQ(rig.plant.holding[reg::holding::kSetpointBelt], 32815);
  EXPECT_EQ(rig.session.setpoint_changes(), 0U);
}

// Registers hold 0.01 K. The controller works to what they show.
TEST(Session, WorksToTheSetpointsAsTheRegistersHoldThem) {
  FakePlant plant;
  Setpoints sp;
  sp.oven = 333.154;
  LineController controller{sp};
  Session session{plant, controller, {.publish_setpoints = true}};
  (void)session.poll();
  EXPECT_EQ(plant.holding[reg::holding::kSetpointOven], 33315);
  EXPECT_EQ(controller.setpoints().oven, 333.15);
  plant.advance(10);
  (void)session.poll();
  EXPECT_EQ(session.setpoint_changes(), 0U);
}

TEST(Session, ShutDownSwitchesTheHeatersOffAndLeavesTheLineSpeed) {
  Rig rig;
  (void)rig.session.poll();
  rig.plant.writes.clear();
  rig.session.shut_down();
  ASSERT_EQ(rig.plant.writes.size(), 1U);
  EXPECT_EQ(rig.plant.writes[0].address, reg::holding::kOvenHeater);
  EXPECT_EQ(rig.plant.writes[0].values, (std::vector<std::uint16_t>{0, 0, 0, 0}));
}

TEST(Session, RejectsAnImpossibleConfiguration) {
  FakePlant plant;
  LineController controller{Setpoints{}};
  EXPECT_THROW((Session{plant, controller, {.period_steps = 0}}), std::invalid_argument);
  EXPECT_THROW((Session{plant, controller, {.period_steps = 70000}}), std::invalid_argument);
  EXPECT_THROW((Session{plant, controller, {.comm_timeout = -1.0}}), std::invalid_argument);
}

}  // namespace

#include "control/session.hpp"

#include <gtest/gtest.h>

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

// A plant that only counts steps and remembers what was written to it.
class FakePlant final : public control::PlantLink {
 public:
  struct Write {
    std::uint16_t address;
    std::vector<std::uint16_t> values;
  };

  InputImage input{};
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
  ASSERT_EQ(rig.plant.writes.size(), 2U);
  EXPECT_EQ(rig.plant.writes[0].address, reg::holding::kCommTimeout);
  EXPECT_EQ(rig.plant.writes[0].values, (std::vector<std::uint16_t>{50}));  // 0.1 s units
  EXPECT_EQ(rig.plant.writes[1].address, reg::holding::kLineSpeed);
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
  ASSERT_EQ(rig.plant.writes.size(), 3U);
  EXPECT_EQ(rig.plant.writes[1].address, reg::holding::kLineSpeed);
  EXPECT_EQ(rig.plant.writes[2].address, reg::holding::kStepGrant);
  EXPECT_EQ(rig.plant.writes[2].values, (std::vector<std::uint16_t>{10}));

  // Until the plant has run them, no second grant.
  EXPECT_EQ(rig.session.poll(), Session::Poll::Waiting);
  rig.plant.advance(4);
  EXPECT_EQ(rig.session.poll(), Session::Poll::Waiting);
  EXPECT_EQ(rig.plant.writes.size(), 3U);

  rig.plant.advance(6);
  EXPECT_EQ(rig.session.poll(), Session::Poll::Cycled);
  EXPECT_EQ(rig.plant.writes.size(), 5U);
  EXPECT_EQ(rig.plant.writes[4].address, reg::holding::kStepGrant);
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

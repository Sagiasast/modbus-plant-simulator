#include "control/line_controller.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>

namespace {

using control::Commands;
using control::LineController;
using control::Measurements;
using control::Setpoints;

constexpr double kAmbient = 293.15;

// One thermal mass with a heater, a loss to the hall and an outside heat
// flow: the shape of the oven and of a press zone in the plant model.
struct Thermal {
  double capacity;      // J/K
  double heater_power;  // W at command 1
  double conductance;   // W/K to ambient
  double external = 0.0;  // W, positive heats it
  double temperature = kAmbient;

  void step(double command, double dt) {
    temperature +=
        dt * (heater_power * command - conductance * (temperature - kAmbient) + external) / capacity;
  }
};

// The oven and a belt zone with the numbers of the reference line. The
// oven's conductance includes the sheets running through it: in the reference
// run it needs 16 kW to stay 40 K above the hall.
Thermal oven() { return {.capacity = 2.0e5, .heater_power = 30.0e3, .conductance = 400.0}; }
Thermal belt() { return {.capacity = 1.44e6, .heater_power = 40.0e3, .conductance = 100.0}; }

struct Loop {
  Thermal oven = ::oven();
  std::array<Thermal, 3> belt{::belt(), ::belt(), ::belt()};
  LineController controller{Setpoints{}};
  Commands commands;
  double oven_peak = 0.0;
  std::array<double, 3> belt_peak{};

  void run(double seconds, double dt = 1.0) {
    for (double t = 0.0; t < seconds; t += dt) {
      Measurements m;
      m.oven = oven.temperature;
      for (std::size_t z = 0; z < 3; ++z) m.belt[z] = belt[z].temperature;
      commands = controller.update(m, dt);
      oven.step(commands.oven_heater, dt);
      oven_peak = std::max(oven_peak, oven.temperature);
      for (std::size_t z = 0; z < 3; ++z) {
        belt[z].step(commands.press_heater[z], dt);
        belt_peak[z] = std::max(belt_peak[z], belt[z].temperature);
      }
    }
  }
};

TEST(LineController, BringsEveryTemperatureToItsSetpoint) {
  Loop loop;
  loop.run(2.0 * 3600.0);
  const Setpoints sp;
  EXPECT_NEAR(loop.oven.temperature, sp.oven, 0.02);
  for (std::size_t z = 0; z < 3; ++z) EXPECT_NEAR(loop.belt[z].temperature, sp.belt[z], 0.02);
}

TEST(LineController, HeatsUpAtFullPowerAndBarelyOvershoots) {
  Loop loop;
  loop.run(60.0);
  EXPECT_DOUBLE_EQ(loop.commands.oven_heater, 1.0);
  EXPECT_DOUBLE_EQ(loop.commands.press_heater[0], 1.0);
  loop.run(2.0 * 3600.0);
  const Setpoints sp;
  EXPECT_LT(loop.oven_peak, sp.oven + 0.5);
  for (std::size_t z = 0; z < 3; ++z) EXPECT_LT(loop.belt_peak[z], sp.belt[z] + 0.5);
}

TEST(LineController, HoldsTheSetpointAgainstAChangeInLoad) {
  Loop loop;
  loop.run(3600.0);
  loop.oven.conductance = 250.0;   // thinner sheets take less heat
  loop.belt[0].external = -3000.0;  // a cold panel draws 3 kW
  loop.run(3600.0);
  const Setpoints sp;
  EXPECT_NEAR(loop.oven.temperature, sp.oven, 0.02);
  EXPECT_NEAR(loop.belt[0].temperature, sp.belt[0], 0.02);
}

// The curing foam heats the later press zones. The heaters cannot cool, so
// the loop has to sit at zero and stay ready, not wind down below it.
TEST(LineController, AZoneTheProductHeatsRunsAboveItsSetpointWithTheHeaterOff) {
  Loop loop;
  loop.belt[2].external = 5000.0;  // settles at ambient + 50 K, above 60 degC
  loop.run(12.0 * 3600.0);
  EXPECT_GT(loop.belt[2].temperature, Setpoints{}.belt[2] + 5.0);
  EXPECT_DOUBLE_EQ(loop.commands.press_heater[2], 0.0);

  // When the product stops heating it, the heater comes back and holds.
  loop.belt[2].external = 0.0;
  loop.run(6.0 * 3600.0);
  EXPECT_NEAR(loop.belt[2].temperature, Setpoints{}.belt[2], 0.02);
  EXPECT_GT(loop.commands.press_heater[2], 0.0);
}

TEST(LineController, PassesTheLineSpeedOfTheRecipe) {
  Setpoints sp;
  sp.line_speed = 0.15;
  LineController controller{sp};
  EXPECT_DOUBLE_EQ(controller.update(Measurements{}, 1.0).line_speed, 0.15);
}

TEST(LineController, EachLoopOnlySeesItsOwnTemperature) {
  LineController controller{Setpoints{}};
  Measurements m;
  m.oven = 400.0;  // far too hot
  m.belt = {300.0, 400.0, 300.0};
  const Commands c = controller.update(m, 1.0);
  EXPECT_DOUBLE_EQ(c.oven_heater, 0.0);
  EXPECT_DOUBLE_EQ(c.press_heater[0], 1.0);
  EXPECT_DOUBLE_EQ(c.press_heater[1], 0.0);
  EXPECT_DOUBLE_EQ(c.press_heater[2], 1.0);
}

}  // namespace

#include "control/codec.hpp"

#include <gtest/gtest.h>

#include <limits>

namespace {

namespace reg = panel::reg;
using control::Commands;
using control::InputImage;
using control::Measurements;

TEST(Codec, DecodesTheMeasurementsTheControllerUses) {
  InputImage raw{};
  raw[reg::input::kStatus] = reg::kStatusLockstep;
  reg::encode32(5400.0, reg::kSimTimeScale, raw[reg::input::kSimTime],
                raw[reg::input::kSimTime + 1]);
  reg::encode32(54000.0, 1.0, raw[reg::input::kStepCount], raw[reg::input::kStepCount + 1]);
  raw[reg::input::kOvenTemperature] = 33315;
  raw[reg::input::kBeltTemperature] = 32815;
  raw[reg::input::kBeltTemperature + 1] = 33316;
  raw[reg::input::kBeltTemperature + 2] = 33401;
  raw[reg::input::kFaceBottomPressExit] = 33360;
  raw[reg::input::kCureMinPressExit] = 9060;

  const Measurements m = control::decode(raw);
  EXPECT_TRUE(m.lockstep);
  EXPECT_FALSE(m.comm_timeout);
  EXPECT_DOUBLE_EQ(m.sim_time, 5400.0);
  EXPECT_EQ(m.step_count, 54000U);
  EXPECT_DOUBLE_EQ(m.oven, 333.15);
  EXPECT_DOUBLE_EQ(m.belt[0], 328.15);
  EXPECT_DOUBLE_EQ(m.belt[1], 333.16);
  EXPECT_DOUBLE_EQ(m.belt[2], 334.01);
  EXPECT_DOUBLE_EQ(m.face_press_exit, 333.60);
  EXPECT_DOUBLE_EQ(m.cure_min_press_exit, 0.906);
}

TEST(Codec, DecodesTheStatusBits) {
  InputImage raw{};
  raw[reg::input::kStatus] = reg::kStatusCommTimeout;
  const Measurements m = control::decode(raw);
  EXPECT_FALSE(m.lockstep);
  EXPECT_TRUE(m.comm_timeout);
}

TEST(Codec, EncodesCommandsInRegisterOrder) {
  const Commands c{.line_speed = 0.1, .oven_heater = 0.5, .press_heater = {0.0, 0.25, 1.0}};
  const control::CommandImage raw = control::encode(c);
  EXPECT_EQ(raw[reg::holding::kLineSpeed], 100);
  EXPECT_EQ(raw[reg::holding::kOvenHeater], 5000);
  EXPECT_EQ(raw[reg::holding::kPressHeater], 0);
  EXPECT_EQ(raw[reg::holding::kPressHeater + 1], 2500);
  EXPECT_EQ(raw[reg::holding::kPressHeater + 2], 10000);
}

// The plant refuses a heater command above 10000 and would then ignore the
// whole write. Whatever the control law produces, the registers stay valid.
TEST(Codec, NeverEncodesACommandThePlantWouldRefuse) {
  const double nan = std::numeric_limits<double>::quiet_NaN();
  const Commands c{.line_speed = -1.0, .oven_heater = 7.0, .press_heater = {-0.5, nan, 1.00001}};
  const control::CommandImage raw = control::encode(c);
  EXPECT_EQ(raw[reg::holding::kLineSpeed], 0);
  EXPECT_EQ(raw[reg::holding::kOvenHeater], 10000);
  EXPECT_EQ(raw[reg::holding::kPressHeater], 0);
  EXPECT_EQ(raw[reg::holding::kPressHeater + 1], 0);
  EXPECT_EQ(raw[reg::holding::kPressHeater + 2], 10000);
}

}  // namespace

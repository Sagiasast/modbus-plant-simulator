#include "control/pi.hpp"

#include <gtest/gtest.h>

namespace {

using control::PiController;

TEST(Pi, WithoutTimeOnlyTheProportionalPartActs) {
  PiController pi{{.kp = 0.1, .ki = 0.01}};
  EXPECT_DOUBLE_EQ(pi.update(10.0, 8.0, 0.0), 0.2);
  EXPECT_DOUBLE_EQ(pi.integral(), 0.0);
}

TEST(Pi, IntegratesTheErrorOverTime) {
  PiController pi{{.kp = 0.1, .ki = 0.01}};
  for (int n = 1; n <= 20; ++n) {
    EXPECT_NEAR(pi.update(10.0, 9.0, 1.0), 0.1 + 0.01 * n, 1e-12);
  }
  // Twice the time step is twice the integral action.
  PiController coarse{{.kp = 0.1, .ki = 0.01}};
  EXPECT_NEAR(coarse.update(10.0, 9.0, 2.0), 0.1 + 0.02, 1e-12);
}

TEST(Pi, OutputStaysBetweenNothingAndFullPower) {
  PiController pi{{.kp = 0.1, .ki = 0.01}};
  EXPECT_DOUBLE_EQ(pi.update(100.0, 0.0, 1.0), 1.0);
  EXPECT_DOUBLE_EQ(pi.update(0.0, 100.0, 1.0), 0.0);
}

// A long heat-up at full power must not charge the integral: otherwise the
// heater stays on long after the setpoint is passed.
TEST(Pi, DoesNotWindUpWhileSaturatedHigh) {
  PiController pi{{.kp = 0.1, .ki = 0.01}};
  for (int n = 0; n < 1000; ++n) EXPECT_DOUBLE_EQ(pi.update(100.0, 0.0, 1.0), 1.0);
  EXPECT_DOUBLE_EQ(pi.integral(), 0.0);
  // Just above the setpoint the heater is off at once.
  EXPECT_DOUBLE_EQ(pi.update(100.0, 100.5, 1.0), 0.0);
}

TEST(Pi, DoesNotWindUpWhileSaturatedLow) {
  PiController pi{{.kp = 0.1, .ki = 0.01}};
  for (int n = 0; n < 1000; ++n) EXPECT_DOUBLE_EQ(pi.update(0.0, 100.0, 1.0), 0.0);
  EXPECT_DOUBLE_EQ(pi.integral(), 0.0);
  EXPECT_GT(pi.update(0.5, 0.0, 1.0), 0.0);
}

// At a limit the integral may still move back towards the range.
TEST(Pi, IntegralComesBackFromALimit) {
  PiController pi{{.kp = 0.0, .ki = 1.0}};
  EXPECT_DOUBLE_EQ(pi.update(0.5, 0.0, 1.0), 0.5);
  EXPECT_DOUBLE_EQ(pi.update(0.5, 0.0, 1.0), 1.0);
  EXPECT_DOUBLE_EQ(pi.update(0.5, 0.0, 1.0), 1.0);  // held, not charged further
  EXPECT_DOUBLE_EQ(pi.integral(), 1.0);
  EXPECT_DOUBLE_EQ(pi.update(0.0, 0.5, 1.0), 0.5);  // and it responds at once
}

TEST(Pi, ResetClearsTheIntegral) {
  PiController pi{{.kp = 0.1, .ki = 0.01}};
  (void)pi.update(10.0, 9.0, 5.0);
  EXPECT_GT(pi.integral(), 0.0);
  pi.reset();
  EXPECT_DOUBLE_EQ(pi.integral(), 0.0);
}

// The control law is usable in a constant expression: it has no hidden state
// and touches nothing outside itself.
constexpr double first_output() {
  PiController pi{{.kp = 0.1, .ki = 0.01}};
  return pi.update(10.0, 8.0, 0.0);
}
static_assert(first_output() > 0.19 && first_output() < 0.21);

}  // namespace

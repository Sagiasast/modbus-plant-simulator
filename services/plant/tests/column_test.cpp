#include "panel/column.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <numbers>
#include <stdexcept>
#include <vector>

namespace {

using panel::FaceCondition;
using panel::Material;
using panel::PanelColumn;
using panel::Skin;

constexpr Material kFoam{.conductivity = 0.024, .density = 40.0, .specific_heat = 1500.0};
constexpr Skin kNoSkin{.thickness = 0.0, .density = 7850.0, .specific_heat = 480.0};
constexpr Skin kSteel{.thickness = 0.5e-3, .density = 7850.0, .specific_heat = 480.0};
constexpr double kThickness = 0.10;
constexpr double kPi = std::numbers::pi;

PanelColumn::Layout bare_foam(std::size_t nodes) {
  return {.core = kFoam,
          .core_thickness = kThickness,
          .nodes = nodes,
          .bottom_skin = kNoSkin,
          .top_skin = kNoSkin};
}

PanelColumn::Layout sandwich(std::size_t nodes) {
  return {.core = kFoam,
          .core_thickness = kThickness,
          .nodes = nodes,
          .bottom_skin = kSteel,
          .top_skin = kSteel};
}

// (T - T_inf) / (T_0 - T_inf) of a plate with convective faces, Biot number bi.
// xi = distance from the mid-plane over the half thickness, fo = alpha t / L^2.
double convective_theta(double bi, double xi, double fo) {
  double theta = 0.0;
  for (int n = 0; n < 80; ++n) {
    // Root of zeta tan(zeta) = bi in (n pi, n pi + pi/2), by bisection.
    double lo = n * kPi;
    double hi = n * kPi + 0.5 * kPi;
    for (int it = 0; it < 200; ++it) {
      const double mid = 0.5 * (lo + hi);
      (mid * std::sin(mid) - bi * std::cos(mid)) * std::cos(n * kPi) < 0.0 ? lo = mid : hi = mid;
    }
    const double zeta = 0.5 * (lo + hi);
    const double coefficient = 4.0 * std::sin(zeta) / (2.0 * zeta + std::sin(2.0 * zeta));
    theta += coefficient * std::exp(-zeta * zeta * fo) * std::cos(zeta * xi);
  }
  return theta;
}

TEST(PanelColumn, ConvectiveFacesMatchAnalyticSolution) {
  const double h = 5.0, t_inf = 333.15, t0 = 293.15, dt = 0.5;
  const int steps = 6000;  // 50 min
  PanelColumn column{bare_foam(41), t0};
  const FaceCondition air{h, t_inf};
  for (int k = 0; k < steps; ++k) column.step(dt, air, air);

  const double half = 0.5 * kThickness;
  const double bi = h * half / kFoam.conductivity;
  const double fo = kFoam.diffusivity() * steps * dt / (half * half);
  EXPECT_NEAR(column.bottom_temperature(), t_inf + (t0 - t_inf) * convective_theta(bi, 1.0, fo),
              0.02);
  EXPECT_NEAR(column.top_temperature(), column.bottom_temperature(), 1e-9);
  EXPECT_NEAR(column.core_temperature(), t_inf + (t0 - t_inf) * convective_theta(bi, 0.0, fo),
              0.02);
  // The foam is still far from uniform: this is not a trivial end state.
  EXPECT_GT(column.bottom_temperature() - column.core_temperature(), 5.0);
}

TEST(PanelColumn, SteadyStateIsTheSeriesResistance) {
  const FaceCondition belt{300.0, 333.15};
  const FaceCondition hall{10.0, 293.15};
  PanelColumn column{sandwich(21), 293.15};
  for (int k = 0; k < 5000; ++k) column.step(100.0, belt, hall);

  const double flux =
      (belt.temperature - hall.temperature) /
      (1.0 / belt.coefficient + kThickness / kFoam.conductivity + 1.0 / hall.coefficient);
  const double bottom = belt.temperature - flux / belt.coefficient;
  const double top = hall.temperature + flux / hall.coefficient;
  EXPECT_NEAR(column.bottom_temperature(), bottom, 1e-7);
  EXPECT_NEAR(column.top_temperature(), top, 1e-7);
  EXPECT_NEAR(column.core_temperature(), 0.5 * (bottom + top), 1e-7);
}

TEST(PanelColumn, SkinActsAsLumpedHeatCapacity) {
  // With a core that conducts next to nothing, the facing and its half cell of
  // foam respond like one lumped body: exponential approach to the air.
  Material insulator = kFoam;
  insulator.conductivity = 1e-12;
  const PanelColumn::Layout layout{.core = insulator,
                                   .core_thickness = kThickness,
                                   .nodes = 11,
                                   .bottom_skin = kSteel,
                                   .top_skin = kSteel};
  const double h = 60.0, t_air = 333.15, t0 = 293.15, dt = 0.005;
  const int steps = 12000;  // 60 s
  PanelColumn column{layout, t0};
  for (int k = 0; k < steps; ++k) column.step(dt, {h, t_air}, {});

  const double capacity = kSteel.areal_capacity() +
                          0.5 * insulator.density * insulator.specific_heat * column.node_spacing();
  const double expected = t_air + (t0 - t_air) * std::exp(-h * steps * dt / capacity);
  EXPECT_NEAR(column.bottom_temperature(), expected, 2e-3);
  EXPECT_GT(column.bottom_temperature(), t0 + 20.0);
  EXPECT_NEAR(column.top_temperature(), t0, 1e-9);  // insulated face, no conduction
}

TEST(PanelColumn, ConservesEnergyToRoundOff) {
  PanelColumn column{sandwich(21), 295.15};
  const double before = column.heat_content(293.15);
  const std::vector<double> source(21, 4.0e4);
  double added = 0.0;
  for (int k = 0; k < 2000; ++k) {
    const auto heat = column.step(0.5, {300.0, 333.15}, {10.0, 293.15}, source);
    added += heat.bottom + heat.top + heat.source;
  }
  const double gained = column.heat_content(293.15) - before;
  EXPECT_GT(gained, 1e5);
  EXPECT_NEAR(gained, added, 1e-10 * gained);
}

TEST(PanelColumn, UniformSourceHeatsInsulatedFoamUniformly) {
  const double source_density = 5.0e4;  // W/m^3, the order of a foam exotherm
  const std::vector<double> source(21, source_density);
  PanelColumn column{bare_foam(21), 293.15};
  for (int k = 0; k < 600; ++k) column.step(0.1, {}, {}, source);

  const double rise = source_density * 60.0 / (kFoam.density * kFoam.specific_heat);  // 50 K
  for (const double t : column.temperatures()) EXPECT_NEAR(t, 293.15 + rise, 1e-8);
}

TEST(PanelColumn, IsFirstOrderAccurateInTime) {
  const auto face_after = [](double dt) {
    PanelColumn column{sandwich(21), 293.15};
    const int steps = static_cast<int>(std::lround(240.0 / dt));
    for (int k = 0; k < steps; ++k) column.step(dt, {300.0, 333.15}, {300.0, 333.15});
    return column.bottom_temperature();
  };
  const double reference = face_after(0.005);
  const double coarse = std::abs(face_after(4.0) - reference);
  const double fine = std::abs(face_after(2.0) - reference);
  EXPECT_NEAR(coarse / fine, 2.0, 0.2);
}

TEST(PanelColumn, IsSecondOrderAccurateInSpace) {
  const auto face_with = [](std::size_t nodes) {
    PanelColumn column{bare_foam(nodes), 293.15};
    for (int k = 0; k < 2400; ++k) column.step(0.5, {10.0, 333.15}, {10.0, 333.15});
    return column.bottom_temperature();
  };
  const double coarse = face_with(9);
  const double medium = face_with(17);
  const double fine = face_with(33);
  EXPECT_NEAR((coarse - medium) / (medium - fine), 4.0, 0.4);
}

TEST(PanelColumn, ResetConservesEnergy) {
  PanelColumn column{sandwich(21), 293.15};
  column.reset(320.0, 295.0, 310.0);
  const double reference = 293.15;
  const double expected = kSteel.areal_capacity() * (320.0 - reference) +
                          kSteel.areal_capacity() * (310.0 - reference) +
                          kFoam.density * kFoam.specific_heat * kThickness * (295.0 - reference);
  EXPECT_NEAR(column.heat_content(reference), expected, 1e-9 * expected);
  EXPECT_DOUBLE_EQ(column.core_temperature(), 295.0);
  // A steel facing outweighs its half cell of foam by more than ten to one.
  EXPECT_NEAR(column.bottom_temperature(), 320.0, 2.0);
}

TEST(PanelColumn, StaysUniformWhenInsulated) {
  PanelColumn column{sandwich(21), 310.0};
  for (int k = 0; k < 1000; ++k) column.step(10.0, {}, {});
  for (const double t : column.temperatures()) EXPECT_NEAR(t, 310.0, 1e-9);
}

TEST(PanelColumn, RejectsNonPhysicalParameters) {
  EXPECT_THROW((PanelColumn{bare_foam(2), 293.15}), std::invalid_argument);
  EXPECT_THROW((PanelColumn{bare_foam(PanelColumn::kMaxNodes + 1), 293.15}), std::invalid_argument);
  PanelColumn::Layout thin = bare_foam(21);
  thin.core_thickness = 0.0;
  EXPECT_THROW((PanelColumn{thin, 293.15}), std::invalid_argument);
  PanelColumn::Layout negative_skin = bare_foam(21);
  negative_skin.top_skin.thickness = -1e-3;
  EXPECT_THROW((PanelColumn{negative_skin, 293.15}), std::invalid_argument);
}

}  // namespace

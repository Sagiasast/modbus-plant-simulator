#include "panel/chemistry.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <stdexcept>

namespace {

using panel::advance;
using panel::BlowingAgent;
using panel::CureState;
using panel::isocyanate_left;
using panel::Recipe;

constexpr double kSpecificHeat = 1500.0;  // J/(kg K) of the foam

// Only the gelling reaction, nothing that boils.
Recipe gelling_only() {
  Recipe r = Recipe::pur();
  r.water = 0.0;
  r.trimerisation.prefactor = 0.0;
  r.blowing_agent.mass_fraction = 0.0;
  return r;
}

struct CupTest {
  double final_temperature;
  double gel_time;     ///< s until 60 % of the OH has reacted
  double trimer_time;  ///< s until half of the excess NCO has trimerised, -1 if never
  CureState state;
};

// A sample that loses no heat, the model of the cup test used to characterise
// foam systems.
CupTest adiabatic(const Recipe& r, double start, double duration = 600.0, double dt = 0.01) {
  CupTest out{.final_temperature = start, .gel_time = -1.0, .trimer_time = -1.0, .state = {}};
  const double excess = r.isocyanate - r.hydroxyl - 2.0 * r.water;
  const int steps = static_cast<int>(std::lround(duration / dt));
  for (int k = 1; k <= steps; ++k) {
    out.final_temperature += advance(r, out.state, out.final_temperature, dt) / kSpecificHeat;
    if (out.gel_time < 0.0 && out.state.gel >= 0.6) out.gel_time = k * dt;
    if (out.trimer_time < 0.0 && out.state.trimer * r.isocyanate >= 0.5 * excess) {
      out.trimer_time = k * dt;
    }
  }
  return out;
}

TEST(Chemistry, IsothermalGellingMatchesClosedForm) {
  // dX/dt = k (c_NCO0 - c_OH0 X)(1 - X) has the solution
  //   X = r (e^(kappa t) - 1) / (r e^(kappa t) - 1),  r = NCO/OH,  kappa = k c_OH0 (r - 1).
  const Recipe recipe = gelling_only();
  const double temperature = 320.0, dt = 0.001, time = 80.0;
  CureState state;
  for (int k = 0; k < 80000; ++k) advance(recipe, state, temperature, dt);

  const double ratio = recipe.isocyanate / recipe.hydroxyl;
  const double kappa = recipe.gelling.rate_constant(temperature) * recipe.hydroxyl *
                       recipe.reacting_density * (ratio - 1.0);
  const double growth = std::exp(kappa * time);
  const double expected = ratio * (growth - 1.0) / (ratio * growth - 1.0);
  EXPECT_NEAR(state.gel, expected, 1e-4);
  EXPECT_GT(state.gel, 0.5);  // well into the reaction
  EXPECT_LT(state.gel, 0.95);
}

TEST(Chemistry, IsFirstOrderAccurateInTime) {
  const auto gel_after = [](double dt) {
    const Recipe recipe = gelling_only();
    CureState state;
    const int steps = static_cast<int>(std::lround(20.0 / dt));
    for (int k = 0; k < steps; ++k) advance(recipe, state, 320.0, dt);
    return state.gel;
  };
  const double reference = gel_after(0.0005);
  const double coarse = std::abs(gel_after(0.4) - reference);
  const double fine = std::abs(gel_after(0.2) - reference);
  EXPECT_NEAR(coarse / fine, 2.0, 0.15);
}

TEST(Chemistry, RateFollowsArrhenius) {
  const Recipe recipe = gelling_only();
  const auto initial_rate = [&](double temperature) {
    CureState state;
    advance(recipe, state, temperature, 1e-6);
    return state.gel / 1e-6;
  };
  const double cold = 295.0, warm = 335.0;
  const double expected =
      std::exp(-recipe.gelling.activation_energy / panel::kGasConstant * (1.0 / warm - 1.0 / cold));
  EXPECT_NEAR(initial_rate(warm) / initial_rate(cold), expected, 1e-4 * expected);
  EXPECT_GT(expected, 5.0);  // 40 K make the reaction several times faster
}

TEST(Chemistry, CupTestEndsAtTheAdiabaticTemperature) {
  const double start = 295.15;

  // PUR: polyol and water react completely and the small NCO excess stays.
  const Recipe pur = Recipe::pur();
  const CupTest pur_cup = adiabatic(pur, start, 3600.0, 0.02);
  EXPECT_NEAR(pur_cup.final_temperature, start + pur.total_heat() / kSpecificHeat, 0.05);
  EXPECT_NEAR(pur_cup.state.gel, 1.0, 1e-4);
  EXPECT_NEAR(pur_cup.state.blow, 1.0, 1e-4);
  EXPECT_EQ(pur_cup.state.evaporated, 1.0);
  EXPECT_GT(isocyanate_left(pur, pur_cup.state), 0.5);
  EXPECT_GT(pur.total_heat() / kSpecificHeat, 100.0);  // a strong exotherm

  // PIR: trimerisation uses up the NCO. It competes with the last of the
  // polyol, so the end temperature sits just below the all-reacted bound.
  const Recipe pir = Recipe::pir();
  const CupTest pir_cup = adiabatic(pir, start, 3600.0, 0.02);
  const double bound = start + pir.total_heat() / kSpecificHeat;
  EXPECT_LE(pir_cup.final_temperature, bound + 1e-6);
  EXPECT_NEAR(pir_cup.final_temperature, bound, 0.5);
  EXPECT_GT(pir_cup.state.gel, 0.99);
  EXPECT_LT(isocyanate_left(pir, pir_cup.state), 1e-3);
}

TEST(Chemistry, ReturnedHeatEqualsTheEnthalpyOfWhatReacted) {
  const Recipe recipe = Recipe::pir();
  CureState state;
  double temperature = 295.15, released = 0.0;
  for (int k = 0; k < 6000; ++k) {
    const double heat = advance(recipe, state, temperature, 0.01);
    released += heat;
    temperature += heat / kSpecificHeat;
  }
  const double expected =
      recipe.gelling.heat * recipe.hydroxyl * state.gel +
      recipe.blowing.heat * recipe.water * state.blow +
      recipe.trimerisation.heat * recipe.isocyanate * state.trimer -
      recipe.blowing_agent.latent_heat * recipe.blowing_agent.mass_fraction * state.evaporated;
  EXPECT_GT(released, 5.0e4);
  EXPECT_NEAR(released, expected, 1e-9 * expected);
}

TEST(Chemistry, PresetsHaveRealisticReactionTimes) {
  const CupTest pur = adiabatic(Recipe::pur(), 295.15);
  const CupTest pir = adiabatic(Recipe::pir(), 295.15);
  // Panel systems gel within about a minute of mixing.
  EXPECT_GT(pur.gel_time, 20.0);
  EXPECT_LT(pur.gel_time, 90.0);
  EXPECT_GT(pir.gel_time, 20.0);
  EXPECT_LT(pir.gel_time, 90.0);
  // Isocyanurate forms after the urethane, and it makes PIR run hotter.
  EXPECT_LT(pur.trimer_time, 0.0);
  EXPECT_GT(pir.trimer_time, pir.gel_time);
  EXPECT_GT(pir.final_temperature, pur.final_temperature + 15.0);
  EXPECT_NEAR(Recipe::pur().index(), 1.2, 0.01);
  EXPECT_NEAR(Recipe::pir().index(), 2.5, 0.02);
}

TEST(Chemistry, BlowingAgentBoilsOffOnceAndTakesItsLatentHeat) {
  Recipe recipe = Recipe::pur();
  recipe.gelling.prefactor = 0.0;  // no reactions: only the phase change
  recipe.blowing.prefactor = 0.0;
  const BlowingAgent& agent = recipe.blowing_agent;
  const double latent = agent.latent_heat * agent.mass_fraction;
  CureState state;

  EXPECT_EQ(advance(recipe, state, agent.boiling_temperature - 5.0, 1.0), 0.0);
  EXPECT_EQ(state.evaporated, 0.0);

  const double half =
      advance(recipe, state, agent.boiling_temperature + 0.5 * agent.boiling_range, 1.0);
  EXPECT_NEAR(half, -0.5 * latent, 1e-9 * latent);
  EXPECT_NEAR(state.evaporated, 0.5, 1e-12);

  // Cooling does not put it back, and holding the temperature costs nothing.
  EXPECT_EQ(advance(recipe, state, agent.boiling_temperature - 5.0, 1.0), 0.0);
  EXPECT_EQ(advance(recipe, state, agent.boiling_temperature + 0.5 * agent.boiling_range, 1.0),
            0.0);

  const double rest = advance(recipe, state, 400.0, 1.0);
  EXPECT_NEAR(half + rest, -latent, 1e-9 * latent);
  EXPECT_EQ(state.evaporated, 1.0);
}

TEST(Chemistry, HfoFrothsAtMixTemperatureAndPentaneDoesNot) {
  Recipe recipe = Recipe::pur();
  CureState pentane;
  advance(recipe, pentane, 295.15, 1e-6);
  EXPECT_EQ(pentane.evaporated, 0.0);

  recipe.blowing_agent = BlowingAgent::hfo_1233zd(0.08);
  CureState hfo;
  advance(recipe, hfo, 295.15, 1e-6);
  EXPECT_GT(hfo.evaporated, 0.1);
}

TEST(Chemistry, StaysWithinBoundsForAnyStepSize) {
  for (const Recipe& recipe : {Recipe::pur(), Recipe::pir()}) {
    for (const double dt : {1.0, 100.0, 1.0e6}) {
      CureState state;
      double released = 0.0;
      for (int k = 0; k < 50; ++k) {
        released += advance(recipe, state, 420.0, dt);
        EXPECT_GE(state.gel, 0.0);
        EXPECT_LE(state.gel, 1.0);
        EXPECT_GE(state.blow, 0.0);
        EXPECT_LE(state.blow, 1.0);
        // Never more NCO consumed than was put in.
        EXPECT_LE(recipe.hydroxyl * state.gel + 2.0 * recipe.water * state.blow +
                      recipe.isocyanate * state.trimer,
                  recipe.isocyanate * (1.0 + 1e-12));
      }
      EXPECT_LE(released, recipe.total_heat() * (1.0 + 1e-9));
    }
  }
}

TEST(Chemistry, SpentFoamIsInert) {
  for (const Recipe& recipe : {Recipe::pur(), Recipe::pir()}) {
    CureState state = CureState::spent(recipe);
    EXPECT_EQ(advance(recipe, state, 400.0, 10.0), 0.0);
    EXPECT_EQ(state.gel, 1.0);
    EXPECT_EQ(state.evaporated, 1.0);
  }
}

TEST(Chemistry, RejectsNonPhysicalRecipes) {
  EXPECT_NO_THROW(panel::validate(Recipe::pur()));
  EXPECT_NO_THROW(panel::validate(Recipe::pir()));
  Recipe no_isocyanate = Recipe::pur();
  no_isocyanate.isocyanate = 0.0;
  EXPECT_THROW(panel::validate(no_isocyanate), std::invalid_argument);
  Recipe negative_rate = Recipe::pur();
  negative_rate.gelling.prefactor = -1.0;
  EXPECT_THROW(panel::validate(negative_rate), std::invalid_argument);
  Recipe flat_boiling = Recipe::pur();
  flat_boiling.blowing_agent.boiling_range = 0.0;
  EXPECT_THROW(panel::validate(flat_boiling), std::invalid_argument);
}

}  // namespace

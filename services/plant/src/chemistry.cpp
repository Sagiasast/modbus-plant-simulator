#include "panel/chemistry.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace panel {

double Reaction::rate_constant(double temperature) const noexcept {
  return prefactor * std::exp(-activation_energy / (kGasConstant * temperature));
}

BlowingAgent BlowingAgent::n_pentane(double mass_fraction) noexcept {
  return {.mass_fraction = mass_fraction,
          .boiling_temperature = 309.2,  // 36 C
          .boiling_range = 20.0,
          .latent_heat = 3.6e5};
}

BlowingAgent BlowingAgent::hfo_1233zd(double mass_fraction) noexcept {
  return {.mass_fraction = mass_fraction,
          .boiling_temperature = 292.2,  // 19 C: it froths as soon as it is mixed in
          .boiling_range = 20.0,
          .latent_heat = 1.9e5};
}

double Recipe::index() const noexcept { return isocyanate / (hydroxyl + 2.0 * water); }

double Recipe::total_heat() const noexcept {
  const double excess = std::max(0.0, isocyanate - hydroxyl - 2.0 * water);
  const double trimer = trimerisation.prefactor > 0.0 ? trimerisation.heat * excess : 0.0;
  return gelling.heat * hydroxyl + blowing.heat * water + trimer -
         blowing_agent.latent_heat * blowing_agent.mass_fraction;
}

Recipe Recipe::pur() {
  // Per 100 parts of polyether polyol (OH number 400): 2 water, 12 pentane,
  // 15 flame retardant, 4 surfactant and catalysts, 152 polymeric MDI.
  return Recipe{
      .hydroxyl = 2.50,
      .water = 0.39,
      .isocyanate = 3.93,
      .reacting_density = 1100.0,
      .gelling = {.prefactor = 12.0, .activation_energy = 40.0e3, .heat = 70.0e3},
      .blowing = {.prefactor = 4.0, .activation_energy = 35.0e3, .heat = 86.0e3},
      .trimerisation = {.prefactor = 0.0, .activation_energy = 70.0e3, .heat = 60.0e3},
      .blowing_agent = BlowingAgent::n_pentane(0.042),
  };
}

Recipe Recipe::pir() {
  // Per 100 parts of polyester polyol (OH number 240): 0.8 water, 16 pentane,
  // 15 flame retardant, 5 surfactant and catalysts, 175 polymeric MDI.
  return Recipe{
      .hydroxyl = 1.37,
      .water = 0.14,
      .isocyanate = 4.14,
      .reacting_density = 1100.0,
      .gelling = {.prefactor = 20.0, .activation_energy = 40.0e3, .heat = 70.0e3},
      .blowing = {.prefactor = 6.0, .activation_energy = 35.0e3, .heat = 86.0e3},
      .trimerisation = {.prefactor = 1.0e8, .activation_energy = 70.0e3, .heat = 60.0e3},
      .blowing_agent = BlowingAgent::n_pentane(0.051),
  };
}

CureState CureState::spent(const Recipe& recipe) noexcept {
  const double excess = std::max(0.0, recipe.isocyanate - recipe.hydroxyl - 2.0 * recipe.water);
  return {.gel = 1.0,
          .blow = 1.0,
          .trimer = recipe.isocyanate > 0.0 ? excess / recipe.isocyanate : 0.0,
          .evaporated = 1.0};
}

double isocyanate_left(const Recipe& recipe, const CureState& state) noexcept {
  return std::max(0.0, recipe.isocyanate - recipe.hydroxyl * state.gel -
                           2.0 * recipe.water * state.blow - recipe.isocyanate * state.trimer);
}

double advance(const Recipe& recipe, CureState& state, double temperature, double dt) noexcept {
  double heat = 0.0;

  const double left = isocyanate_left(recipe, state);
  if (left > 0.0) {
    // Mass-action rates, all proportional to the NCO still available:
    //   d gel / dt    = k_g c_NCO (1 - gel)
    //   d blow / dt   = k_w c_NCO (1 - blow)
    //   d n_trim / dt = k_t n_NCO
    // Backward Euler in each reaction's own variable: x' = x + a (1 - x').
    const double c_nco = left * recipe.reacting_density;  // mol/m^3
    const double a_gel = recipe.gelling.rate_constant(temperature) * c_nco * dt;
    const double a_blow = recipe.blowing.rate_constant(temperature) * c_nco * dt;
    const double a_trim = recipe.trimerisation.prefactor > 0.0
                              ? recipe.trimerisation.rate_constant(temperature) * dt
                              : 0.0;

    double d_gel = (1.0 - state.gel) * a_gel / (1.0 + a_gel);
    double d_blow = (1.0 - state.blow) * a_blow / (1.0 + a_blow);
    double d_trim = left * a_trim / (1.0 + a_trim);  // mol NCO per kg

    // The three share one pool of NCO. If a very long step asks for more than
    // is left, scale them down together.
    const double demand = recipe.hydroxyl * d_gel + 2.0 * recipe.water * d_blow + d_trim;
    if (demand > left) {
      const double scale = left / demand;
      d_gel *= scale;
      d_blow *= scale;
      d_trim *= scale;
    }

    state.gel += d_gel;
    state.blow += d_blow;
    state.trimer += d_trim / recipe.isocyanate;
    heat += recipe.gelling.heat * recipe.hydroxyl * d_gel +
            recipe.blowing.heat * recipe.water * d_blow + recipe.trimerisation.heat * d_trim;
  }

  // Blowing agent: the fraction out of solution follows the temperature
  // across the boiling range and never goes back in.
  const BlowingAgent& agent = recipe.blowing_agent;
  if (agent.mass_fraction > 0.0) {
    const double target =
        std::clamp((temperature - agent.boiling_temperature) / agent.boiling_range, 0.0, 1.0);
    if (target > state.evaporated) {
      heat -= agent.latent_heat * agent.mass_fraction * (target - state.evaporated);
      state.evaporated = target;
    }
  }
  return heat;
}

void validate(const Recipe& r) {
  const auto require = [](bool ok, const char* what) {
    if (!ok) throw std::invalid_argument{what};
  };
  require(r.isocyanate > 0.0 && r.hydroxyl >= 0.0 && r.water >= 0.0,
          "Recipe: amounts must not be negative and isocyanate must be present");
  require(r.reacting_density > 0.0, "Recipe: reacting density must be positive");
  for (const Reaction* reaction : {&r.gelling, &r.blowing, &r.trimerisation}) {
    require(reaction->prefactor >= 0.0 && reaction->activation_energy >= 0.0,
            "Recipe: rate parameters must not be negative");
  }
  require(r.blowing_agent.mass_fraction >= 0.0 && r.blowing_agent.mass_fraction < 1.0 &&
              r.blowing_agent.boiling_range > 0.0 && r.blowing_agent.latent_heat >= 0.0,
          "Recipe: blowing agent parameters out of range");
}

}  // namespace panel

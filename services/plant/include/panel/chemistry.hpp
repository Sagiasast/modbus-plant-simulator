#pragma once

namespace panel {

inline constexpr double kGasConstant = 8.314462618;  ///< J/(mol K)

/// One reaction: Arrhenius rate constant and heat released per mole.
struct Reaction {
  double prefactor;          ///< rate constant at infinite temperature, units below
  double activation_energy;  ///< J/mol
  double heat;               ///< J released per mole reacted

  [[nodiscard]] double rate_constant(double temperature) const noexcept;
};

/// Physical blowing agent: a liquid dissolved in the mix that boils off as
/// the foam heats up. It does not react. It takes its latent heat out of the
/// foam and supplies most of the cell gas.
struct BlowingAgent {
  double mass_fraction;        ///< kg per kg of mix
  double boiling_temperature;  ///< K, where evaporation starts
  double boiling_range;        ///< K over which all of it leaves the solution
  double latent_heat;          ///< J/kg

  [[nodiscard]] static BlowingAgent n_pentane(double mass_fraction) noexcept;
  [[nodiscard]] static BlowingAgent hfo_1233zd(double mass_fraction) noexcept;
};

/// Foam formulation, per kilogram of the complete mix.
///
/// Three reactions compete for the isocyanate groups (NCO):
///   gelling        NCO + OH   -> urethane           builds the polymer
///   blowing        2 NCO + H2O -> urea + CO2        makes gas
///   trimerisation  3 NCO      -> isocyanurate       PIR only, needs K salts
/// Catalysts are not species here, they are what sets the prefactors.
/// Surfactant and flame retardant only count as mass.
///
/// The rate constants of the presets are illustrative. They give realistic
/// reaction times and temperatures but belong to no real product: fit them to
/// a cup test of the actual system before trusting any number.
struct Recipe {
  double hydroxyl;          ///< mol OH per kg mix
  double water;             ///< mol H2O per kg mix
  double isocyanate;        ///< mol NCO per kg mix
  double reacting_density;  ///< kg/m^3 of the liquid in which the reactions run

  Reaction gelling;        ///< prefactor in m^3/(mol s)
  Reaction blowing;        ///< prefactor in m^3/(mol s), heat per mole of water
  Reaction trimerisation;  ///< prefactor in 1/s, heat per mole of NCO; 0 disables it

  BlowingAgent blowing_agent;

  /// Isocyanate index: NCO supplied over NCO needed by polyol and water.
  [[nodiscard]] double index() const noexcept;
  /// Heat released per kg of mix if everything reacts and all the blowing
  /// agent boils off [J/kg].
  [[nodiscard]] double total_heat() const noexcept;

  /// Polyether polyol, index 1.2, amine catalysts, n-pentane.
  [[nodiscard]] static Recipe pur();
  /// Polyester polyol, index 2.5, amine and potassium catalysts, n-pentane.
  [[nodiscard]] static Recipe pir();
};

/// Progress of the reactions at one point in the foam.
struct CureState {
  double gel = 0.0;         ///< fraction of the OH groups reacted, 0..1
  double blow = 0.0;        ///< fraction of the water reacted, 0..1
  double trimer = 0.0;      ///< fraction of the initial NCO trimerised
  double evaporated = 0.0;  ///< fraction of the blowing agent boiled off, 0..1

  /// Fully reacted foam: nothing left to release heat.
  [[nodiscard]] static CureState spent(const Recipe& recipe) noexcept;
};

/// NCO groups still unreacted [mol per kg mix].
[[nodiscard]] double isocyanate_left(const Recipe& recipe, const CureState& state) noexcept;

/// Advance the reactions at one point by dt [s] at the given temperature [K].
/// Returns the net heat released during the step [J per kg of mix], reaction
/// heat minus the latent heat of the blowing agent that boiled off.
///
/// Each conversion is taken implicitly in itself, so it stays within its
/// bounds for any step size, and the isocyanate can never go negative. The
/// temperature is taken from the start of the step: accurate for steps well
/// below the reaction time, which is seconds at its fastest.
///
/// Plain arithmetic plus one exp() per reaction: bounded work, no allocation.
double advance(const Recipe& recipe, CureState& state, double temperature, double dt) noexcept;

/// @throws std::invalid_argument on a non-physical recipe.
void validate(const Recipe& recipe);

}  // namespace panel

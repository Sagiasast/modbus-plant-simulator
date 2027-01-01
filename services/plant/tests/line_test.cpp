#include "panel/line.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <stdexcept>

namespace {

using panel::LineParams;
using panel::PanelLine;
using panel::StationKind;

// Oven and belts with so much heat capacity that they hold `temperature`.
LineParams held_at(double temperature) {
  LineParams p = LineParams::reference();
  p.oven.heat_capacity = 1e18;
  for (auto& zone : p.press) zone.heat_capacity = 1e18;
  p.initial_equipment_temperature = temperature;
  return p;
}

// Thermostats like the ones in plant_headless.
void thermostats(PanelLine& line, double oven, double belts) {
  line.set_oven_heater(0.2 * (oven - line.oven().temperature));
  for (std::size_t z = 0; z < line.press_zone_count(); ++z) {
    line.set_press_heater(z, 0.2 * (belts - line.press_zone(z).temperature));
  }
}

TEST(PanelLine, SheetTemperatureAlongOvenAndGapMatchesAnalyticSolution) {
  const double t_oven = 333.15;
  const LineParams p = held_at(t_oven);
  PanelLine line{p};
  const double v = 0.1;
  line.set_line_speed(v);
  for (int k = 0; k < 10000; ++k) line.step(0.02);  // 200 s, the sheets need 80 s to the lay-down

  // A sheet moving at v through air at T sees dT/dx = 2 h (T_air - T) / (C v).
  const auto expected = [&](double capacity, double x) {
    const double t_in = p.sheet_entry_temperature;
    const double in_oven = std::min(x, p.oven.length);
    const double at_exit =
        t_oven + (t_in - t_oven) * std::exp(-2.0 * p.oven.sheet_htc * in_oven / (capacity * v));
    if (x <= p.oven.length) return at_exit;
    return p.ambient_temperature +
           (at_exit - p.ambient_temperature) *
               std::exp(-2.0 * p.ambient_htc * (x - p.oven.length) / (capacity * v));
  };

  // The model is first order in time: a slice has been exposed for up to one
  // step longer than x / v, worth 0.03 K where the sheet heats fastest.
  int checked = 0;
  for (std::size_t i = 0; i < line.slice_count(); ++i) {
    const auto s = line.slice(i);
    if (s.foamed) continue;
    const double x = line.slice_position(i);
    EXPECT_NEAR(s.bottom, expected(p.bottom_skin.areal_capacity(), x), 0.05) << "x = " << x;
    EXPECT_NEAR(s.top, expected(p.top_skin.areal_capacity(), x), 0.05) << "x = " << x;
    ++checked;
  }
  EXPECT_EQ(checked, 16);  // 8 m of bare sheet in 0.5 m slices
  // The thinner top sheet heats faster, and both are well above ambient.
  const auto exit = line.sample(p.oven.length);
  EXPECT_GT(exit.top, exit.bottom);
  EXPECT_GT(exit.bottom, p.ambient_temperature + 25.0);
}

TEST(PanelLine, EnergyBooksClose) {
  PanelLine line{LineParams::reference()};
  line.set_line_speed(0.1);
  const double stored_before = line.product_heat_content();
  for (int k = 0; k < 36000; ++k) {  // 1 h
    thermostats(line, 333.15, 333.15);
    line.step(0.1);
  }
  const auto& e = line.ledger();
  ASSERT_GT(e.heaters, 0.0);
  EXPECT_LT(std::abs(e.equipment_imbalance()) / e.heaters, 1e-10);

  // Product side: what came in and what the equipment delivered either left
  // with the panel, went to the hall, or is still on the line.
  const double stored = line.product_heat_content() - stored_before;
  const double defect =
      e.to_product + e.product_in + e.reaction - e.product_ambient_loss - e.product_out - stored;
  ASSERT_GT(e.to_product, 0.0);
  EXPECT_LT(std::abs(defect) / e.to_product, 1e-9);
  // Every term of both budgets is exercised.
  EXPECT_GT(e.equipment_loss, 0.0);
  EXPECT_GT(e.equipment_storage, 0.0);
  EXPECT_GT(e.product_in, 0.0);
  EXPECT_GT(e.product_ambient_loss, 0.0);
  EXPECT_GT(e.product_out, 0.0);
  EXPECT_GT(e.reaction, 0.0);
}

TEST(PanelLine, IsDeterministic) {
  const auto run = [] {
    PanelLine line{LineParams::reference()};
    for (int k = 1; k <= 20000; ++k) {
      line.set_line_speed(0.1 + 0.05 * std::sin(0.001 * k));
      thermostats(line, 333.15, 328.15);
      line.step(0.1);
    }
    return line;
  };
  const PanelLine a = run();
  const PanelLine b = run();
  for (std::size_t i = 0; i < a.slice_count(); ++i) {
    EXPECT_EQ(a.slice_position(i), b.slice_position(i));
    EXPECT_EQ(a.slice(i).bottom, b.slice(i).bottom);  // bit-identical
    EXPECT_EQ(a.slice(i).top, b.slice(i).top);
    EXPECT_EQ(a.slice(i).core, b.slice(i).core);
  }
  EXPECT_EQ(a.oven().temperature, b.oven().temperature);
  for (std::size_t z = 0; z < a.press_zone_count(); ++z) {
    EXPECT_EQ(a.press_zone(z).temperature, b.press_zone(z).temperature);
  }
}

TEST(PanelLine, RestsAtAmbientWithHeatersOff) {
  LineParams p = LineParams::reference();
  p.mix_temperature = p.ambient_temperature;
  p.recipe.reset();  // inert foam, otherwise the reaction would warm it
  PanelLine line{p};
  line.set_line_speed(0.15);
  for (int k = 0; k < 20000; ++k) line.step(0.1);
  EXPECT_NEAR(line.oven().temperature, p.ambient_temperature, 1e-9);
  for (std::size_t i = 0; i < line.slice_count(); ++i) {
    const auto s = line.slice(i);
    EXPECT_NEAR(s.bottom, p.ambient_temperature, 1e-9);
    EXPECT_NEAR(s.top, p.ambient_temperature, 1e-9);
    EXPECT_NEAR(s.core, p.ambient_temperature, 1e-9);
  }
}

TEST(PanelLine, StoppedLineSoaksToTheEquipmentTemperature) {
  const double t_set = 333.15;
  const LineParams p = held_at(t_set);
  PanelLine line{p};                               // speed stays 0
  for (int k = 0; k < 4000; ++k) line.step(20.0);  // 22 h, the implicit scheme allows the big step

  EXPECT_EQ(line.produced_length(), 0.0);
  for (std::size_t i = 0; i < line.slice_count(); ++i) {
    const auto s = line.slice(i);
    const auto station = line.station_at(line.slice_position(i)).kind;
    if (station == StationKind::Oven || station == StationKind::Press) {
      EXPECT_NEAR(s.bottom, t_set, 1e-3);
      EXPECT_NEAR(s.top, t_set, 1e-3);
      EXPECT_NEAR(s.core, t_set, 1e-3);
    } else {
      EXPECT_NEAR(s.core, p.ambient_temperature, 1e-3);
    }
  }
}

TEST(PanelLine, FasterLineLeavesTheSheetsCooler) {
  const auto sheet_at_oven_exit = [](double speed) {
    const LineParams p = held_at(333.15);
    PanelLine line{p};
    line.set_line_speed(speed);
    for (int k = 0; k < 6000; ++k) line.step(0.05);
    return line.sample(p.oven.length).bottom;
  };
  EXPECT_GT(sheet_at_oven_exit(0.05), sheet_at_oven_exit(0.20) + 5.0);
}

TEST(PanelLine, BeltsAloneWarmTheFacesLongBeforeTheCore) {
  LineParams p = held_at(333.15);
  p.recipe.reset();  // inert foam: conduction only
  PanelLine line{p};
  line.set_line_speed(0.1);
  for (int k = 0; k < 12000; ++k) line.step(0.05);  // 10 min, 4 min in the press

  const auto exit = line.sample(p.laydown_position() + p.press_length() - 0.01);
  ASSERT_TRUE(exit.foamed);
  EXPECT_NEAR(exit.bottom, 333.15, 2.0);
  EXPECT_NEAR(exit.top, 333.15, 2.0);
  // Without reaction heat the mid-plane has not noticed the belts yet.
  EXPECT_NEAR(exit.core, p.mix_temperature, 0.5);
  EXPECT_EQ(exit.cure_core, 0.0);
}

TEST(PanelLine, ReactionHeatsTheCoreFarAboveTheBelts) {
  const double t_belt = 333.15;
  const LineParams p = held_at(t_belt);
  PanelLine line{p};
  line.set_line_speed(0.1);
  for (int k = 0; k < 6000; ++k) line.step(0.1);  // 10 min, 4 min in the press

  const auto exit = line.sample(p.laydown_position() + p.press_length() - 0.01);
  ASSERT_TRUE(exit.foamed);
  EXPECT_GT(exit.core, t_belt + 60.0);
  EXPECT_NEAR(exit.peak, exit.core, 0.1);  // hottest at the mid-plane
  // The belts hold the steel facings close to their own temperature.
  EXPECT_NEAR(exit.bottom, t_belt, 3.0);
  EXPECT_NEAR(exit.top, t_belt, 3.0);
  // The hot mid-plane is fully cured. The foam next to the facings stays at
  // belt temperature, reacts more slowly and is the last to finish.
  EXPECT_GT(exit.cure_core, 0.99);
  EXPECT_GT(exit.cure_min, 0.85);
  EXPECT_LT(exit.cure_min, exit.cure_core - 0.02);
  // By the last zone the panel gives heat to the belts instead of taking it.
  EXPECT_LT(line.press_zone(2).heat_to_product, 0.0);
  EXPECT_GT(line.ledger().reaction, 0.0);
}

TEST(PanelLine, SlowerLineIsFurtherCuredAtTheSamePlace) {
  const auto cure_early_in_press = [](double speed) {
    const LineParams p = held_at(333.15);
    PanelLine line{p};
    line.set_line_speed(speed);
    for (int k = 0; k < 6000; ++k) line.step(0.1);
    return line.sample(p.laydown_position() + 4.0).cure_min;
  };
  const double slow = cure_early_in_press(0.05);  // 80 s after the lay-down
  const double fast = cure_early_in_press(0.20);  // 20 s after the lay-down
  EXPECT_GT(slow, fast + 0.3);
  EXPECT_GT(fast, 0.0);
}

TEST(PanelLine, PirRunsHotterThanPur) {
  const auto peak_at_press_exit = [](const panel::Recipe& recipe) {
    LineParams p = held_at(333.15);
    p.recipe = recipe;
    PanelLine line{p};
    line.set_line_speed(0.1);
    for (int k = 0; k < 6000; ++k) line.step(0.1);
    return line.sample(p.laydown_position() + p.press_length() - 0.01).peak;
  };
  EXPECT_GT(peak_at_press_exit(panel::Recipe::pir()),
            peak_at_press_exit(panel::Recipe::pur()) + 15.0);
}

// ---- changing the foam while the line runs --------------------------------

// A line in production with the first recipe, labelled 1, at 6 m/min.
PanelLine in_production(const LineParams& base) {
  LineParams p = base;
  p.recipe = panel::Recipe::pur();
  p.recipe_id = 1;
  PanelLine line{p};
  line.set_line_speed(0.1);
  for (int k = 0; k < 6000; ++k) line.step(0.1);  // 10 min
  return line;
}

TEST(PanelLine, TheFoamIsLabelledWhereThereIsFoam) {
  LineParams p = LineParams::reference();
  p.recipe_id = 7;
  const PanelLine line{p};
  EXPECT_EQ(line.recipe_id(), 7);
  // The panel the line is threaded with counts as the foam it starts with.
  EXPECT_EQ(line.sample(p.laydown_position() + 1.0).recipe_id, 7);
  EXPECT_EQ(line.sample(p.laydown_position() - 1.0).recipe_id, 0);  // bare sheets
}

TEST(PanelLine, ANewFoamTravelsWithTheProduct) {
  const LineParams p = LineParams::reference();
  PanelLine line = in_production(p);
  const double head = p.laydown_position();
  const double exit = head + p.press_length() - 0.01;

  line.set_recipe(panel::Recipe::pir(), 2);
  EXPECT_EQ(line.recipe_id(), 2);
  // Nothing on the line has changed yet.
  EXPECT_EQ(line.sample(head + 0.5).recipe_id, 1);
  EXPECT_EQ(line.sample(exit).recipe_id, 1);

  // Two minutes at 6 m/min: the new foam is 12 m into the 24 m press.
  for (int k = 0; k < 1200; ++k) line.step(0.1);
  EXPECT_EQ(line.sample(head + 0.5).recipe_id, 2);
  EXPECT_EQ(line.sample(head + 11.0).recipe_id, 2);
  EXPECT_EQ(line.sample(head + 13.0).recipe_id, 1);
  EXPECT_EQ(line.sample(exit).recipe_id, 1);

  // Two more and a little: it has reached the exit.
  for (int k = 0; k < 1250; ++k) line.step(0.1);
  EXPECT_EQ(line.sample(exit).recipe_id, 2);
}

TEST(PanelLine, TheFoamFrontIsWhereTheFoamChanges) {
  const LineParams p = LineParams::reference();
  PanelLine line = in_production(p);
  EXPECT_EQ(line.foam_front(), 0.0);  // one foam all along

  line.set_recipe(panel::Recipe::pir(), 2);
  EXPECT_EQ(line.foam_front(), 0.0);  // chosen, not laid yet
  // A minute at 6 m/min: the new foam is 6 m behind the lay-down.
  for (int k = 0; k < 600; ++k) line.step(0.1);
  const double front = line.foam_front();
  EXPECT_NEAR(front, p.laydown_position() + 6.0, p.slice_length);
  EXPECT_EQ(line.sample(front - p.slice_length).recipe_id, 2);
  EXPECT_EQ(line.sample(front + p.slice_length).recipe_id, 1);

  // It travels with the product, and a second change is the one it names.
  for (int k = 0; k < 600; ++k) line.step(0.1);
  EXPECT_NEAR(line.foam_front(), front + 6.0, 1e-6);
  line.set_recipe(panel::Recipe::pur(), 1);
  for (int k = 0; k < 100; ++k) line.step(0.1);
  EXPECT_NEAR(line.foam_front(), p.laydown_position() + 1.0, p.slice_length);

  // Once the last of the old foam has left the line there is none.
  for (int k = 0; k < 6000; ++k) line.step(0.1);
  EXPECT_EQ(line.foam_front(), 0.0);
}

TEST(PanelLine, ProducedLengthGrowsWithEveryStep) {
  PanelLine line{LineParams::reference()};
  line.set_line_speed(0.1);
  double before = line.produced_length();
  for (int k = 0; k < 100; ++k) {
    line.step(0.1);
    EXPECT_NEAR(line.produced_length() - before, 0.01, 1e-9);
    before = line.produced_length();
  }
  EXPECT_NEAR(line.produced_length(), 1.0, 1e-9);
}

TEST(PanelLine, FoamInThePressGoesOnReactingByItsOwnRecipe) {
  // Belts that hold their temperature, so that what happens at the entry of
  // the press cannot reach the exit through them.
  const LineParams p = held_at(333.15);
  PanelLine changed = in_production(p);
  PanelLine unchanged = in_production(p);
  changed.set_recipe(panel::Recipe::pir(), 2);
  const double head = p.laydown_position();
  const double exit = head + p.press_length() - 0.01;

  for (int k = 0; k < 1200; ++k) {  // the new foam is halfway
    changed.step(0.1);
    unchanged.step(0.1);
  }
  // The first foam leaves the press exactly as if nothing had been changed.
  EXPECT_EQ(changed.sample(exit).cure_min, unchanged.sample(exit).cure_min);
  EXPECT_EQ(changed.sample(exit).core, unchanged.sample(exit).core);
  // Behind it the other foam reacts its own way. 80 s after the lay-down PIR
  // is still well behind PUR: it starts slower and ends hotter.
  EXPECT_LT(changed.sample(head + 8.0).peak, unchanged.sample(head + 8.0).peak - 20.0);

  // Once the new foam fills the press, the exit is that of a PIR line.
  for (int k = 0; k < 2400; ++k) changed.step(0.1);
  LineParams pir = p;
  pir.recipe = panel::Recipe::pir();
  PanelLine reference{pir};
  reference.set_line_speed(0.1);
  for (int k = 0; k < 6000; ++k) reference.step(0.1);
  EXPECT_NEAR(changed.sample(exit).peak, reference.sample(exit).peak, 0.05);
  EXPECT_NEAR(changed.sample(exit).cure_min, reference.sample(exit).cure_min, 1e-3);
}

TEST(PanelLine, ChoosingTheFoamThatIsLaidChangesNothing) {
  const LineParams p = LineParams::reference();
  PanelLine again = in_production(p);
  PanelLine untouched = in_production(p);
  again.set_recipe(panel::Recipe::pur(), 1);
  for (int k = 0; k < 3000; ++k) {
    again.step(0.1);
    untouched.step(0.1);
  }
  const double exit = p.laydown_position() + p.press_length() - 0.01;
  EXPECT_EQ(again.sample(exit).cure_min, untouched.sample(exit).cure_min);
  EXPECT_EQ(again.ledger().reaction, untouched.ledger().reaction);
  EXPECT_EQ(again.press_zone(0).temperature, untouched.press_zone(0).temperature);
}

TEST(PanelLine, TheEnergyBooksCloseAcrossAFoamChange) {
  PanelLine line{LineParams::reference()};
  line.set_line_speed(0.1);
  const double stored_before = line.product_heat_content();
  for (int k = 0; k < 12000; ++k) {  // 20 min, the foam changes after 10
    if (k == 6000) line.set_recipe(panel::Recipe::pir(), 2);
    thermostats(line, 333.15, 333.15);
    line.step(0.1);
  }
  const auto& e = line.ledger();
  ASSERT_GT(e.heaters, 0.0);
  EXPECT_LT(std::abs(e.equipment_imbalance()) / e.heaters, 1e-10);
  // Each cross-section released the heat of the foam it was laid with.
  const double stored = line.product_heat_content() - stored_before;
  const double defect =
      e.to_product + e.product_in + e.reaction - e.product_ambient_loss - e.product_out - stored;
  ASSERT_GT(e.to_product, 0.0);
  EXPECT_LT(std::abs(defect) / e.to_product, 1e-9);
}

TEST(PanelLine, AFoamThatCannotBeLaidIsRefused) {
  PanelLine line{LineParams::reference()};
  panel::Recipe broken = panel::Recipe::pur();
  broken.hydroxyl = -1.0;
  EXPECT_THROW(line.set_recipe(broken, 2), std::invalid_argument);
  EXPECT_EQ(line.recipe_id(), 0);  // still the foam it was built with

  LineParams inert = LineParams::reference();
  inert.recipe.reset();
  PanelLine conducting{inert};
  EXPECT_THROW(conducting.set_recipe(panel::Recipe::pur(), 1), std::logic_error);
  EXPECT_EQ(conducting.recipe_id(), 0);
}

TEST(PanelLine, PanelAlreadyOnTheLineAtStartIsInert) {
  PanelLine line{LineParams::reference()};  // stopped: no fresh foam arrives
  for (int k = 0; k < 2000; ++k) line.step(0.5);
  EXPECT_EQ(line.ledger().reaction, 0.0);
  EXPECT_EQ(line.slice(line.slice_count() - 1).cure_min, 1.0);
}

TEST(PanelLine, ProductIsFoamedExactlyPastTheLaydown) {
  const LineParams p = LineParams::reference();
  PanelLine line{p};
  line.set_line_speed(0.13);
  for (int k = 0; k < 7777; ++k) line.step(0.1);
  for (std::size_t i = 0; i < line.slice_count(); ++i) {
    EXPECT_EQ(line.slice(i).foamed, line.slice_position(i) >= p.laydown_position());
  }
}

TEST(PanelLine, TransportFollowsTheLineSpeed) {
  const LineParams p = LineParams::reference();
  PanelLine line{p};
  line.set_line_speed(0.1);
  for (int k = 0; k < 10000; ++k) line.step(0.1);  // 100 m of travel

  EXPECT_NEAR(line.produced_length(), 100.0, p.slice_length);
  EXPECT_EQ(line.slice_count(), 88u);
  EXPECT_GE(line.slice_position(0), 0.0);
  EXPECT_LT(line.slice_position(0), p.slice_length);
  for (std::size_t i = 1; i < line.slice_count(); ++i) {
    EXPECT_NEAR(line.slice_position(i) - line.slice_position(i - 1), p.slice_length, 1e-12);
  }
  EXPECT_LT(line.slice_position(line.slice_count() - 1), p.total_length());
}

TEST(PanelLine, HeaterWarmsItsBeltAndOnlyItsBelt) {
  LineParams p = LineParams::reference();
  PanelLine line{p};  // stopped line
  line.set_press_heater(1, 1.0);
  for (int k = 0; k < 6000; ++k) line.step(0.1);  // 10 min at 40 kW into 1.44 MJ/K

  const double no_losses = p.press[1].heater_power * 600.0 / p.press[1].heat_capacity;  // 16.7 K
  const double rise = line.press_zone(1).temperature - p.initial_equipment_temperature;
  EXPECT_LT(rise, no_losses);
  EXPECT_GT(rise, 0.7 * no_losses);
  EXPECT_NEAR(line.press_zone(0).temperature, p.initial_equipment_temperature, 0.2);
  EXPECT_NEAR(line.oven().temperature, p.initial_equipment_temperature, 1e-9);
}

TEST(PanelLine, SensorInterpolatesBetweenSlices) {
  const LineParams p = held_at(333.15);
  PanelLine line{p};
  line.set_line_speed(0.1);
  for (int k = 0; k < 2000; ++k) line.step(0.05);

  const double x1 = line.slice_position(4);
  const double x2 = line.slice_position(5);
  const auto a = line.slice(4);
  const auto b = line.slice(5);
  ASSERT_GT(std::abs(b.bottom - a.bottom), 0.5);
  EXPECT_NEAR(line.sample(x1 + 1e-12).bottom, a.bottom, 1e-6);
  EXPECT_NEAR(line.sample(0.5 * (x1 + x2)).bottom, 0.5 * (a.bottom + b.bottom), 1e-9);
  // Outside the line the sensor reads the nearest slice.
  EXPECT_EQ(line.sample(-5.0).bottom, line.slice(0).bottom);
  EXPECT_EQ(line.sample(1e6).core, line.slice(line.slice_count() - 1).core);
}

TEST(PanelLine, CommandsAreClamped) {
  PanelLine line{LineParams::reference()};
  line.set_line_speed(99.0);
  EXPECT_EQ(line.line_speed(), line.params().max_line_speed);
  line.set_line_speed(-1.0);
  EXPECT_EQ(line.line_speed(), 0.0);
  line.set_oven_heater(7.0);
  line.set_press_heater(0, -3.0);
  EXPECT_EQ(line.oven().heater_command, 1.0);
  EXPECT_EQ(line.press_zone(0).heater_command, 0.0);
  EXPECT_THROW(line.set_press_heater(9, 0.5), std::out_of_range);
}

TEST(PanelLine, MapsPositionsToStations) {
  const PanelLine line{LineParams::reference()};
  EXPECT_EQ(line.station_at(0.0).kind, StationKind::Oven);
  EXPECT_EQ(line.station_at(5.99).kind, StationKind::Oven);
  EXPECT_EQ(line.station_at(6.0).kind, StationKind::Gap);
  EXPECT_EQ(line.station_at(8.0).kind, StationKind::Press);
  EXPECT_EQ(line.station_at(8.0).press_zone, 0u);
  EXPECT_EQ(line.station_at(16.0).press_zone, 1u);
  EXPECT_EQ(line.station_at(31.99).press_zone, 2u);
  EXPECT_EQ(line.station_at(32.0).kind, StationKind::Cooling);
  EXPECT_DOUBLE_EQ(line.params().total_length(), 44.0);
}

TEST(PanelLine, RejectsNonPhysicalParameters) {
  LineParams no_press = LineParams::reference();
  no_press.press.clear();
  EXPECT_THROW(PanelLine{no_press}, std::invalid_argument);

  LineParams ragged = LineParams::reference();
  ragged.cooling_length = 12.2;  // not a whole number of 0.5 m slices
  EXPECT_THROW(PanelLine{ragged}, std::invalid_argument);

  LineParams celsius = LineParams::reference();
  celsius.ambient_temperature = -5.0;  // temperatures are kelvin
  EXPECT_THROW(PanelLine{celsius}, std::invalid_argument);

  LineParams no_skin = LineParams::reference();
  no_skin.top_skin.thickness = 0.0;
  EXPECT_THROW(PanelLine{no_skin}, std::invalid_argument);
}

}  // namespace

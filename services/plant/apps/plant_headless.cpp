// Batch runner: constant line speed, temperature setpoints, CSV output.
//
// The proportional thermostats below stand in for the controller service.
// Step 2 replaces this program with the fixed-rate loop and the Modbus TCP
// server, and the thermostats move out of the plant in step 3.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "panel/line.hpp"

namespace {

struct Options {
  double hours = 1.5;
  double dt = 0.1;
  double sample = 30.0;
  double speed = 0.1;  // m/s, 6 m/min
  double oven = 333.15;
  std::vector<double> belts{328.15, 333.15, 333.15};
  std::string recipe = "pur";
  std::filesystem::path out_dir = "out";
};

constexpr double kThermostatGain = 1.0;  // heater command per kelvin of error

void usage() {
  std::cout << "plant_headless [--hours H] [--dt S] [--sample S] [--speed M_PER_S]\n"
               "               [--oven K] [--belts K,K,K] [--recipe pur|pir|none]\n"
               "               [--out DIR]\n";
}

Options parse(int argc, char** argv) {
  Options o;
  for (int i = 1; i < argc; ++i) {
    const std::string_view key = argv[i];
    if (key == "--help" || key == "-h") {
      usage();
      std::exit(EXIT_SUCCESS);
    }
    if (i + 1 >= argc) throw std::invalid_argument{"missing value for " + std::string{key}};
    const std::string value = argv[++i];
    if (key == "--hours") {
      o.hours = std::stod(value);
    } else if (key == "--dt") {
      o.dt = std::stod(value);
    } else if (key == "--sample") {
      o.sample = std::stod(value);
    } else if (key == "--speed") {
      o.speed = std::stod(value);
    } else if (key == "--oven") {
      o.oven = std::stod(value);
    } else if (key == "--out") {
      o.out_dir = value;
    } else if (key == "--recipe") {
      o.recipe = value;
    } else if (key == "--belts") {
      o.belts.clear();
      std::istringstream list{value};
      for (std::string item; std::getline(list, item, ',');) o.belts.push_back(std::stod(item));
    } else {
      throw std::invalid_argument{"unknown option " + std::string{key}};
    }
  }
  if (!(o.dt > 0.0) || !(o.hours > 0.0) || !(o.sample > 0.0)) {
    throw std::invalid_argument{"--hours, --dt and --sample must be positive"};
  }
  return o;
}

const char* name(panel::StationKind kind) {
  switch (kind) {
    case panel::StationKind::Oven:
      return "oven";
    case panel::StationKind::Gap:
      return "gap";
    case panel::StationKind::Press:
      return "press";
    case panel::StationKind::Cooling:
      return "cooling";
  }
  return "";
}

panel::LineParams line_params(const Options& o) {
  panel::LineParams p = panel::LineParams::reference();
  if (o.recipe == "pur") {
    p.recipe = panel::Recipe::pur();
  } else if (o.recipe == "pir") {
    p.recipe = panel::Recipe::pir();
  } else if (o.recipe == "none") {
    p.recipe.reset();
  } else {
    throw std::invalid_argument{"--recipe must be pur, pir or none"};
  }
  return p;
}

int run(const Options& o) {
  panel::PanelLine line{line_params(o)};
  const panel::LineParams& p = line.params();
  const std::size_t zones = line.press_zone_count();
  if (o.belts.size() != zones)
    throw std::invalid_argument{"--belts needs one value per press zone"};
  line.set_line_speed(o.speed);

  std::filesystem::create_directories(o.out_dir);
  std::ofstream series{o.out_dir / "timeseries.csv"};
  std::ofstream profile{o.out_dir / "profile.csv"};
  if (!series || !profile) throw std::runtime_error{"cannot write to " + o.out_dir.string()};

  const double oven_exit = p.oven.length;
  const double press_exit = p.laydown_position() + p.press_length();

  series << "time_s,oven_K";
  for (std::size_t z = 0; z < zones; ++z) series << ",belt" << z << "_K";
  series << ",sheet_oven_exit_K,face_press_exit_K,core_press_exit_K,cure_min_press_exit,"
            "heaters_kW\n";

  const auto steps = static_cast<long long>(std::llround(o.hours * 3600.0 / o.dt));
  const auto sample_steps = std::max(1LL, std::llround(o.sample / o.dt));
  for (long long k = 1; k <= steps; ++k) {
    line.set_oven_heater(kThermostatGain * (o.oven - line.oven().temperature));
    for (std::size_t z = 0; z < zones; ++z) {
      line.set_press_heater(z, kThermostatGain * (o.belts[z] - line.press_zone(z).temperature));
    }
    line.step(o.dt);

    if (k % sample_steps == 0) {
      double heaters = line.oven().heater_power;
      series << line.time() << ',' << line.oven().temperature;
      for (std::size_t z = 0; z < zones; ++z) {
        series << ',' << line.press_zone(z).temperature;
        heaters += line.press_zone(z).heater_power;
      }
      const panel::ProductSample exit = line.sample(press_exit);
      series << ',' << line.sample(oven_exit).bottom << ',' << exit.bottom << ',' << exit.core
             << ',' << exit.cure_min << ',' << heaters / 1e3 << '\n';
    }
  }

  profile << "position_m,station,equipment_K,bottom_K,top_K,core_K,cure_core,cure_min\n";
  for (std::size_t i = 0; i < line.slice_count(); ++i) {
    const double x = line.slice_position(i);
    const panel::Station station = line.station_at(x);
    const panel::ProductSample s = line.slice(i);
    profile << x << ',' << name(station.kind) << ',';
    if (station.kind == panel::StationKind::Oven) profile << line.oven().temperature;
    if (station.kind == panel::StationKind::Press)
      profile << line.press_zone(station.press_zone).temperature;
    profile << ',' << s.bottom << ',' << s.top << ',';
    if (s.foamed) {
      profile << s.core << ',' << s.cure_core << ',' << s.cure_min;
    } else {
      profile << ",,";
    }
    profile << '\n';
  }

  const panel::EnergyLedger& e = line.ledger();
  const panel::ProductSample sheet = line.sample(oven_exit);
  const panel::ProductSample exit = line.sample(press_exit);
  std::printf("simulated %.1f h at %.1f m/min, %.0f m of panel produced\n", o.hours,
              line.line_speed() * 60.0, line.produced_length());
  std::printf("oven:   %6.1f K  heater %5.1f kW\n", line.oven().temperature,
              line.oven().heater_power / 1e3);
  for (std::size_t z = 0; z < zones; ++z) {
    std::printf("belt %zu: %6.1f K  heater %5.1f kW  to product %5.1f kW\n", z,
                line.press_zone(z).temperature, line.press_zone(z).heater_power / 1e3,
                line.press_zone(z).heat_to_product / 1e3);
  }
  std::printf("sheets at oven exit: bottom %.1f K, top %.1f K\n", sheet.bottom, sheet.top);
  std::printf("panel at press exit: faces %.1f / %.1f K, core %.1f K\n", exit.bottom, exit.top,
              exit.core);
  if (p.recipe) {
    std::printf("cure at press exit: mid-plane %.3f, least cured point %.3f\n", exit.cure_core,
                exit.cure_min);
    std::printf("reaction heat if fully reacted: %.1f kW at this speed\n",
                p.recipe->total_heat() * p.foam.density * p.core_thickness * p.width *
                    line.line_speed() / 1e3);
  }
  std::printf("heater energy: %.1f %% into product, %.1f %% lost, %.1f %% stored in equipment\n",
              100.0 * e.to_product / e.heaters, 100.0 * e.equipment_loss / e.heaters,
              100.0 * e.equipment_storage / e.heaters);
  std::printf("energy balance defect: %.2e of heater energy\n",
              e.equipment_imbalance() / e.heaters);
  return EXIT_SUCCESS;
}

}  // namespace

int main(int argc, char** argv) {
  try {
    return run(parse(argc, argv));
  } catch (const std::exception& error) {
    std::cerr << "plant_headless: " << error.what() << '\n';
    usage();
    return EXIT_FAILURE;
  }
}

// The plant as a service: the line model stepped at a fixed rate, with its
// commands and measurements on Modbus TCP (see docs/register-map.md).
//
// Two threads. The main thread runs the simulation loop and is the only one
// that touches the model. The network thread serves the Modbus clients. They
// meet in the Exchange and nowhere else.

#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

#include "panel/exchange.hpp"
#include "panel/line.hpp"
#include "panel/modbus_server.hpp"
#include "panel/registers.hpp"
#include "panel/runner.hpp"

namespace {

std::atomic<bool> g_stop{false};

void request_stop(int) { g_stop.store(true); }

struct Options {
  std::uint16_t port = 1502;  // 502 is the Modbus port but needs root
  double step = 0.1;
  std::string recipe = "pur";
  bool lockstep = false;
  double time_scale = 1.0;
};

void usage() {
  std::cout << "plant_server [--port N] [--step S] [--recipe pur|pir|none]\n"
               "             [--lockstep] [--time-scale FACTOR]\n"
               "plant_server --print-register-map | --print-register-map-go\n";
}

Options parse(int argc, char** argv) {
  Options o;
  for (int i = 1; i < argc; ++i) {
    const std::string_view key = argv[i];
    if (key == "--help" || key == "-h") {
      usage();
      std::exit(EXIT_SUCCESS);
    }
    if (key == "--print-register-map") {
      panel::reg::print_markdown(std::cout);
      std::exit(EXIT_SUCCESS);
    }
    if (key == "--print-register-map-go") {
      panel::reg::print_go(std::cout);
      std::exit(EXIT_SUCCESS);
    }
    if (key == "--lockstep") {
      o.lockstep = true;
      continue;
    }
    if (i + 1 >= argc) throw std::invalid_argument{"missing value for " + std::string{key}};
    const std::string value = argv[++i];
    if (key == "--port") {
      const int port = std::stoi(value);
      if (port < 0 || port > 65535) throw std::invalid_argument{"--port must be 0 to 65535"};
      o.port = static_cast<std::uint16_t>(port);
    } else if (key == "--step") {
      o.step = std::stod(value);
    } else if (key == "--recipe") {
      o.recipe = value;
    } else if (key == "--time-scale") {
      o.time_scale = std::stod(value);
    } else {
      throw std::invalid_argument{"unknown option " + std::string{key}};
    }
  }
  if (!(o.step > 0.0)) throw std::invalid_argument{"--step must be positive"};
  if (o.time_scale < 0.0) throw std::invalid_argument{"--time-scale must not be negative"};
  // The register holds whole percent and 0 means unthrottled: a tiny factor
  // must not round down to "as fast as possible".
  if (o.time_scale > 0.0 && panel::reg::encode(o.time_scale, panel::reg::kTimeScaleScale) == 0) {
    throw std::invalid_argument{"--time-scale must be 0 (unthrottled) or at least 0.005"};
  }
  return o;
}

panel::LineParams line_params(const Options& o) {
  panel::LineParams p = panel::LineParams::reference();
  if (o.recipe == "pur") {
    p.recipe_id = panel::reg::kFoamPur;
  } else if (o.recipe == "pir") {
    p.recipe_id = panel::reg::kFoamPir;
  } else if (o.recipe == "none") {
    p.recipe_id = panel::reg::kFoamNone;
  } else {
    throw std::invalid_argument{"--recipe must be pur, pir or none"};
  }
  // The foam the line starts with. A client can change it while the line
  // runs, through the `foam` register, unless the plant has no chemistry.
  p.recipe = panel::foam_recipe(p.recipe_id);
  return p;
}

int serve(const Options& o) {
  using namespace panel;

  PanelLine line{line_params(o)};
  Exchange exchange{line.recipe_id()};
  // Start-up settings are ordinary register writes, so a client can read and
  // change them like any other.
  const std::uint16_t settings[] = {
      o.lockstep ? reg::kModeLockstep : reg::kModeFreeRunning,
      0,  // step grant
      reg::encode(o.time_scale, reg::kTimeScaleScale),
  };
  if (exchange.write_holding(reg::holding::kRunMode, settings) != Exchange::WriteResult::Ok) {
    throw std::logic_error{"start-up settings refused"};
  }

  SteadyClock clock;
  Runner runner{line, exchange, clock, o.step};
  ModbusServer server{exchange, o.port};

  std::signal(SIGINT, request_stop);
  std::signal(SIGTERM, request_stop);
  std::signal(SIGPIPE, SIG_IGN);

  std::printf("plant_server: Modbus TCP on port %u, register map version %u\n",
              static_cast<unsigned>(server.port()), static_cast<unsigned>(reg::kMapVersion));
  std::printf("plant_server: step %.3f s, %s, recipe %s\n", o.step,
              o.lockstep ? "lockstep" : "free running", o.recipe.c_str());
  std::fflush(stdout);

  std::thread network{[&] { server.run(g_stop); }};
  runner.run(g_stop);
  network.join();

  const RunnerStats& stats = runner.stats();
  std::printf("plant_server: stopped after %llu steps, %.1f s simulated, %u late, worst %.2f ms\n",
              static_cast<unsigned long long>(stats.steps), line.time(),
              static_cast<unsigned>(stats.overruns), stats.worst_lateness * 1e3);
  return EXIT_SUCCESS;
}

}  // namespace

int main(int argc, char** argv) {
  try {
    return serve(parse(argc, argv));
  } catch (const std::exception& error) {
    std::cerr << "plant_server: " << error.what() << '\n';
    return EXIT_FAILURE;
  }
}

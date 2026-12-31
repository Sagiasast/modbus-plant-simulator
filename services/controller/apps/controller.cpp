// The line controller as a service: a Modbus TCP client of the plant (see
// docs/register-map.md). It reads the equipment temperatures, runs one PI
// loop per heater and writes the commands back, once per control period.
//
// It has no clock of its own. The plant's step count says when a cycle is
// due, so the controller follows the plant at any time scale, and in
// lockstep it grants the plant its steps: see control/session.hpp.

#include <array>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

#include "control/line_controller.hpp"
#include "control/modbus_client.hpp"
#include "control/session.hpp"

namespace {

std::atomic<bool> g_stop{false};

void request_stop(int) { g_stop.store(true); }

struct Options {
  std::string host = "127.0.0.1";
  std::uint16_t port = 1502;
  control::Setpoints setpoints;
  control::SessionConfig session;
  double period = 1.0;     // s of simulated time
  double plant_step = 0.1;  // s
  double log_every = 60.0;  // s of simulated time, 0: no log
};

void usage() {
  std::cout << "controller [--host NAME] [--port N]\n"
               "           [--speed M_PER_S] [--oven K] [--belts K,K,K]\n"
               "           (given: written to the plant at start; not given: the\n"
               "            setpoints the plant holds are used, if it has any)\n"
               "           [--period S] [--plant-step S] [--comm-timeout S]\n"
               "           [--until S] [--log-every S]\n";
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
    if (key == "--host") {
      o.host = value;
    } else if (key == "--port") {
      const int port = std::stoi(value);
      if (port < 1 || port > 65535) throw std::invalid_argument{"--port must be 1 to 65535"};
      o.port = static_cast<std::uint16_t>(port);
    } else if (key == "--speed") {
      o.setpoints.line_speed = std::stod(value);
      o.session.publish_setpoints = true;
    } else if (key == "--oven") {
      o.setpoints.oven = std::stod(value);
      o.session.publish_setpoints = true;
    } else if (key == "--belts") {
      o.session.publish_setpoints = true;
      std::stringstream list{value};
      std::string item;
      std::size_t zone = 0;
      while (std::getline(list, item, ',')) {
        if (zone == control::kPressZones) throw std::invalid_argument{"--belts takes three values"};
        o.setpoints.belt[zone++] = std::stod(item);
      }
      if (zone != control::kPressZones) throw std::invalid_argument{"--belts takes three values"};
    } else if (key == "--period") {
      o.period = std::stod(value);
    } else if (key == "--plant-step") {
      o.plant_step = std::stod(value);
    } else if (key == "--comm-timeout") {
      o.session.comm_timeout = std::stod(value);
    } else if (key == "--until") {
      o.session.until = std::stod(value);
    } else if (key == "--log-every") {
      o.log_every = std::stod(value);
    } else {
      throw std::invalid_argument{"unknown option " + std::string{key}};
    }
  }
  if (!(o.period > 0.0) || !(o.plant_step > 0.0)) {
    throw std::invalid_argument{"--period and --plant-step must be positive"};
  }
  const double steps = o.period / o.plant_step;
  if (steps < 1.0 || steps > 60000.0) {
    throw std::invalid_argument{"--period must be 1 to 60000 plant steps"};
  }
  o.session.period_steps = static_cast<std::uint32_t>(steps + 0.5);
  if (o.session.comm_timeout > 0.0 && o.session.comm_timeout < 2.0 * o.period) {
    throw std::invalid_argument{"--comm-timeout must be 0 or at least two control periods"};
  }
  if (o.log_every < 0.0) throw std::invalid_argument{"--log-every must not be negative"};
  if (!o.setpoints.valid()) {
    throw std::invalid_argument{
        "--speed must not be negative, --oven and --belts must be 273.15 to 473.15 K"};
  }
  return o;
}

void log(const control::Session& session) {
  const control::Measurements& m = session.measurements();
  const control::Commands& c = session.commands();
  std::printf("controller: t %7.0f s  oven %6.2f K %3.0f %%  belts %6.2f %6.2f %6.2f K "
              "%3.0f %3.0f %3.0f %%  cure %.3f%s\n",
              m.sim_time, m.oven, 100.0 * c.oven_heater, m.belt[0], m.belt[1], m.belt[2],
              100.0 * c.press_heater[0], 100.0 * c.press_heater[1], 100.0 * c.press_heater[2],
              m.cure_min_press_exit, m.comm_timeout ? "  PLANT TIMEOUT" : "");
  std::fflush(stdout);
}

int serve(const Options& o) {
  using namespace control;
  using namespace std::chrono_literals;

  LineController controller{o.setpoints};
  std::optional<modbus::TcpLink> link;

  // The Session outlives a lost connection, so the integrators keep their
  // state. It reaches the plant through whatever link is current.
  struct Current final : PlantLink {
    std::optional<modbus::TcpLink>& link;
    explicit Current(std::optional<modbus::TcpLink>& l) : link{l} {}
    void read_inputs(InputImage& out) override { link->read_inputs(out); }
    void write_holding(std::uint16_t address, std::span<const std::uint16_t> values) override {
      link->write_holding(address, values);
    }
    void read_holding(std::uint16_t address, std::span<std::uint16_t> out) override {
      link->read_holding(address, out);
    }
  } current{link};
  Session session{current, controller, o.session};

  std::signal(SIGINT, request_stop);
  std::signal(SIGTERM, request_stop);
  std::signal(SIGPIPE, SIG_IGN);

  std::printf("controller: plant at %s:%u, period %.1f s (%u steps)\n", o.host.c_str(),
              static_cast<unsigned>(o.port), o.period, static_cast<unsigned>(o.session.period_steps));
  // The setpoints live in the plant's registers and can change while the
  // controller runs. Say so whenever they are not what was last reported.
  Setpoints reported{.line_speed = -1.0};
  const auto report_setpoints = [&] {
    const Setpoints& s = controller.setpoints();
    if (s == reported) return;
    std::printf("controller: setpoints: line %.3f m/s, oven %.2f K, belts %.2f %.2f %.2f K\n",
                s.line_speed, s.oven, s.belt[0], s.belt[1], s.belt[2]);
    std::fflush(stdout);
    reported = s;
  };
  std::fflush(stdout);

  bool finished = false;
  bool complained = false;
  bool announce = false;  // say "connected" once the plant has really answered
  double next_log = 0.0;
  while (!g_stop.load() && !finished) {
    try {
      if (!link) {
        link.emplace(o.host, o.port);
        session.restart();
        announce = true;
      }
      const Session::Poll result = session.poll();
      if (announce) {
        // Only now: a proxy in between accepts a connection even when the
        // plant behind it cannot be reached.
        std::printf("controller: connected\n");
        std::fflush(stdout);
        announce = false;
        complained = false;
      }
      report_setpoints();
      switch (result) {
        case Session::Poll::Finished:
          finished = true;
          break;
        case Session::Poll::Cycled:
          if (o.log_every > 0.0 && session.measurements().sim_time >= next_log) {
            log(session);
            next_log = session.measurements().sim_time + o.log_every;
          }
          [[fallthrough]];
        case Session::Poll::Waiting:
          // In lockstep the plant runs the granted steps in about a
          // millisecond, so look again almost at once. Free running, a
          // period is many of these waits.
          std::this_thread::sleep_for(session.measurements().lockstep ? 50us : 20ms);
          break;
      }
    } catch (const LinkError& error) {
      // The plant is gone or restarting. Its own timeout looks after the
      // heaters; keep trying to get back.
      if (!complained) {
        std::printf("controller: %s, retrying\n", error.what());
        std::fflush(stdout);
        complained = true;
      }
      link.reset();
      for (int i = 0; i < 10 && !g_stop.load(); ++i) std::this_thread::sleep_for(100ms);
    }
  }

  if (finished) {
    // A scenario asked for this stop: leave the plant exactly as it stands.
    log(session);
    std::printf("controller: reached %.0f s after %llu cycles\n", o.session.until,
                static_cast<unsigned long long>(session.cycles()));
    return EXIT_SUCCESS;
  }
  if (link) {
    try {
      session.shut_down();
      std::printf("controller: stopped after %llu cycles, heaters off\n",
                  static_cast<unsigned long long>(session.cycles()));
    } catch (const LinkError& error) {
      std::printf("controller: stopped, could not switch the heaters off: %s\n", error.what());
    }
  } else {
    std::printf("controller: stopped without a connection to the plant\n");
  }
  return EXIT_SUCCESS;
}

}  // namespace

int main(int argc, char** argv) {
  try {
    return serve(parse(argc, argv));
  } catch (const std::exception& error) {
    std::cerr << "controller: " << error.what() << '\n';
    return EXIT_FAILURE;
  }
}

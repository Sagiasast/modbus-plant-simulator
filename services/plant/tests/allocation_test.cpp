// The simulation step must not allocate: heap calls have unbounded latency
// and have no place inside a fixed-rate loop. This binary counts every call
// to global operator new and checks that stepping the plant makes none.

#include <gtest/gtest.h>

#include <atomic>
#include <cstdlib>
#include <new>

#include "panel/line.hpp"
#include "panel/modbus.hpp"
#include "panel/runner.hpp"

namespace {
std::atomic<std::size_t> g_allocations{0};
}

void* operator new(std::size_t size) {
  g_allocations.fetch_add(1, std::memory_order_relaxed);
  if (void* p = std::malloc(size == 0 ? 1 : size)) return p;
  throw std::bad_alloc{};
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }

namespace {

// Guards the test below against a counter that silently counts nothing.
TEST(RealTime, CounterSeesTheAllocationsOfConstruction) {
  const std::size_t before = g_allocations.load();
  const panel::PanelLine line{panel::LineParams::reference()};
  EXPECT_GT(g_allocations.load() - before, 0u);
  EXPECT_GT(line.slice_count(), 0u);
}

TEST(RealTime, SteppingThePlantDoesNotAllocate) {
  panel::PanelLine line{panel::LineParams::reference()};
  const double press_exit = line.params().laydown_position() + line.params().press_length();

  double checksum = 0.0;
  const std::size_t before = g_allocations.load();
  for (int k = 1; k <= 20000; ++k) {  // far enough for slices to enter, foam and leave
    line.set_line_speed(0.2);
    line.set_oven_heater(0.5);
    line.set_press_heater(static_cast<std::size_t>(k) % line.press_zone_count(), 0.7);
    line.step(0.1);
    checksum += line.sample(press_exit).core;
  }
  const std::size_t after = g_allocations.load();

  EXPECT_EQ(after - before, 0u);
  EXPECT_GT(checksum, 0.0);
  EXPECT_GT(line.produced_length(), 300.0);
}

// The loop around the model and the protocol handler must not allocate either.
class StillClock final : public panel::Clock {
 public:
  [[nodiscard]] time_point now() override { return current_; }
  void sleep_until(time_point deadline) override { current_ = deadline; }

 private:
  time_point current_{};
};

TEST(RealTime, RunnerAndProtocolDoNotAllocate) {
  panel::PanelLine line{panel::LineParams::reference()};
  panel::Exchange exchange;
  StillClock clock;
  panel::Runner runner{line, exchange, clock, 0.1};

  // Read all inputs; write speed and four heaters.
  const std::uint8_t read[] = {0, 1, 0, 0, 0, 6, 1, 0x04, 0, 0, 0, panel::reg::input::kCount};
  const std::uint8_t write[] = {0,  2, 0,   0,    0,    17,   1,    0x10, 0,    0,    0,   5,
                                10, 0, 200, 0x13, 0x88, 0x13, 0x88, 0x13, 0x88, 0x13, 0x88};
  std::uint8_t response[panel::modbus::kMaxFrameSize];
  std::size_t answered = 0;

  const std::size_t before = g_allocations.load();
  for (int k = 0; k < 5000; ++k) {
    answered += panel::modbus::respond(write, response, exchange);
    runner.iterate();
    answered += panel::modbus::respond(read, response, exchange);
  }
  const std::size_t after = g_allocations.load();

  EXPECT_EQ(after - before, 0u);
  EXPECT_EQ(runner.stats().steps, 5000u);
  EXPECT_GT(answered, 0u);
  EXPECT_GT(line.produced_length(), 50.0);
}

}  // namespace

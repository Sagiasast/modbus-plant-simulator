#include "panel/registers.hpp"

#include <gtest/gtest.h>

#include <cmath>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>

namespace {

namespace reg = panel::reg;

TEST(Registers, EncodeScalesRoundsAndSaturates) {
  EXPECT_EQ(reg::encode(333.15, reg::kTemperatureScale), 33315);
  EXPECT_EQ(reg::encode(0.1, reg::kSpeedScale), 100);
  EXPECT_EQ(reg::encode(0.12344, reg::kFractionScale), 1234);  // rounds down
  EXPECT_EQ(reg::encode(0.12346, reg::kFractionScale), 1235);  // rounds up
  EXPECT_EQ(reg::encode(-5.0, reg::kTemperatureScale), 0);
  EXPECT_EQ(reg::encode(1.0e9, reg::kTemperatureScale), 65535);
  EXPECT_EQ(reg::encode(std::numeric_limits<double>::quiet_NaN(), 1.0), 0);
  EXPECT_EQ(reg::encode(std::numeric_limits<double>::infinity(), 1.0), 65535);
}

TEST(Registers, DecodeInvertsEncodeWithinHalfAStep) {
  for (const double kelvin : {293.15, 333.15, 424.127, 454.6}) {
    const double back =
        reg::decode(reg::encode(kelvin, reg::kTemperatureScale), reg::kTemperatureScale);
    EXPECT_NEAR(back, kelvin, 0.005 + 1e-9);
  }
  // The hottest foam of the PIR recipe still fits with room to spare.
  EXPECT_LT(reg::encode(460.0, reg::kTemperatureScale), 65535);
}

TEST(Registers, ThirtyTwoBitValuesPutTheHighWordFirst) {
  std::uint16_t high = 0, low = 0;
  reg::encode32(0x12345678, 1.0, high, low);
  EXPECT_EQ(high, 0x1234);
  EXPECT_EQ(low, 0x5678);
  EXPECT_EQ(reg::decode32(high, low), 0x12345678U);

  reg::encode32(5400.0, reg::kSimTimeScale, high, low);  // 1.5 h in ms: needs both words
  EXPECT_EQ(reg::decode32(high, low), 5400000U);
  EXPECT_GT(high, 0);

  reg::encode32(1.0e20, 1.0, high, low);
  EXPECT_EQ(reg::decode32(high, low), 4294967295U);
  reg::encode32(-1.0, 1.0, high, low);
  EXPECT_EQ(reg::decode32(high, low), 0U);
}

template <typename Map>
void expect_gapless(const Map& map, std::uint16_t count) {
  std::uint16_t next = 0;
  for (const reg::RegisterInfo& r : map) {
    EXPECT_EQ(r.address, next) << "at " << r.name;  // no gap, no overlap, in order
    EXPECT_GT(r.width, 0);
    EXPECT_FALSE(r.name.empty());
    EXPECT_FALSE(r.description.empty());
    next = static_cast<std::uint16_t>(next + r.width);
  }
  EXPECT_EQ(next, count);  // every register is documented
}

TEST(Registers, DocumentedMapCoversEveryRegisterExactlyOnce) {
  expect_gapless(reg::holding_map(), reg::holding::kCount);
  expect_gapless(reg::input_map(), reg::input::kCount);
}

#ifdef PANEL_REGISTER_MAP_DOC
TEST(Registers, MarkdownDocumentIsUpToDate) {
  std::ifstream file{PANEL_REGISTER_MAP_DOC};
  if (!file) GTEST_SKIP() << "docs/register-map.md is not part of this build context";
  std::ostringstream on_disk, generated;
  on_disk << file.rdbuf();
  reg::print_markdown(generated);
  EXPECT_EQ(on_disk.str(), generated.str())
      << "regenerate it with: plant_server --print-register-map > docs/register-map.md";
}
#endif

#ifdef PANEL_REGISTER_MAP_GO
// The Go gateway is built from a generated copy of the map. It must not drift.
TEST(Registers, GoSourceIsUpToDate) {
  std::ifstream file{PANEL_REGISTER_MAP_GO};
  if (!file) GTEST_SKIP() << "the gateway is not part of this build context";
  std::ostringstream on_disk, generated;
  on_disk << file.rdbuf();
  reg::print_go(generated);
  EXPECT_EQ(on_disk.str(), generated.str())
      << "regenerate it with: plant_server --print-register-map-go > "
         "services/gateway/internal/registers/registers_gen.go";
}
#endif

}  // namespace

#include "panel/modbus.hpp"

#include <gtest/gtest.h>

#include <array>
#include <initializer_list>
#include <vector>

#include "panel/exchange.hpp"
#include "panel/registers.hpp"

namespace {

using panel::Exchange;
namespace modbus = panel::modbus;
namespace reg = panel::reg;

using Bytes = std::vector<std::uint8_t>;

// A request frame: header with the given transaction and unit id, then the PDU.
Bytes frame(std::uint16_t transaction, std::uint8_t unit, std::initializer_list<std::uint8_t> pdu) {
  const auto length = static_cast<std::uint16_t>(pdu.size() + 1);
  Bytes out{static_cast<std::uint8_t>(transaction >> 8),
            static_cast<std::uint8_t>(transaction & 0xFF),
            0,
            0,
            static_cast<std::uint8_t>(length >> 8),
            static_cast<std::uint8_t>(length & 0xFF),
            unit};
  out.insert(out.end(), pdu);
  return out;
}

Bytes ask(Exchange& exchange, const Bytes& request) {
  std::array<std::uint8_t, modbus::kMaxFrameSize> buffer{};
  const std::size_t size = modbus::respond(request, buffer, exchange);
  return {buffer.begin(), buffer.begin() + static_cast<std::ptrdiff_t>(size)};
}

std::uint16_t holding(const Exchange& exchange, std::uint16_t address) {
  std::uint16_t value = 0;
  EXPECT_TRUE(exchange.read_holding(address, {&value, 1}));
  return value;
}

TEST(Modbus, FrameSizeComesFromTheLengthField) {
  const Bytes request = frame(1, 1, {0x04, 0x00, 0x00, 0x00, 0x01});
  EXPECT_EQ(modbus::frame_size(request), request.size());
  EXPECT_EQ(modbus::frame_size({request.data(), 7}), request.size());  // the header is enough
  EXPECT_FALSE(modbus::frame_size({request.data(), 6}).has_value());   // not yet
}

TEST(Modbus, FrameSizeRejectsWhatCannotBeModbus) {
  Bytes other_protocol = frame(1, 1, {0x04, 0x00, 0x00, 0x00, 0x01});
  other_protocol[3] = 1;
  EXPECT_FALSE(modbus::frame_size(other_protocol).has_value());

  Bytes no_function = frame(1, 1, {});
  EXPECT_FALSE(modbus::frame_size(no_function).has_value());  // length 1: only a unit id

  Bytes too_long = frame(1, 1, {0x04});
  too_long[4] = 0x01;  // length 256: more than a frame may hold
  too_long[5] = 0x00;
  EXPECT_FALSE(modbus::frame_size(too_long).has_value());
}

TEST(Modbus, ReadsInputRegistersAndEchoesTheHeader) {
  Exchange exchange;
  Exchange::InputImage image{};
  image[reg::input::kMapVersion] = reg::kMapVersion;
  image[reg::input::kOvenTemperature] = 0x8223;  // 333.15 K
  image[reg::input::kOvenTemperature + 1] = 0x8024;
  exchange.publish(image);

  const Bytes response = ask(exchange, frame(0xBEEF, 0x11, {0x04, 0x00, 0x07, 0x00, 0x02}));
  const Bytes expected{0xBE, 0xEF, 0x00, 0x00, 0x00, 0x07, 0x11,  // same ids, 7 bytes follow
                       0x04, 0x04, 0x82, 0x23, 0x80, 0x24};       // 4 data bytes, big-endian
  EXPECT_EQ(response, expected);
}

TEST(Modbus, WritesASingleRegisterAndEchoesIt) {
  Exchange exchange;
  const Bytes request = frame(7, 1, {0x06, 0x00, 0x00, 0x00, 0x64});  // line speed 100 mm/s
  EXPECT_EQ(ask(exchange, request), request);
  EXPECT_EQ(holding(exchange, reg::holding::kLineSpeed), 100);
}

TEST(Modbus, WritesSeveralRegistersAtOnce) {
  Exchange exchange;
  // Oven and three press heaters: 50 %, 100 %, 25 %, 0 %.
  const Bytes response = ask(exchange, frame(8, 1,
                                             {0x10, 0x00, 0x01, 0x00, 0x04, 0x08, 0x13, 0x88, 0x27,
                                              0x10, 0x09, 0xC4, 0x00, 0x00}));
  const Bytes expected{0x00, 0x08, 0x00, 0x00, 0x00, 0x06, 0x01, 0x10, 0x00, 0x01, 0x00, 0x04};
  EXPECT_EQ(response, expected);
  EXPECT_EQ(holding(exchange, reg::holding::kOvenHeater), 5000);
  EXPECT_EQ(holding(exchange, reg::holding::kPressHeater), 10000);
  EXPECT_EQ(holding(exchange, reg::holding::kPressHeater + 1), 2500);
  EXPECT_EQ(holding(exchange, reg::holding::kPressHeater + 2), 0);

  // And they read back with function 03.
  const Bytes read = ask(exchange, frame(9, 1, {0x03, 0x00, 0x01, 0x00, 0x02}));
  const Bytes read_expected{0x00, 0x09, 0x00, 0x00, 0x00, 0x07, 0x01,
                            0x03, 0x04, 0x13, 0x88, 0x27, 0x10};
  EXPECT_EQ(read, read_expected);
}

// An exception response: function code with the top bit set, then the reason.
void expect_exception(const Bytes& response, std::uint8_t function, modbus::Exception why) {
  ASSERT_EQ(response.size(), 9U);
  EXPECT_EQ(response[5], 3);  // unit id + two bytes
  EXPECT_EQ(response[7], function | 0x80);
  EXPECT_EQ(response[8], static_cast<std::uint8_t>(why));
}

TEST(Modbus, RefusesUnknownFunctions) {
  Exchange exchange;
  expect_exception(ask(exchange, frame(1, 1, {0x01, 0x00, 0x00, 0x00, 0x01})), 0x01,
                   modbus::Exception::IllegalFunction);  // read coils: the plant has none
  expect_exception(ask(exchange, frame(1, 1, {0x2B})), 0x2B, modbus::Exception::IllegalFunction);
}

TEST(Modbus, RefusesAddressesOutsideTheMap) {
  Exchange exchange;
  const auto last = static_cast<std::uint8_t>(reg::input::kCount - 1);
  // The last register alone is fine, one more is not.
  EXPECT_EQ(ask(exchange, frame(1, 1, {0x04, 0x00, last, 0x00, 0x01})).size(), 11U);
  expect_exception(ask(exchange, frame(1, 1, {0x04, 0x00, last, 0x00, 0x02})), 0x04,
                   modbus::Exception::IllegalDataAddress);
  const auto past = static_cast<std::uint8_t>(reg::holding::kCount);
  EXPECT_EQ(ask(exchange, frame(1, 1, {0x03, 0x00, static_cast<std::uint8_t>(past - 1), 0x00, 0x01}))
                .size(),
            11U);
  expect_exception(ask(exchange, frame(1, 1, {0x03, 0x00, past, 0x00, 0x01})), 0x03,
                   modbus::Exception::IllegalDataAddress);
  expect_exception(ask(exchange, frame(1, 1, {0x06, 0xFF, 0xFF, 0x00, 0x01})), 0x06,
                   modbus::Exception::IllegalDataAddress);
}

TEST(Modbus, RefusesMalformedRequests) {
  Exchange exchange;
  // Zero registers, more than 125 registers, a truncated request.
  expect_exception(ask(exchange, frame(1, 1, {0x04, 0x00, 0x00, 0x00, 0x00})), 0x04,
                   modbus::Exception::IllegalDataValue);
  expect_exception(ask(exchange, frame(1, 1, {0x04, 0x00, 0x00, 0x00, 0x7E})), 0x04,
                   modbus::Exception::IllegalDataValue);
  expect_exception(ask(exchange, frame(1, 1, {0x03, 0x00, 0x00})), 0x03,
                   modbus::Exception::IllegalDataValue);
  // Write multiple: byte count that does not match the register count, and
  // fewer data bytes than announced.
  expect_exception(ask(exchange, frame(1, 1, {0x10, 0x00, 0x01, 0x00, 0x02, 0x02, 0x00, 0x01})),
                   0x10, modbus::Exception::IllegalDataValue);
  expect_exception(ask(exchange, frame(1, 1, {0x10, 0x00, 0x01, 0x00, 0x02, 0x04, 0x00, 0x01})),
                   0x10, modbus::Exception::IllegalDataValue);
}

TEST(Modbus, RefusedWriteChangesNothing) {
  Exchange exchange;
  // Heaters 50 % and 200 %: the second value is out of range, so neither is taken.
  expect_exception(
      ask(exchange, frame(1, 1, {0x10, 0x00, 0x01, 0x00, 0x02, 0x04, 0x13, 0x88, 0x4E, 0x20})),
      0x10, modbus::Exception::IllegalDataValue);
  EXPECT_EQ(holding(exchange, reg::holding::kOvenHeater), 0);
  expect_exception(ask(exchange, frame(1, 1, {0x06, 0x00, 0x05, 0x00, 0x02})), 0x06,
                   modbus::Exception::IllegalDataValue);  // run mode 2 does not exist
}

TEST(Exchange, StartsInRealTimeWithEverythingOff) {
  Exchange exchange;
  const Exchange::Fetched fetched = exchange.fetch();
  EXPECT_EQ(fetched.holding[reg::holding::kTimeScale], 100);
  EXPECT_EQ(fetched.holding[reg::holding::kRunMode], reg::kModeFreeRunning);
  EXPECT_EQ(fetched.holding[reg::holding::kOvenHeater], 0);
  EXPECT_EQ(fetched.granted, 0U);
  EXPECT_EQ(fetched.commands, 0U);
}

TEST(Exchange, StepGrantsAddUpAndAreHandedOutOnce) {
  Exchange exchange;
  ask(exchange, frame(1, 1, {0x06, 0x00, 0x06, 0x00, 0x03}));
  ask(exchange, frame(2, 1, {0x06, 0x00, 0x06, 0x00, 0x04}));
  EXPECT_EQ(holding(exchange, reg::holding::kStepGrant), 0);  // an event, not a level
  EXPECT_EQ(exchange.fetch().granted, 7U);
  EXPECT_EQ(exchange.fetch().granted, 0U);
}

// The communication timeout is fed by command writes alone. A client that
// only reads, grants steps or changes settings must not look like a live
// controller.
TEST(Exchange, OnlyAcceptedCommandWritesCountAsCommands) {
  Exchange exchange;
  ask(exchange, frame(1, 1, {0x04, 0x00, 0x00, 0x00, 0x01}));  // read input
  ask(exchange, frame(2, 1, {0x03, 0x00, 0x00, 0x00, 0x05}));  // read the commands back
  ask(exchange, frame(3, 1, {0x06, 0x00, 0x06, 0x00, 0x0A}));  // step grant
  ask(exchange, frame(4, 1, {0x06, 0x00, 0x08, 0x00, 0x32}));  // comm_timeout
  ask(exchange, frame(5, 1, {0x06, 0x00, 0x01, 0x4E, 0x20}));  // heater 20000: refused
  ask(exchange, frame(6, 1, {0x55}));                          // refused
  Exchange::Fetched fetched = exchange.fetch();
  EXPECT_EQ(fetched.commands, 0U);
  EXPECT_EQ(fetched.writes, 2U);

  ask(exchange, frame(7, 1, {0x06, 0x00, 0x00, 0x00, 0x64}));  // line speed
  // Press heater 2 and run mode in one write: it touches a command.
  ask(exchange, frame(8, 1, {0x10, 0x00, 0x04, 0x00, 0x02, 0x04, 0x13, 0x88, 0x00, 0x00}));
  fetched = exchange.fetch();
  EXPECT_EQ(fetched.commands, 2U);
  EXPECT_EQ(fetched.writes, 4U);

  // New setpoints come from whoever operates the line, not from the
  // controller. They must not keep the timeout quiet either.
  ask(exchange, frame(9, 1, {0x10, 0x00, 0x09, 0x00, 0x05, 0x0A, 0x00, 0x64, 0x82, 0x23, 0x80,
                             0x2F, 0x82, 0x23, 0x82, 0x23}));
  fetched = exchange.fetch();
  EXPECT_EQ(fetched.commands, 2U);
  EXPECT_EQ(fetched.writes, 5U);
  EXPECT_EQ(fetched.holding[reg::holding::kSetpointLineSpeed], 100);
  EXPECT_EQ(fetched.holding[reg::holding::kSetpointOven], 33315);
  EXPECT_EQ(fetched.holding[reg::holding::kSetpointBelt], 32815);
  EXPECT_EQ(fetched.holding[reg::holding::kSetpointBelt + 2], 33315);
}

TEST(Exchange, TheFoamIsOneOfTheFormulationsThePlantHas) {
  Exchange exchange{reg::kFoamPur};
  EXPECT_EQ(exchange.fetch().holding[reg::holding::kFoam], reg::kFoamPur);

  ask(exchange, frame(1, 1, {0x06, 0x00, 0x0E, 0x00, 0x02}));  // PIR
  Exchange::Fetched fetched = exchange.fetch();
  EXPECT_EQ(fetched.holding[reg::holding::kFoam], reg::kFoamPir);
  // The operator chose it, not the controller: no sign of life.
  EXPECT_EQ(fetched.commands, 0U);

  // No foam at all and a foam that does not exist are refused.
  expect_exception(ask(exchange, frame(2, 1, {0x06, 0x00, 0x0E, 0x00, 0x00})), 0x06,
                   modbus::Exception::IllegalDataValue);
  expect_exception(ask(exchange, frame(3, 1, {0x06, 0x00, 0x0E, 0x00, 0x03})), 0x06,
                   modbus::Exception::IllegalDataValue);
  // So is the whole recipe in one write if its foam is wrong: nothing changes.
  expect_exception(ask(exchange, frame(4, 1, {0x10, 0x00, 0x09, 0x00, 0x06, 0x0C, 0x00, 0x64, 0x82,
                                              0x23, 0x80, 0x2F, 0x82, 0x23, 0x82, 0x23, 0x00, 0x07})),
                   0x10, modbus::Exception::IllegalDataValue);
  fetched = exchange.fetch();
  EXPECT_EQ(fetched.holding[reg::holding::kFoam], reg::kFoamPir);
  EXPECT_EQ(fetched.holding[reg::holding::kSetpointOven], 0);

  // Setpoints and foam together are the recipe of the line.
  ask(exchange, frame(5, 1, {0x10, 0x00, 0x09, 0x00, 0x06, 0x0C, 0x00, 0x64, 0x82, 0x23, 0x80, 0x2F,
                             0x82, 0x23, 0x82, 0x23, 0x00, 0x01}));
  fetched = exchange.fetch();
  EXPECT_EQ(fetched.holding[reg::holding::kFoam], reg::kFoamPur);
  EXPECT_EQ(fetched.holding[reg::holding::kSetpointOven], 33315);
}

TEST(Exchange, ThePanelIsWhatTheSawCanCut) {
  Exchange exchange;
  Exchange::Fetched fetched = exchange.fetch();
  EXPECT_EQ(fetched.holding[reg::holding::kPanelLength], 300);    // 3 m
  EXPECT_EQ(fetched.holding[reg::holding::kCureRequired], 9000);  // 90 %

  ask(exchange, frame(1, 1, {0x10, 0x00, 0x0F, 0x00, 0x02, 0x04, 0x02, 0x58, 0x25, 0x1C}));
  fetched = exchange.fetch();
  EXPECT_EQ(fetched.holding[reg::holding::kPanelLength], 600);
  EXPECT_EQ(fetched.holding[reg::holding::kCureRequired], 9500);
  EXPECT_EQ(fetched.commands, 0U);  // the operator's choice: no sign of life

  // Shorter than 2 m, longer than 12 m, more than all of it cured.
  expect_exception(ask(exchange, frame(2, 1, {0x06, 0x00, 0x0F, 0x00, 0xC7})), 0x06,
                   modbus::Exception::IllegalDataValue);
  expect_exception(ask(exchange, frame(3, 1, {0x06, 0x00, 0x0F, 0x04, 0xB1})), 0x06,
                   modbus::Exception::IllegalDataValue);
  expect_exception(ask(exchange, frame(4, 1, {0x06, 0x00, 0x10, 0x27, 0x11})), 0x06,
                   modbus::Exception::IllegalDataValue);
  fetched = exchange.fetch();
  EXPECT_EQ(fetched.holding[reg::holding::kPanelLength], 600);
  EXPECT_EQ(fetched.holding[reg::holding::kCureRequired], 9500);
  // The limits themselves are allowed.
  EXPECT_EQ(ask(exchange, frame(5, 1, {0x06, 0x00, 0x0F, 0x00, 0xC8})).size(), 12U);
  EXPECT_EQ(ask(exchange, frame(6, 1, {0x06, 0x00, 0x0F, 0x04, 0xB0})).size(), 12U);
}

TEST(Exchange, APlantWithoutFoamChemistryHasNoFoamToChoose) {
  Exchange exchange;  // no chemistry
  EXPECT_EQ(exchange.fetch().holding[reg::holding::kFoam], reg::kFoamNone);
  expect_exception(ask(exchange, frame(1, 1, {0x06, 0x00, 0x0E, 0x00, 0x01})), 0x06,
                   modbus::Exception::IllegalDataValue);
  expect_exception(ask(exchange, frame(2, 1, {0x06, 0x00, 0x0E, 0x00, 0x02})), 0x06,
                   modbus::Exception::IllegalDataValue);
  // Writing back the 0 that was read changes nothing and is accepted.
  EXPECT_EQ(ask(exchange, frame(3, 1, {0x06, 0x00, 0x0E, 0x00, 0x00})).size(), 12U);
}

}  // namespace

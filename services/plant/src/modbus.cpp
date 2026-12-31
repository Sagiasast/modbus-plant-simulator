#include "panel/modbus.hpp"

#include <array>

namespace panel::modbus {
namespace {

constexpr std::size_t kMaxReadCount = 125;   // registers per read, from the specification
constexpr std::size_t kMaxWriteCount = 123;  // registers per write

std::uint16_t get16(std::span<const std::uint8_t> bytes, std::size_t at) noexcept {
  return static_cast<std::uint16_t>((bytes[at] << 8) | bytes[at + 1]);
}

void put16(std::span<std::uint8_t> bytes, std::size_t at, std::uint16_t value) noexcept {
  bytes[at] = static_cast<std::uint8_t>(value >> 8);
  bytes[at + 1] = static_cast<std::uint8_t>(value & 0xFF);
}

/// Fill in the length field once the PDU is written and return the frame size.
std::size_t finish(std::span<std::uint8_t> out, std::size_t pdu_size) noexcept {
  put16(out, 4, static_cast<std::uint16_t>(pdu_size + 1));  // + unit id
  return kHeaderSize + pdu_size;
}

std::size_t refuse(std::span<std::uint8_t> out, std::uint8_t function, Exception why) noexcept {
  out[7] = static_cast<std::uint8_t>(function | 0x80);
  out[8] = static_cast<std::uint8_t>(why);
  return finish(out, 2);
}

}  // namespace

std::optional<std::size_t> frame_size(std::span<const std::uint8_t> header) noexcept {
  if (header.size() < kHeaderSize) return std::nullopt;
  if (get16(header, 2) != 0) return std::nullopt;  // not the Modbus protocol
  const std::size_t length = get16(header, 4);
  // The length counts the unit id and at least a function code.
  if (length < 2 || length > kMaxFrameSize - 6) return std::nullopt;
  return 6 + length;
}

std::size_t respond(std::span<const std::uint8_t> request, std::span<std::uint8_t> out,
                    Exchange& exchange) noexcept {
  // Transaction id, protocol id and unit id go back unchanged.
  for (std::size_t i = 0; i < kHeaderSize; ++i) out[i] = request[i];

  const std::span<const std::uint8_t> pdu = request.subspan(kHeaderSize);
  const std::uint8_t function = pdu[0];
  std::array<std::uint16_t, kMaxReadCount> registers;

  switch (static_cast<Function>(function)) {
    case Function::ReadHoldingRegisters:
    case Function::ReadInputRegisters: {
      if (pdu.size() != 5) return refuse(out, function, Exception::IllegalDataValue);
      const std::uint16_t address = get16(pdu, 1);
      const std::size_t count = get16(pdu, 3);
      if (count < 1 || count > kMaxReadCount)
        return refuse(out, function, Exception::IllegalDataValue);
      const std::span<std::uint16_t> values{registers.data(), count};
      const bool ok = static_cast<Function>(function) == Function::ReadHoldingRegisters
                          ? exchange.read_holding(address, values)
                          : exchange.read_input(address, values);
      if (!ok) return refuse(out, function, Exception::IllegalDataAddress);
      out[7] = function;
      out[8] = static_cast<std::uint8_t>(2 * count);
      for (std::size_t i = 0; i < count; ++i) put16(out, 9 + 2 * i, values[i]);
      return finish(out, 2 + 2 * count);
    }

    case Function::WriteSingleRegister: {
      if (pdu.size() != 5) return refuse(out, function, Exception::IllegalDataValue);
      const std::uint16_t address = get16(pdu, 1);
      const std::uint16_t value = get16(pdu, 3);
      switch (exchange.write_holding(address, {&value, 1})) {
        case Exchange::WriteResult::BadAddress:
          return refuse(out, function, Exception::IllegalDataAddress);
        case Exchange::WriteResult::BadValue:
          return refuse(out, function, Exception::IllegalDataValue);
        case Exchange::WriteResult::Ok:
          break;
      }
      for (std::size_t i = 0; i < 5; ++i) out[7 + i] = pdu[i];  // the response echoes the request
      return finish(out, 5);
    }

    case Function::WriteMultipleRegisters: {
      if (pdu.size() < 6) return refuse(out, function, Exception::IllegalDataValue);
      const std::uint16_t address = get16(pdu, 1);
      const std::size_t count = get16(pdu, 3);
      const std::size_t byte_count = pdu[5];
      if (count < 1 || count > kMaxWriteCount || byte_count != 2 * count ||
          pdu.size() != 6 + byte_count) {
        return refuse(out, function, Exception::IllegalDataValue);
      }
      for (std::size_t i = 0; i < count; ++i) registers[i] = get16(pdu, 6 + 2 * i);
      switch (exchange.write_holding(address, {registers.data(), count})) {
        case Exchange::WriteResult::BadAddress:
          return refuse(out, function, Exception::IllegalDataAddress);
        case Exchange::WriteResult::BadValue:
          return refuse(out, function, Exception::IllegalDataValue);
        case Exchange::WriteResult::Ok:
          break;
      }
      for (std::size_t i = 0; i < 5; ++i) out[7 + i] = pdu[i];  // function, address, count
      return finish(out, 5);
    }
  }
  return refuse(out, function, Exception::IllegalFunction);
}

}  // namespace panel::modbus

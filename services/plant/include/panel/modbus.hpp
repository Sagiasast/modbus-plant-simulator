#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

#include "panel/exchange.hpp"

/// Modbus TCP, the subset the plant needs, with no sockets in it: bytes in,
/// bytes out. The socket server feeds it, and the tests call it directly.
///
/// A frame (ADU) is a 7-byte header followed by the request (PDU):
///
///   0-1  transaction id   echoed in the response
///   2-3  protocol id      always 0
///   4-5  length           number of bytes that follow, unit id included
///   6    unit id          echoed in the response
///   7    function code
///   8..  data
///
/// All multi-byte fields are big-endian.
namespace panel::modbus {

inline constexpr std::size_t kHeaderSize = 7;
inline constexpr std::size_t kMaxFrameSize = 260;  ///< 7 header + 253 PDU

enum class Function : std::uint8_t {
  ReadHoldingRegisters = 0x03,
  ReadInputRegisters = 0x04,
  WriteSingleRegister = 0x06,
  WriteMultipleRegisters = 0x10,
};

enum class Exception : std::uint8_t {
  IllegalFunction = 0x01,
  IllegalDataAddress = 0x02,
  IllegalDataValue = 0x03,
};

/// Total size of the frame that starts with this header, once at least
/// kHeaderSize bytes have arrived. Empty if the header cannot be Modbus TCP:
/// the connection is then out of sync and has to be closed.
[[nodiscard]] std::optional<std::size_t> frame_size(std::span<const std::uint8_t> header) noexcept;

/// Answer one complete request frame. Writes the response frame into `out`
/// (at least kMaxFrameSize bytes) and returns its size. Every well-framed
/// request gets a response, an exception response if it cannot be served.
[[nodiscard]] std::size_t respond(std::span<const std::uint8_t> request,
                                  std::span<std::uint8_t> out, Exchange& exchange) noexcept;

}  // namespace panel::modbus

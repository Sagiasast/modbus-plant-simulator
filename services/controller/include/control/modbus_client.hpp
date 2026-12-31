#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

#include "control/session.hpp"

/// Modbus TCP from the client side: the three requests the controller sends.
namespace control::modbus {

inline constexpr std::size_t kHeaderSize = 7;
inline constexpr std::size_t kMaxFrameSize = 260;
inline constexpr std::size_t kMaxReadCount = 125;
inline constexpr std::size_t kMaxWriteCount = 123;

inline constexpr std::uint8_t kReadHolding = 0x03;
inline constexpr std::uint8_t kReadInput = 0x04;
inline constexpr std::uint8_t kWriteMultiple = 0x10;

// The protocol as pure functions, bytes in and bytes out, tested without a
// network. `out` needs room for kMaxFrameSize bytes.

/// Request to read `count` registers. Returns the frame size.
[[nodiscard]] std::size_t build_read(std::span<std::uint8_t> out, std::uint16_t transaction,
                                     std::uint8_t function, std::uint16_t address,
                                     std::uint16_t count) noexcept;
/// Request to write registers (function 16). Returns the frame size.
[[nodiscard]] std::size_t build_write(std::span<std::uint8_t> out, std::uint16_t transaction,
                                      std::uint16_t address,
                                      std::span<const std::uint16_t> values) noexcept;
/// Bytes that follow the 7-byte header of a response. @throws LinkError
[[nodiscard]] std::size_t body_size(std::span<const std::uint8_t> header,
                                    std::uint16_t transaction);
/// Take the registers out of a read response (function code onwards).
/// @throws LinkError on an exception response or a malformed one.
void parse_read(std::span<const std::uint8_t> body, std::uint8_t function,
                std::span<std::uint16_t> out);
/// Check a write response (function code onwards). @throws LinkError
void check_write(std::span<const std::uint8_t> body, std::uint16_t address, std::size_t count);

/// One TCP connection to the plant, blocking, with a timeout on every call.
class TcpLink final : public PlantLink {
 public:
  /// Connect. @throws LinkError if the plant cannot be reached.
  TcpLink(const std::string& host, std::uint16_t port, double timeout_seconds = 2.0);
  ~TcpLink() override;
  TcpLink(const TcpLink&) = delete;
  TcpLink& operator=(const TcpLink&) = delete;

  void read_inputs(InputImage& out) override;
  void write_holding(std::uint16_t address, std::span<const std::uint16_t> values) override;
  void read_holding(std::uint16_t address, std::span<std::uint16_t> out) override;

 private:
  /// Send a request and receive the response body. Returns its size.
  std::size_t exchange(std::size_t request_size);

  int fd_ = -1;
  std::uint16_t transaction_ = 0;
  std::array<std::uint8_t, kMaxFrameSize> buffer_{};
};

}  // namespace control::modbus

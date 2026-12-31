#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

#include "panel/exchange.hpp"
#include "panel/modbus.hpp"

namespace panel {

/// Modbus TCP server on plain POSIX sockets.
///
/// One thread serves every client with poll(): no thread per connection and
/// no allocation after start-up. A TCP stream has no message boundaries, so
/// each connection collects bytes until a whole frame is there; a request may
/// arrive in pieces or several may arrive at once.
///
/// The server only talks to the Exchange. It never sees the plant model.
class ModbusServer {
 public:
  static constexpr std::size_t kMaxClients = 8;

  /// Bind and listen. Port 0 picks a free port (see port()), for tests.
  /// @throws std::system_error if the socket cannot be set up.
  ModbusServer(Exchange& exchange, std::uint16_t port, bool loopback_only = false);
  ~ModbusServer();
  ModbusServer(const ModbusServer&) = delete;
  ModbusServer& operator=(const ModbusServer&) = delete;

  [[nodiscard]] std::uint16_t port() const noexcept { return port_; }
  [[nodiscard]] std::size_t client_count() const noexcept {
    return clients_.load(std::memory_order_relaxed);
  }

  /// Serve until `stop` is set, then close every connection.
  void run(const std::atomic<bool>& stop);

 private:
  struct Connection {
    int fd = -1;
    std::size_t filled = 0;
    std::array<std::uint8_t, modbus::kMaxFrameSize> buffer{};
  };

  void accept_client();
  /// Read what has arrived and answer every complete frame. False if the
  /// connection is finished and has to be closed.
  bool serve(Connection& connection);
  void close_connection(Connection& connection);

  Exchange& exchange_;
  int listener_ = -1;
  std::uint16_t port_ = 0;
  std::array<Connection, kMaxClients> connections_{};
  std::atomic<std::size_t> clients_{0};
};

}  // namespace panel

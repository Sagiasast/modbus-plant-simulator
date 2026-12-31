#include "panel/modbus_server.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <system_error>

namespace panel {
namespace {

// Writing to a connection the peer has closed must return an error, not kill
// the process with SIGPIPE. Linux has a flag per send, macOS a socket option.
#ifdef MSG_NOSIGNAL
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif

[[noreturn]] void fail(const char* what) {
  throw std::system_error{errno, std::generic_category(), what};
}

void set_option(int fd, int level, int name) {
  const int on = 1;
  ::setsockopt(fd, level, name, &on, sizeof on);
}

bool send_all(int fd, const std::uint8_t* data, std::size_t size) {
  while (size > 0) {
    const ssize_t sent = ::send(fd, data, size, kSendFlags);
    if (sent < 0 && errno == EINTR) continue;
    if (sent <= 0) return false;  // includes a full buffer: the client is not reading
    data += sent;
    size -= static_cast<std::size_t>(sent);
  }
  return true;
}

}  // namespace

ModbusServer::ModbusServer(Exchange& exchange, std::uint16_t port, bool loopback_only)
    : exchange_{exchange} {
  listener_ = ::socket(AF_INET, SOCK_STREAM, 0);
  if (listener_ < 0) fail("ModbusServer: socket");
  set_option(listener_, SOL_SOCKET, SO_REUSEADDR);

  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(loopback_only ? INADDR_LOOPBACK : INADDR_ANY);
  address.sin_port = htons(port);
  if (::bind(listener_, reinterpret_cast<const sockaddr*>(&address), sizeof address) != 0 ||
      ::listen(listener_, static_cast<int>(kMaxClients)) != 0) {
    const int error = errno;
    ::close(listener_);
    listener_ = -1;
    errno = error;
    fail("ModbusServer: bind or listen");
  }

  socklen_t length = sizeof address;
  ::getsockname(listener_, reinterpret_cast<sockaddr*>(&address), &length);
  port_ = ntohs(address.sin_port);
}

ModbusServer::~ModbusServer() {
  for (Connection& connection : connections_) close_connection(connection);
  if (listener_ >= 0) ::close(listener_);
}

void ModbusServer::close_connection(Connection& connection) {
  if (connection.fd < 0) return;
  ::close(connection.fd);
  connection.fd = -1;
  connection.filled = 0;
  clients_.fetch_sub(1, std::memory_order_relaxed);
}

void ModbusServer::accept_client() {
  const int fd = ::accept(listener_, nullptr, nullptr);
  if (fd < 0) return;
  for (Connection& connection : connections_) {
    if (connection.fd >= 0) continue;
    ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    set_option(fd, IPPROTO_TCP, TCP_NODELAY);  // small frames: answer at once
#ifdef SO_NOSIGPIPE
    set_option(fd, SOL_SOCKET, SO_NOSIGPIPE);
#endif
    connection.fd = fd;
    connection.filled = 0;
    clients_.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  ::close(fd);  // every slot is taken
}

bool ModbusServer::serve(Connection& c) {
  const ssize_t received = ::recv(c.fd, c.buffer.data() + c.filled, c.buffer.size() - c.filled, 0);
  if (received < 0) return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
  if (received == 0) return false;  // the client closed the connection
  c.filled += static_cast<std::size_t>(received);

  std::array<std::uint8_t, modbus::kMaxFrameSize> response;
  while (c.filled >= modbus::kHeaderSize) {
    const auto size = modbus::frame_size({c.buffer.data(), c.filled});
    if (!size) return false;      // not Modbus: the stream is out of sync
    if (c.filled < *size) break;  // the rest of the frame has not arrived yet
    const std::size_t answer = modbus::respond({c.buffer.data(), *size}, response, exchange_);
    if (!send_all(c.fd, response.data(), answer)) return false;
    // Keep whatever followed this frame: the next request may already be here.
    std::memmove(c.buffer.data(), c.buffer.data() + *size, c.filled - *size);
    c.filled -= *size;
  }
  return true;
}

void ModbusServer::run(const std::atomic<bool>& stop) {
  std::array<pollfd, kMaxClients + 1> watched;
  while (!stop.load(std::memory_order_relaxed)) {
    watched[0] = {.fd = listener_, .events = POLLIN, .revents = 0};
    for (std::size_t i = 0; i < kMaxClients; ++i) {
      // poll() skips entries with a negative descriptor.
      watched[i + 1] = {.fd = connections_[i].fd, .events = POLLIN, .revents = 0};
    }
    // The timeout bounds how long a stop request can go unnoticed.
    const int ready = ::poll(watched.data(), static_cast<nfds_t>(watched.size()), 100);
    if (ready <= 0) continue;

    for (std::size_t i = 0; i < kMaxClients; ++i) {
      if (watched[i + 1].revents == 0) continue;
      if (!serve(connections_[i])) close_connection(connections_[i]);
    }
    if ((watched[0].revents & POLLIN) != 0) accept_client();
  }
  for (Connection& connection : connections_) close_connection(connection);
}

}  // namespace panel

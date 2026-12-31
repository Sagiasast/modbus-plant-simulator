#include "control/modbus_client.hpp"

#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <cerrno>
#include <cmath>
#include <cstring>

namespace control::modbus {
namespace {

constexpr std::uint8_t kUnitId = 1;

// Writing to a connection the plant has closed must return an error, not kill
// the process with SIGPIPE. Linux has a flag per send, macOS a socket option.
#ifdef MSG_NOSIGNAL
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif

std::uint16_t get16(std::span<const std::uint8_t> bytes, std::size_t at) noexcept {
  return static_cast<std::uint16_t>((bytes[at] << 8) | bytes[at + 1]);
}

void put16(std::span<std::uint8_t> bytes, std::size_t at, std::uint16_t value) noexcept {
  bytes[at] = static_cast<std::uint8_t>(value >> 8);
  bytes[at + 1] = static_cast<std::uint8_t>(value & 0xFF);
}

/// Header in front of a PDU of `pdu_size` bytes. Returns the frame size.
std::size_t put_header(std::span<std::uint8_t> out, std::uint16_t transaction,
                       std::size_t pdu_size) noexcept {
  put16(out, 0, transaction);
  put16(out, 2, 0);  // protocol id: Modbus
  put16(out, 4, static_cast<std::uint16_t>(pdu_size + 1));  // + unit id
  out[6] = kUnitId;
  return kHeaderSize + pdu_size;
}

/// @throws LinkError if the plant refused the request.
void expect_function(std::span<const std::uint8_t> body, std::uint8_t function) {
  if (body.size() < 2) throw LinkError{"modbus: response too short"};
  if (body[0] == (function | 0x80)) {
    throw LinkError{"modbus: the plant refused function " + std::to_string(function) +
                    " with exception " + std::to_string(body[1])};
  }
  if (body[0] != function) throw LinkError{"modbus: response to a different function"};
}

}  // namespace

std::size_t build_read(std::span<std::uint8_t> out, std::uint16_t transaction,
                       std::uint8_t function, std::uint16_t address,
                       std::uint16_t count) noexcept {
  out[7] = function;
  put16(out, 8, address);
  put16(out, 10, count);
  return put_header(out, transaction, 5);
}

std::size_t build_write(std::span<std::uint8_t> out, std::uint16_t transaction,
                        std::uint16_t address, std::span<const std::uint16_t> values) noexcept {
  out[7] = kWriteMultiple;
  put16(out, 8, address);
  put16(out, 10, static_cast<std::uint16_t>(values.size()));
  out[12] = static_cast<std::uint8_t>(2 * values.size());
  for (std::size_t i = 0; i < values.size(); ++i) put16(out, 13 + 2 * i, values[i]);
  return put_header(out, transaction, 6 + 2 * values.size());
}

std::size_t body_size(std::span<const std::uint8_t> header, std::uint16_t transaction) {
  if (header.size() < kHeaderSize) throw LinkError{"modbus: header too short"};
  if (get16(header, 2) != 0) throw LinkError{"modbus: not a Modbus TCP response"};
  if (get16(header, 0) != transaction) throw LinkError{"modbus: response to a different request"};
  const std::size_t length = get16(header, 4);
  // The length counts the unit id, then at least a function code and a byte.
  if (length < 3 || length > kMaxFrameSize - 6) throw LinkError{"modbus: impossible length"};
  return length - 1;
}

void parse_read(std::span<const std::uint8_t> body, std::uint8_t function,
                std::span<std::uint16_t> out) {
  expect_function(body, function);
  if (body[1] != 2 * out.size() || body.size() != 2 + 2 * out.size()) {
    throw LinkError{"modbus: read response of the wrong size"};
  }
  for (std::size_t i = 0; i < out.size(); ++i) out[i] = get16(body, 2 + 2 * i);
}

void check_write(std::span<const std::uint8_t> body, std::uint16_t address, std::size_t count) {
  expect_function(body, kWriteMultiple);
  if (body.size() != 5 || get16(body, 1) != address || get16(body, 3) != count) {
    throw LinkError{"modbus: write response does not match the request"};
  }
}

TcpLink::TcpLink(const std::string& host, std::uint16_t port, double timeout_seconds) {
  addrinfo hints{};
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* found = nullptr;
  const std::string service = std::to_string(port);
  if (::getaddrinfo(host.c_str(), service.c_str(), &hints, &found) != 0 || found == nullptr) {
    throw LinkError{"cannot resolve " + host};
  }

  timeval timeout{};
  timeout.tv_sec = static_cast<decltype(timeout.tv_sec)>(std::floor(timeout_seconds));
  timeout.tv_usec = static_cast<decltype(timeout.tv_usec)>(
      (timeout_seconds - std::floor(timeout_seconds)) * 1e6);
  const int on = 1;

  int error = 0;
  for (const addrinfo* a = found; a != nullptr; a = a->ai_next) {
    const int fd = ::socket(a->ai_family, a->ai_socktype, a->ai_protocol);
    if (fd < 0) {
      error = errno;
      continue;
    }
    // A plant that stops answering must not hang the controller.
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout);
    ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);  // small frames: send at once
#ifdef SO_NOSIGPIPE
    ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#endif
    if (::connect(fd, a->ai_addr, a->ai_addrlen) == 0) {
      fd_ = fd;
      break;
    }
    error = errno;
    ::close(fd);
  }
  ::freeaddrinfo(found);
  if (fd_ < 0) {
    throw LinkError{"cannot connect to " + host + ":" + service + ": " + std::strerror(error)};
  }
}

TcpLink::~TcpLink() {
  if (fd_ >= 0) ::close(fd_);
}

std::size_t TcpLink::exchange(std::size_t request_size) {
  const std::uint8_t* data = buffer_.data();
  for (std::size_t left = request_size; left > 0;) {
    const ssize_t sent = ::send(fd_, data, left, kSendFlags);
    if (sent < 0 && errno == EINTR) continue;
    if (sent <= 0) throw LinkError{std::string{"send to the plant failed: "} + std::strerror(errno)};
    data += sent;
    left -= static_cast<std::size_t>(sent);
  }

  // A TCP stream has no message boundaries: collect the header, then the
  // number of bytes it announces.
  const auto receive = [this](std::size_t from, std::size_t count) {
    for (std::size_t got = 0; got < count;) {
      const ssize_t n = ::recv(fd_, buffer_.data() + from + got, count - got, 0);
      if (n < 0 && errno == EINTR) continue;
      if (n == 0) throw LinkError{"the plant closed the connection"};
      if (n < 0) {
        throw LinkError{errno == EAGAIN || errno == EWOULDBLOCK
                            ? std::string{"the plant did not answer in time"}
                            : std::string{"receive from the plant failed: "} + std::strerror(errno)};
      }
      got += static_cast<std::size_t>(n);
    }
  };
  receive(0, kHeaderSize);
  const std::size_t body = body_size({buffer_.data(), kHeaderSize}, transaction_);
  receive(kHeaderSize, body);
  return body;
}

void TcpLink::read_inputs(InputImage& out) {
  ++transaction_;
  const std::size_t size = build_read(buffer_, transaction_, kReadInput, 0,
                                      static_cast<std::uint16_t>(out.size()));
  const std::size_t body = exchange(size);
  parse_read({buffer_.data() + kHeaderSize, body}, kReadInput, out);
}

void TcpLink::read_holding(std::uint16_t address, std::span<std::uint16_t> out) {
  if (out.empty() || out.size() > kMaxReadCount) throw LinkError{"modbus: bad read count"};
  ++transaction_;
  const std::size_t size = build_read(buffer_, transaction_, kReadHolding, address,
                                      static_cast<std::uint16_t>(out.size()));
  const std::size_t body = exchange(size);
  parse_read({buffer_.data() + kHeaderSize, body}, kReadHolding, out);
}

void TcpLink::write_holding(std::uint16_t address, std::span<const std::uint16_t> values) {
  if (values.empty() || values.size() > kMaxWriteCount) throw LinkError{"modbus: bad write count"};
  ++transaction_;
  const std::size_t size = build_write(buffer_, transaction_, address, values);
  const std::size_t body = exchange(size);
  check_write({buffer_.data() + kHeaderSize, body}, address, values.size());
}

}  // namespace control::modbus

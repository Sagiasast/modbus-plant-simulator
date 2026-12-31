#include "control/modbus_client.hpp"

#include <gtest/gtest.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <thread>
#include <vector>

namespace {

namespace modbus = control::modbus;
using control::InputImage;
using control::LinkError;
using Bytes = std::vector<std::uint8_t>;

Bytes built(std::size_t size, const std::array<std::uint8_t, modbus::kMaxFrameSize>& buffer) {
  return {buffer.begin(), buffer.begin() + static_cast<std::ptrdiff_t>(size)};
}

// ---- the protocol, byte for byte --------------------------------------------

TEST(ModbusClient, BuildsAReadRequest) {
  std::array<std::uint8_t, modbus::kMaxFrameSize> buffer{};
  const std::size_t size = modbus::build_read(buffer, 0x0102, modbus::kReadInput, 0, 27);
  EXPECT_EQ(built(size, buffer),
            (Bytes{0x01, 0x02, 0x00, 0x00, 0x00, 0x06, 0x01, 0x04, 0x00, 0x00, 0x00, 0x1B}));
}

TEST(ModbusClient, BuildsAWriteRequest) {
  std::array<std::uint8_t, modbus::kMaxFrameSize> buffer{};
  const std::array<std::uint16_t, 2> values{0x1388, 0x2710};
  const std::size_t size = modbus::build_write(buffer, 1, 1, values);
  EXPECT_EQ(built(size, buffer), (Bytes{0x00, 0x01, 0x00, 0x00, 0x00, 0x0B, 0x01, 0x10, 0x00,
                                        0x01, 0x00, 0x02, 0x04, 0x13, 0x88, 0x27, 0x10}));
}

TEST(ModbusClient, ReadsTheBodySizeFromAResponseHeader) {
  const Bytes header{0x00, 0x07, 0x00, 0x00, 0x00, 0x05, 0x01};
  EXPECT_EQ(modbus::body_size(header, 7), 4U);
}

TEST(ModbusClient, RefusesAHeaderThatDoesNotBelongToTheRequest) {
  EXPECT_THROW((void)modbus::body_size(Bytes{0, 8, 0, 0, 0, 5, 1}, 7), LinkError);  // transaction
  EXPECT_THROW((void)modbus::body_size(Bytes{0, 7, 0, 1, 0, 5, 1}, 7), LinkError);  // protocol
  EXPECT_THROW((void)modbus::body_size(Bytes{0, 7, 0, 0, 0, 2, 1}, 7), LinkError);  // too short
  EXPECT_THROW((void)modbus::body_size(Bytes{0, 7, 0, 0, 1, 0, 1}, 7), LinkError);  // too long
  EXPECT_THROW((void)modbus::body_size(Bytes{0, 7, 0, 0}, 7), LinkError);           // cut off
}

TEST(ModbusClient, TakesTheRegistersOutOfAReadResponse) {
  std::array<std::uint16_t, 2> values{};
  modbus::parse_read(Bytes{0x04, 0x04, 0x12, 0x34, 0x56, 0x78}, modbus::kReadInput, values);
  EXPECT_EQ(values[0], 0x1234);
  EXPECT_EQ(values[1], 0x5678);
}

TEST(ModbusClient, RefusesAReadResponseThatDoesNotFit) {
  std::array<std::uint16_t, 2> values{};
  // An exception response: the plant refused the request.
  EXPECT_THROW(modbus::parse_read(Bytes{0x84, 0x02}, modbus::kReadInput, values), LinkError);
  // Another function, the wrong number of registers, a cut-off frame.
  EXPECT_THROW(modbus::parse_read(Bytes{0x03, 0x04, 0, 0, 0, 0}, modbus::kReadInput, values),
               LinkError);
  EXPECT_THROW(modbus::parse_read(Bytes{0x04, 0x02, 0, 0}, modbus::kReadInput, values), LinkError);
  EXPECT_THROW(modbus::parse_read(Bytes{0x04, 0x04, 0, 0, 0}, modbus::kReadInput, values),
               LinkError);
  EXPECT_THROW(modbus::parse_read(Bytes{0x04}, modbus::kReadInput, values), LinkError);
}

TEST(ModbusClient, ChecksAWriteResponseAgainstTheRequest) {
  EXPECT_NO_THROW(modbus::check_write(Bytes{0x10, 0x00, 0x01, 0x00, 0x02}, 1, 2));
  EXPECT_THROW(modbus::check_write(Bytes{0x10, 0x00, 0x02, 0x00, 0x02}, 1, 2), LinkError);
  EXPECT_THROW(modbus::check_write(Bytes{0x10, 0x00, 0x01, 0x00, 0x03}, 1, 2), LinkError);
  EXPECT_THROW(modbus::check_write(Bytes{0x90, 0x03}, 1, 2), LinkError);  // value refused
}

// ---- over real TCP -----------------------------------------------------------------

// A stand-in for the plant: one client, the three function codes, two small
// register tables. Written here from the specification, so the client is not
// only checked against a server that shares its code.
class FakeServer {
 public:
  enum class Mode { Serve, Silent, HangUp };

  std::array<std::uint16_t, 14> holding{};
  InputImage input{};

  explicit FakeServer(Mode mode = Mode::Serve) : mode_{mode} {
    listener_ = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    EXPECT_EQ(::bind(listener_, reinterpret_cast<const sockaddr*>(&address), sizeof address), 0);
    EXPECT_EQ(::listen(listener_, 1), 0);
    socklen_t length = sizeof address;
    ::getsockname(listener_, reinterpret_cast<sockaddr*>(&address), &length);
    port_ = ntohs(address.sin_port);
    for (std::size_t i = 0; i < input.size(); ++i) input[i] = static_cast<std::uint16_t>(1000 + i);
    thread_ = std::thread{[this] { run(); }};
  }
  ~FakeServer() {
    stop_ = true;
    ::shutdown(listener_, SHUT_RDWR);
    ::close(listener_);
    thread_.join();
  }

  [[nodiscard]] std::uint16_t port() const { return port_; }

 private:
  static bool receive(int fd, std::uint8_t* to, std::size_t count) {
    for (std::size_t got = 0; got < count;) {
      const ssize_t n = ::recv(fd, to + got, count - got, 0);
      if (n <= 0) return false;
      got += static_cast<std::size_t>(n);
    }
    return true;
  }

  void run() {
    const int fd = ::accept(listener_, nullptr, nullptr);
    if (fd < 0) return;
    std::array<std::uint8_t, 260> in{};
    while (!stop_ && receive(fd, in.data(), 7)) {
      const std::size_t length = static_cast<std::size_t>((in[4] << 8) | in[5]);
      if (!receive(fd, in.data() + 7, length - 1)) break;
      if (mode_ == Mode::HangUp) break;
      if (mode_ == Mode::Silent) continue;

      const auto word = [&in](std::size_t at) {
        return static_cast<std::uint16_t>((in[at] << 8) | in[at + 1]);
      };
      const std::uint16_t address = word(8);
      const std::uint16_t count = word(10);
      Bytes out{in.begin(), in.begin() + 8};  // header and function code
      if (in[7] == 0x10) {
        for (std::size_t i = 0; i < count; ++i) holding.at(address + i) = word(13 + 2 * i);
        out.insert(out.end(), in.begin() + 8, in.begin() + 12);
      } else {
        out.push_back(static_cast<std::uint8_t>(2 * count));
        for (std::size_t i = 0; i < count; ++i) {
          const std::uint16_t value =
              in[7] == 0x04 ? input.at(address + i) : holding.at(address + i);
          out.push_back(static_cast<std::uint8_t>(value >> 8));
          out.push_back(static_cast<std::uint8_t>(value & 0xFF));
        }
      }
      out[4] = 0;
      out[5] = static_cast<std::uint8_t>(out.size() - 6);
      if (::send(fd, out.data(), out.size(), 0) < 0) break;
    }
    ::close(fd);
  }

  Mode mode_;
  int listener_ = -1;
  std::uint16_t port_ = 0;
  std::atomic<bool> stop_{false};
  std::thread thread_;
};

TEST(TcpLink, ReadsEveryInputRegister) {
  FakeServer server;
  modbus::TcpLink link{"127.0.0.1", server.port()};
  InputImage image{};
  link.read_inputs(image);
  EXPECT_EQ(image, server.input);
}

TEST(TcpLink, WritesHoldingRegistersAndReadsThemBack) {
  FakeServer server;
  modbus::TcpLink link{"127.0.0.1", server.port()};
  const std::array<std::uint16_t, 5> commands{100, 5000, 0, 2500, 10000};
  link.write_holding(0, commands);
  std::array<std::uint16_t, 5> back{};
  link.read_holding(0, back);
  EXPECT_EQ(back, commands);
  EXPECT_EQ(server.holding[3], 2500);
}

TEST(TcpLink, ManyRequestsOnOneConnection) {
  FakeServer server;
  modbus::TcpLink link{"127.0.0.1", server.port()};
  InputImage image{};
  for (std::uint16_t i = 0; i < 300; ++i) {
    link.write_holding(0, {&i, 1});
    link.read_inputs(image);
  }
  EXPECT_EQ(server.holding[0], 299);
}

TEST(TcpLink, ReportsAPlantThatIsNotThere) {
  std::uint16_t free_port = 0;
  {
    FakeServer server;  // take a port and give it back
    free_port = server.port();
  }
  EXPECT_THROW((modbus::TcpLink{"127.0.0.1", free_port}), LinkError);
  EXPECT_THROW((modbus::TcpLink{"no-such-host.invalid", 1502}), LinkError);
}

TEST(TcpLink, ReportsAPlantThatHangsUp) {
  FakeServer server{FakeServer::Mode::HangUp};
  modbus::TcpLink link{"127.0.0.1", server.port()};
  InputImage image{};
  EXPECT_THROW(link.read_inputs(image), LinkError);
}

// A plant that accepts the request and never answers must not hang the
// controller: the call gives up after its timeout.
TEST(TcpLink, GivesUpOnAPlantThatDoesNotAnswer) {
  FakeServer server{FakeServer::Mode::Silent};
  modbus::TcpLink link{"127.0.0.1", server.port(), 0.2};
  InputImage image{};
  EXPECT_THROW(link.read_inputs(image), LinkError);
}

TEST(TcpLink, RefusesRequestsThatCannotBeFramed) {
  FakeServer server;
  modbus::TcpLink link{"127.0.0.1", server.port()};
  std::array<std::uint16_t, 200> many{};
  EXPECT_THROW(link.write_holding(0, many), LinkError);
  EXPECT_THROW(link.write_holding(0, {}), LinkError);
}

}  // namespace

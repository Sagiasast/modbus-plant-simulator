// The server over real TCP connections on the loopback interface.

#include <arpa/inet.h>
#include <gtest/gtest.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <system_error>
#include <thread>
#include <vector>

#include "panel/line.hpp"
#include "panel/modbus_server.hpp"
#include "panel/registers.hpp"
#include "panel/runner.hpp"

namespace {

using namespace std::chrono_literals;
using panel::Exchange;
using panel::ModbusServer;
namespace reg = panel::reg;

using Bytes = std::vector<std::uint8_t>;

// A minimal Modbus client, written separately from the server code.
class Client {
 public:
  explicit Client(std::uint16_t port) {
    fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    timeval limit{.tv_sec = 5, .tv_usec = 0};  // a hung test fails instead of blocking forever
    ::setsockopt(fd_, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(port);
    connected_ = ::connect(fd_, reinterpret_cast<const sockaddr*>(&address), sizeof address) == 0;
  }
  ~Client() { close(); }
  Client(const Client&) = delete;
  Client& operator=(const Client&) = delete;

  [[nodiscard]] bool connected() const { return connected_; }
  void close() {
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
  }

  void send(const Bytes& bytes) const {
    ASSERT_EQ(::send(fd_, bytes.data(), bytes.size(), 0), static_cast<ssize_t>(bytes.size()));
  }

  /// Exactly `count` bytes, fewer if the server closed the connection.
  [[nodiscard]] Bytes receive(std::size_t count) const {
    Bytes out(count);
    std::size_t got = 0;
    while (got < count) {
      const ssize_t n = ::recv(fd_, out.data() + got, count - got, 0);
      if (n <= 0) break;
      got += static_cast<std::size_t>(n);
    }
    out.resize(got);
    return out;
  }

  [[nodiscard]] Bytes request(std::uint8_t function, std::uint16_t address, std::uint16_t value) {
    ++transaction_;
    return {static_cast<std::uint8_t>(transaction_ >> 8),
            static_cast<std::uint8_t>(transaction_ & 0xFF),
            0,
            0,
            0,
            6,
            1,
            function,
            static_cast<std::uint8_t>(address >> 8),
            static_cast<std::uint8_t>(address & 0xFF),
            static_cast<std::uint8_t>(value >> 8),
            static_cast<std::uint8_t>(value & 0xFF)};
  }

  void write(std::uint16_t address, std::uint16_t value) {
    const Bytes frame = request(0x06, address, value);
    send(frame);
    EXPECT_EQ(receive(frame.size()), frame);  // the response echoes the request
  }

  [[nodiscard]] std::vector<std::uint16_t> read_inputs(std::uint16_t address, std::uint16_t count) {
    send(request(0x04, address, count));
    const Bytes response = receive(9U + 2U * count);
    std::vector<std::uint16_t> values;
    if (response.size() != 9U + 2U * count) return values;
    for (std::size_t i = 0; i < count; ++i) {
      values.push_back(
          static_cast<std::uint16_t>((response[9 + 2 * i] << 8) | response[10 + 2 * i]));
    }
    return values;
  }

 private:
  int fd_ = -1;
  bool connected_ = false;
  std::uint16_t transaction_ = 0;
};

// Server on a free loopback port, served by its own thread.
class ServerTest : public ::testing::Test {
 protected:
  void SetUp() override {
    network_ = std::thread{[this] { server_.run(stop_); }};
  }
  void TearDown() override {
    stop_ = true;
    network_.join();
  }
  void wait_for_clients(std::size_t count) const {
    for (int tries = 0; tries < 200 && server_.client_count() != count; ++tries) {
      std::this_thread::sleep_for(10ms);
    }
    EXPECT_EQ(server_.client_count(), count);
  }

  Exchange exchange_;
  ModbusServer server_{exchange_, 0, true};
  std::atomic<bool> stop_{false};
  std::thread network_;
};

TEST_F(ServerTest, AnswersARequestOverTcp) {
  Client client{server_.port()};
  ASSERT_TRUE(client.connected());
  const auto values = client.read_inputs(reg::input::kMapVersion, 1);
  ASSERT_EQ(values.size(), 1U);
  EXPECT_EQ(values[0], reg::kMapVersion);
}

TEST_F(ServerTest, AssemblesARequestThatArrivesByteByByte) {
  Client client{server_.port()};
  ASSERT_TRUE(client.connected());
  const Bytes frame = client.request(0x06, reg::holding::kLineSpeed, 120);
  for (const std::uint8_t byte : frame) {
    client.send({byte});
    std::this_thread::sleep_for(2ms);
  }
  EXPECT_EQ(client.receive(frame.size()), frame);
  std::uint16_t speed = 0;
  ASSERT_TRUE(exchange_.read_holding(reg::holding::kLineSpeed, {&speed, 1}));
  EXPECT_EQ(speed, 120);
}

TEST_F(ServerTest, AnswersTwoRequestsSentInOnePacket) {
  Client client{server_.port()};
  ASSERT_TRUE(client.connected());
  const Bytes first = client.request(0x06, reg::holding::kOvenHeater, 1000);
  const Bytes second = client.request(0x06, reg::holding::kPressHeater, 2000);
  Bytes both = first;
  both.insert(both.end(), second.begin(), second.end());
  client.send(both);
  EXPECT_EQ(client.receive(first.size()), first);
  EXPECT_EQ(client.receive(second.size()), second);
}

TEST_F(ServerTest, ClosesAConnectionThatIsNotModbus) {
  Client client{server_.port()};
  ASSERT_TRUE(client.connected());
  wait_for_clients(1);
  client.send({'G', 'E', 'T', ' ', '/', ' ', 'H', 'T', 'T', 'P'});
  EXPECT_TRUE(client.receive(1).empty());  // closed without an answer
  wait_for_clients(0);
}

TEST_F(ServerTest, KeepsServingOthersWhenAClientDisappears) {
  Client stays{server_.port()};
  ASSERT_TRUE(stays.connected());
  {
    Client leaves{server_.port()};
    ASSERT_TRUE(leaves.connected());
    wait_for_clients(2);
    // Half a request, then gone.
    leaves.send({0x00, 0x01, 0x00, 0x00, 0x00});
  }
  wait_for_clients(1);
  EXPECT_EQ(stays.read_inputs(reg::input::kMapVersion, 1).size(), 1U);
}

TEST_F(ServerTest, TurnsAwayClientsBeyondItsLimit) {
  std::vector<std::unique_ptr<Client>> clients;
  for (std::size_t i = 0; i < ModbusServer::kMaxClients; ++i) {
    clients.push_back(std::make_unique<Client>(server_.port()));
    ASSERT_TRUE(clients.back()->connected());
  }
  wait_for_clients(ModbusServer::kMaxClients);
  Client extra{server_.port()};
  EXPECT_TRUE(extra.receive(1).empty());  // accepted by the kernel, closed by the server
  // The ones that were in keep working, and a slot that frees up is reused.
  EXPECT_EQ(clients.front()->read_inputs(reg::input::kMapVersion, 1).size(), 1U);
  clients.pop_back();
  wait_for_clients(ModbusServer::kMaxClients - 1);
  Client late{server_.port()};
  EXPECT_EQ(late.read_inputs(reg::input::kMapVersion, 1).size(), 1U);
}

// The whole service: model, loop and server, driven by a client in lockstep.
TEST_F(ServerTest, DrivesThePlantInLockstepOverTcp) {
  // Lockstep from the very first step, as `plant_server --lockstep` sets it.
  // Switching over a running plant would leave it at whatever step it had
  // reached, and the count below would be off by a few.
  const std::uint16_t lockstep = reg::kModeLockstep;
  ASSERT_EQ(exchange_.write_holding(reg::holding::kRunMode, {&lockstep, 1}),
            Exchange::WriteResult::Ok);

  panel::PanelLine line{panel::LineParams::reference()};
  panel::SteadyClock clock;
  panel::Runner runner{line, exchange_, clock, 0.1};
  std::atomic<bool> stop{false};
  std::thread loop{[&] { runner.run(stop); }};

  Client client{server_.port()};
  ASSERT_TRUE(client.connected());
  client.write(reg::holding::kPressHeater, 10000);
  client.write(reg::holding::kStepGrant, 600);  // one simulated minute

  std::vector<std::uint16_t> inputs;
  for (int tries = 0; tries < 500; ++tries) {
    inputs = client.read_inputs(0, reg::input::kCount);
    ASSERT_EQ(inputs.size(), reg::input::kCount);
    const std::uint32_t steps =
        reg::decode32(inputs[reg::input::kStepCount], inputs[reg::input::kStepCount + 1]);
    if (inputs[reg::input::kStepsPending] == 0 && steps >= 600) break;
    std::this_thread::sleep_for(5ms);
  }
  stop = true;
  loop.join();

  EXPECT_EQ(reg::decode32(inputs[reg::input::kStepCount], inputs[reg::input::kStepCount + 1]),
            600U);
  EXPECT_EQ(reg::decode32(inputs[reg::input::kSimTime], inputs[reg::input::kSimTime + 1]), 60000U);
  EXPECT_GT(inputs[reg::input::kBeltTemperature], 29315 + 150);     // warmed by 1.5 K or more
  EXPECT_NEAR(inputs[reg::input::kBeltTemperature + 1], 29315, 2);  // the others stay cold
  EXPECT_EQ(inputs[reg::input::kStatus] & reg::kStatusLockstep, reg::kStatusLockstep);
}

TEST(ModbusServer, ReportsAPortThatIsAlreadyTaken) {
  Exchange exchange;
  const ModbusServer first{exchange, 0, true};
  EXPECT_THROW((ModbusServer{exchange, first.port(), true}), std::system_error);
}

}  // namespace

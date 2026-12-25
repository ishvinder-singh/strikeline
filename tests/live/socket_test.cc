#include "live/socket.h"

#include <gtest/gtest.h>
#include <netinet/in.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <thread>
#include <utility>
#include <vector>

namespace strikeline {
namespace {

constexpr const char* kLocal = "127.0.0.1";
constexpr std::uint16_t kPort = 23'000;

// Calls `poll` until it returns something, for at most two seconds.
template <class Poll>
auto WaitFor(Poll poll) {
  auto result = poll();
  for (int i = 0; i < 2'000 && !result; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds{1});
    result = poll();
  }
  return result;
}

TEST(Udp, ReceivesFromAGroup) {
  const sockaddr_in group = MakeAddress("239.255.0.9", kPort);
  UdpReceiver receiver(kLocal, group, 0);
  const UdpSender sender(kLocal, group);
  EXPECT_FALSE(receiver.Receive());
  const std::array<std::byte, 3> packet = {std::byte{1}, std::byte{2},
                                           std::byte{3}};
  ASSERT_TRUE(sender.Send(packet));
  const auto received = WaitFor([&] { return receiver.Receive(); });
  if (!received) FAIL() << "nothing has arrived";
  EXPECT_EQ(std::vector(received->begin(), received->end()),
            std::vector(packet.begin(), packet.end()));
}

// The kernel reports an unused port at the next packet, which is not to blame.
TEST(Udp, SendsToNobody) {
  const UdpSender sender(kLocal, MakeAddress(kLocal, kPort + 9));
  const std::array<std::byte, 3> packet{};
  for (int i = 0; i < 10; ++i) EXPECT_TRUE(sender.Send(packet));
}

// Nobody would notice lost packets if this number were wrong.
TEST(Udp, CountsWhatTheKernelDrops) {
  const sockaddr_in address = MakeAddress(kLocal, kPort + 1);
  UdpReceiver receiver(kLocal, address, 0);
  const UdpSender sender(kLocal, address);
  const std::vector<std::byte> packet(1'400);
  const int count = 4 * receiver.buffer_size() / 1'400;
  for (int i = 0; i < count; ++i) ASSERT_TRUE(sender.Send(packet));
  int received = 0;
  while (receiver.Receive()) ++received;
  EXPECT_LT(received, count);
  // The number comes with the next packet.
  ASSERT_TRUE(sender.Send(packet));
  ASSERT_TRUE(WaitFor([&] { return receiver.Receive(); }));
  EXPECT_EQ(receiver.dropped(), static_cast<std::uint32_t>(count - received));
}

struct Pair {
  TcpConnection client;
  TcpConnection server;
};

Pair Connect(std::uint16_t port) {
  const sockaddr_in address = MakeAddress(kLocal, port);
  TcpListener listener(address);
  EXPECT_FALSE(listener.Accept());
  TcpConnector connector(address);
  connector.Start();
  auto server = WaitFor([&] { return listener.Accept(); });
  if (!server) ADD_FAILURE() << "no connection";
  EXPECT_TRUE(WaitFor(
      [&] { return connector.Poll() == TcpConnector::Result::kConnected; }));
  return {.client = connector.Take(),
          .server = server ? *std::move(server) : TcpConnection()};
}

TEST(Tcp, SendNeverWaits) {
  Pair pair = Connect(kPort + 2);
  const std::vector<std::byte> bytes(100'000, std::byte{7});
  std::size_t sent = 0;
  // Nobody reads, so at some point the kernel takes only a part.
  while (true) {
    const std::size_t taken = pair.client.Send(bytes);
    sent += taken;
    if (taken < bytes.size()) break;
    ASSERT_LT(sent, std::size_t{1} << 30);
  }
  EXPECT_EQ(pair.client.Send(bytes), 0u);
  // What it has taken arrives.
  std::array<std::byte, 4'096> buffer{};
  std::size_t received = 0;
  WaitFor([&] {
    while (true) {
      const auto [status, part] = pair.server.Receive(buffer);
      if (status != TcpConnection::Status::kBytes) return received >= sent;
      received += part.size();
    }
  });
  EXPECT_EQ(received, sent);
}

TEST(Tcp, NoticesTheEnd) {
  Pair pair = Connect(kPort + 3);
  std::array<std::byte, 16> buffer{};
  EXPECT_EQ(pair.client.Receive(buffer).status,
            TcpConnection::Status::kNothing);
  pair.server.Close();
  EXPECT_TRUE(WaitFor([&] {
    return pair.client.Receive(buffer).status == TcpConnection::Status::kEnded;
  }));
}

TEST(Tcp, ConnectorNoticesThatNobodyListens) {
  TcpConnector connector(MakeAddress(kLocal, kPort + 4));
  connector.Start();
  EXPECT_TRUE(WaitFor(
      [&] { return connector.Poll() == TcpConnector::Result::kFailed; }));
}

}  // namespace
}  // namespace strikeline

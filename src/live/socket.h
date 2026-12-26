#ifndef STRIKELINE_LIVE_SOCKET_H_
#define STRIKELINE_LIVE_SOCKET_H_

#include <netinet/in.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "base/time.h"
#include "live/file.h"

// Sockets of the Linux kernel. None of them ever blocks. What sets them up
// throws std::system_error or std::invalid_argument; what runs afterwards does
// not throw.

namespace strikeline {

// `address` in the form "10.0.0.1".
[[nodiscard]] sockaddr_in MakeAddress(const std::string& address,
                                      std::uint16_t port);

// Sends packets to one address, which may be a multicast group.
class UdpSender {
 public:
  // `interface`: the local address from which packets leave.
  UdpSender(const std::string& interface, const sockaddr_in& target);

  // Returns false if the kernel did not take the packet.
  bool Send(std::span<const std::byte> packet) const;

 private:
  FileDescriptor socket_;
};

// Makes the network bring the packets of a multicast group to this machine, for
// as long as the result lives. Nothing arrives at the result itself.
[[nodiscard]] FileDescriptor JoinGroup(const std::string& interface,
                                       const sockaddr_in& group);

// Receives the packets that are sent to one port, of a multicast group if
// `address` is one.
class UdpReceiver {
 public:
  UdpReceiver(const std::string& interface, const sockaddr_in& address,
              TimeNs busy_poll);

  // Takes the oldest packet, if there is one. Its bytes stay valid until the
  // next call.
  std::optional<std::span<const std::byte>> Receive();

  // Packets that the kernel has dropped because its buffer was full, as of the
  // last packet received.
  [[nodiscard]] std::uint32_t dropped() const { return dropped_; }
  // What the kernel granted.
  [[nodiscard]] int buffer_size() const { return buffer_size_; }

 private:
  // More than a packet of the feed may have, so that the decoder notices a
  // longer one.
  static constexpr std::size_t kLargestPacket = 2'048;

  FileDescriptor socket_;
  std::array<std::byte, kLargestPacket> packet_{};
  std::uint32_t dropped_ = 0;
  int buffer_size_ = 0;
};

// One end of a TCP connection.
class TcpConnection {
 public:
  TcpConnection() = default;
  // Takes a connected socket.
  explicit TcpConnection(FileDescriptor socket);

  [[nodiscard]] bool is_open() const { return socket_.is_open(); }
  void Close() { socket_.Close(); }

  // Returns how many bytes the kernel has taken.
  std::size_t Send(std::span<const std::byte> bytes);

  enum class Status : std::uint8_t {
    kNothing,
    kBytes,
    kEnded,  // by the other side, or by an error
  };
  struct Received {
    Status status = Status::kNothing;
    std::span<const std::byte> bytes;  // in `buffer`
  };
  Received Receive(std::span<std::byte> buffer);

 private:
  FileDescriptor socket_;
};

// Tries to connect. After Start(), call Poll() until it does not return
// kWaiting.
class TcpConnector {
 public:
  explicit TcpConnector(const sockaddr_in& target) : target_(target) {}

  void Start();
  enum class Result : std::uint8_t { kWaiting, kConnected, kFailed };
  Result Poll();
  // After kConnected.
  [[nodiscard]] TcpConnection Take();

 private:
  sockaddr_in target_;
  FileDescriptor socket_;
};

// Accepts connections at one address.
class TcpListener {
 public:
  explicit TcpListener(const sockaddr_in& address);
  [[nodiscard]] std::optional<TcpConnection> Accept();

 private:
  FileDescriptor socket_;
};

// Binds the calling thread to a processor. Nothing happens for -1.
void BindToProcessor(std::int64_t cpu);

}  // namespace strikeline

#endif  // STRIKELINE_LIVE_SOCKET_H_

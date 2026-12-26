// The tool does not know which public header stands for each private one of the
// C library.
// NOLINTBEGIN(misc-include-cleaner)

#include "live/socket.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sched.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/uio.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>

#include "base/time.h"
#include "live/file.h"

namespace strikeline {
namespace {

FileDescriptor MakeSocket(int type) {
  FileDescriptor socket(
      ::socket(AF_INET, type | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
  if (!socket.is_open()) ThrowSystemError("cannot make a socket");
  return socket;
}

template <class T>
bool TrySetOption(const FileDescriptor& socket, int level, int option,
                  const T& value) {
  return setsockopt(socket.get(), level, option, &value, sizeof(value)) == 0;
}

template <class T>
void SetOption(const FileDescriptor& socket, int level, int option,
               const T& value, const std::string& name) {
  if (!TrySetOption(socket, level, option, value))
    ThrowSystemError("cannot set " + name);
}

// The interface of the socket functions, which takes any kind of address.
const sockaddr* Generic(const sockaddr_in& address) {
  return reinterpret_cast<const sockaddr*>(&address);
}

std::string Describe(const sockaddr_in& address) {
  std::array<char, INET_ADDRSTRLEN> text{};
  inet_ntop(AF_INET, &address.sin_addr, text.data(), text.size());
  return std::string(text.data()) + ":" +
         std::to_string(ntohs(address.sin_port));
}

void Bind(const FileDescriptor& socket, const sockaddr_in& address) {
  if (bind(socket.get(), Generic(address), sizeof(address)) != 0)
    ThrowSystemError("cannot bind " + Describe(address));
}

bool IsMulticast(const sockaddr_in& address) {
  return IN_MULTICAST(ntohl(address.sin_addr.s_addr));
}

void Join(const FileDescriptor& socket, const std::string& interface,
          const sockaddr_in& group) {
  const ip_mreq membership{.imr_multiaddr = group.sin_addr,
                           .imr_interface = MakeAddress(interface, 0).sin_addr};
  SetOption(socket, IPPROTO_IP, IP_ADD_MEMBERSHIP, membership,
            "the group " + Describe(group));
}

// As much as the kernel allows. A process with the right to do so may exceed
// the limit of the system.
int SetReceiveBuffer(const FileDescriptor& socket, int size) {
  if (!TrySetOption(socket, SOL_SOCKET, SO_RCVBUFFORCE, size))
    SetOption(socket, SOL_SOCKET, SO_RCVBUF, size, "the receive buffer");
  int granted = 0;
  socklen_t length = sizeof(granted);
  if (getsockopt(socket.get(), SOL_SOCKET, SO_RCVBUF, &granted, &length) != 0)
    ThrowSystemError("cannot read the size of the receive buffer");
  return granted / 2;  // the kernel doubles it for its own needs
}

}  // namespace

sockaddr_in MakeAddress(const std::string& address, std::uint16_t port) {
  sockaddr_in result{};
  result.sin_family = AF_INET;
  result.sin_port = htons(port);
  if (inet_pton(AF_INET, address.c_str(), &result.sin_addr) != 1)
    throw std::invalid_argument("not an IPv4 address: " + address);
  return result;
}

// UDP

UdpSender::UdpSender(const std::string& interface, const sockaddr_in& target)
    : socket_(MakeSocket(SOCK_DGRAM)) {
  const sockaddr_in local = MakeAddress(interface, 0);
  if (IsMulticast(target)) {
    SetOption(socket_, IPPROTO_IP, IP_MULTICAST_IF, local.sin_addr,
              "the interface for multicast");
  }
  Bind(socket_, local);
  if (connect(socket_.get(), Generic(target), sizeof(target)) != 0)
    ThrowSystemError("cannot send to " + Describe(target));
}

bool UdpSender::Send(std::span<const std::byte> packet) const {
  const auto send_once = [&] {
    return send(socket_.get(), packet.data(), packet.size(), 0);
  };
  ssize_t sent = send_once();
  // This is about an earlier packet: nobody was there to receive it.
  if (sent < 0 && errno == ECONNREFUSED) sent = send_once();
  return sent == static_cast<ssize_t>(packet.size());
}

FileDescriptor JoinGroup(const std::string& interface,
                         const sockaddr_in& group) {
  FileDescriptor socket = MakeSocket(SOCK_DGRAM);
  if (IsMulticast(group)) Join(socket, interface, group);
  return socket;
}

UdpReceiver::UdpReceiver(const std::string& interface,
                         const sockaddr_in& address, TimeNs busy_poll)
    : socket_(MakeSocket(SOCK_DGRAM)) {
  constexpr int kBuffer = 8 << 20;
  constexpr int kOn = 1;
  SetOption(socket_, SOL_SOCKET, SO_REUSEADDR, kOn, "SO_REUSEADDR");
  buffer_size_ = SetReceiveBuffer(socket_, kBuffer);
  SetOption(socket_, SOL_SOCKET, SO_RXQ_OVFL, kOn, "the count of drops");
  if (busy_poll > 0) {
    SetOption(socket_, SOL_SOCKET, SO_BUSY_POLL,
              static_cast<int>(busy_poll / kMicrosecond), "busy_poll");
  }
  Bind(socket_, address);
  if (IsMulticast(address)) Join(socket_, interface, address);
}

std::optional<std::span<const std::byte>> UdpReceiver::Receive() {
  iovec part{.iov_base = packet_.data(), .iov_len = packet_.size()};
  alignas(cmsghdr) std::array<std::byte, CMSG_SPACE(sizeof(std::uint32_t))>
      control{};
  msghdr message{};
  message.msg_iov = &part;
  message.msg_iovlen = 1;
  message.msg_control = control.data();
  message.msg_controllen = control.size();
  // An error is no different from an empty socket: the next call tries again.
  const ssize_t size = recvmsg(socket_.get(), &message, 0);
  if (size < 0) return std::nullopt;
  for (cmsghdr* item = CMSG_FIRSTHDR(&message); item != nullptr;
       item = CMSG_NXTHDR(&message, item)) {
    if (item->cmsg_level == SOL_SOCKET && item->cmsg_type == SO_RXQ_OVFL)
      std::memcpy(&dropped_, CMSG_DATA(item), sizeof(dropped_));
  }
  return std::span<const std::byte>(packet_).first(
      static_cast<std::size_t>(size));
}

// TCP

TcpConnection::TcpConnection(FileDescriptor socket)
    : socket_(std::move(socket)) {
  constexpr int kOn = 1;
  SetOption(socket_, IPPROTO_TCP, TCP_NODELAY, kOn, "TCP_NODELAY");
}

std::size_t TcpConnection::Send(std::span<const std::byte> bytes) {
  const ssize_t sent =
      send(socket_.get(), bytes.data(), bytes.size(), MSG_NOSIGNAL);
  return sent < 0 ? 0 : static_cast<std::size_t>(sent);
}

TcpConnection::Received TcpConnection::Receive(std::span<std::byte> buffer) {
  const ssize_t size = recv(socket_.get(), buffer.data(), buffer.size(), 0);
  if (size > 0) {
    return {.status = Status::kBytes,
            .bytes = buffer.first(static_cast<std::size_t>(size))};
  }
  if (size < 0 && (errno == EAGAIN || errno == EINTR)) return {};
  return {.status = Status::kEnded, .bytes = {}};
}

void TcpConnector::Start() {
  socket_ = MakeSocket(SOCK_STREAM);
  // Poll() learns the result, also of an attempt that has failed at once.
  if (connect(socket_.get(), Generic(target_), sizeof(target_)) != 0 &&
      errno != EINPROGRESS) {
    socket_.Close();
  }
}

TcpConnector::Result TcpConnector::Poll() {
  if (!socket_.is_open()) return Result::kFailed;
  pollfd state{.fd = socket_.get(), .events = POLLOUT, .revents = 0};
  if (poll(&state, 1, 0) <= 0) return Result::kWaiting;
  int error = 0;
  socklen_t length = sizeof(error);
  if (getsockopt(socket_.get(), SOL_SOCKET, SO_ERROR, &error, &length) != 0 ||
      error != 0) {
    socket_.Close();
    return Result::kFailed;
  }
  return Result::kConnected;
}

TcpConnection TcpConnector::Take() { return TcpConnection(std::move(socket_)); }

TcpListener::TcpListener(const sockaddr_in& address)
    : socket_(MakeSocket(SOCK_STREAM)) {
  constexpr int kOn = 1;
  constexpr int kWaiting = 16;  // connections
  // A new process may use the address of one that has just ended.
  SetOption(socket_, SOL_SOCKET, SO_REUSEADDR, kOn, "SO_REUSEADDR");
  Bind(socket_, address);
  if (listen(socket_.get(), kWaiting) != 0)
    ThrowSystemError("cannot listen at " + Describe(address));
}

std::optional<TcpConnection> TcpListener::Accept() {
  FileDescriptor socket(
      accept4(socket_.get(), nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC));
  if (!socket.is_open()) return std::nullopt;
  return TcpConnection(std::move(socket));
}

void BindToProcessor(std::int64_t cpu) {
  if (cpu < 0) return;
  cpu_set_t set;
  CPU_ZERO(&set);
  CPU_SET(static_cast<std::size_t>(cpu), &set);
  if (sched_setaffinity(0, sizeof(set), &set) != 0)
    ThrowSystemError("cannot use processor " + std::to_string(cpu));
}

}  // namespace strikeline

// NOLINTEND(misc-include-cleaner)

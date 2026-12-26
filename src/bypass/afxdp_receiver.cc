// The tool does not know which public header stands for each private one of the
// C library.
// NOLINTBEGIN(misc-include-cleaner)

#include "bypass/afxdp_receiver.h"

#include <arpa/inet.h>
#include <bpf/bpf.h>
#include <bpf/libbpf.h>
#include <ifaddrs.h>
#include <linux/ethtool.h>
#include <linux/if_link.h>
#include <linux/if_xdp.h>
#include <linux/sockios.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <xdp/xsk.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>

#include "bpf/feed_filter.h"
#include "bypass/ethernet.h"
#include "feed_filter_object.h"
#include "journal/records.h"
#include "live/live_config.h"
#include "live/socket.h"
#include "protocol/feed_messages.h"

namespace strikeline {
namespace {

// Both libraries return negative error numbers.
void Require(int result, const std::string& what) {
  if (result < 0)
    throw std::system_error(-result, std::generic_category(), "cannot " + what);
}

// The list has the label of the address in place of the name, for example
// "eth0:1".
std::string NameOf(const char* label) {
  std::array<char, IF_NAMESIZE> name{};
  if (if_indextoname(if_nametoindex(label), name.data()) == nullptr)
    Require(-errno, "find the network interface " + std::string(label));
  return name.data();
}

std::string NameOfInterface(const std::string& address) {
  const in_addr wanted = MakeAddress(address, 0).sin_addr;
  ifaddrs* list = nullptr;
  if (getifaddrs(&list) != 0) Require(-errno, "list the network interfaces");
  const std::unique_ptr<ifaddrs, decltype(&freeifaddrs)> owner(list,
                                                               &freeifaddrs);
  for (const ifaddrs* item = list; item != nullptr; item = item->ifa_next) {
    if (item->ifa_addr == nullptr || item->ifa_addr->sa_family != AF_INET)
      continue;
    sockaddr_in found{};
    std::memcpy(&found, item->ifa_addr, sizeof(found));
    if (found.sin_addr.s_addr == wanted.s_addr) return NameOf(item->ifa_name);
  }
  throw std::runtime_error("no network interface has the address " + address);
}

template <class T>
T OptionOf(const xsk_socket* socket, int option) {
  T value{};
  socklen_t size = sizeof(value);
  if (getsockopt(xsk_socket__fd(socket), SOL_XDP, option, &value, &size) != 0)
    Require(-errno, "read the state of the socket");
  return value;
}

FeedFilterCounters CountersOf(int map, std::uint32_t queue) {
  FeedFilterCounters counters{};
  Require(bpf_map_lookup_elem(map, &queue, &counters),
          "read the counters of the filter");
  return counters;
}

}  // namespace

std::unique_ptr<AfXdpReceiver> AfXdpReceiver::Open(const LiveConfig& live) {
  using Clock = std::chrono::steady_clock;
  const auto limit = Clock::now() + std::chrono::seconds{2};
  while (true) {
    try {
      return std::unique_ptr<AfXdpReceiver>(new AfXdpReceiver(live));
    } catch (const std::system_error& error) {
      if (error.code() != std::errc::device_or_resource_busy ||
          Clock::now() > limit) {
        throw;
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds{10});
  }
}

AfXdpReceiver::AfXdpReceiver(const LiveConfig& live)
    : interface_(NameOfInterface(live.interface)),
      first_port_(PortOf(live, Product::kFuture, FeedStream::kLineA)),
      membership_(JoinGroup(live.interface,
                            MakeAddress(live.feed_address, first_port_))),
      memory_(kFrames) {
  OpenSocket(live.bind_mode);
  LoadFilter(live);
  AttachFilter();
  CheckQueues();
  // From here on, the filter redirects packets.
  Require(xsk_socket__update_xskmap(socket_.get(), MapNamed("sockets")),
          "tell the filter about the socket");
}

void AfXdpReceiver::OpenSocket(const std::string& bind_mode) {
  xsk_umem_config memory_config{};
  memory_config.fill_size = kRingSize;
  memory_config.comp_size = XSK_RING_CONS__DEFAULT_NUM_DESCS;
  memory_config.frame_size = kFrameSize;
  xsk_umem* umem = nullptr;
  Require(xsk_umem__create(&umem, memory_.data(), memory_.size() * kFrameSize,
                           &free_, &completed_, &memory_config),
          "share memory with the kernel");
  umem_.reset(umem);

  std::uint32_t place = 0;
  SL_CHECK(xsk_ring_prod__reserve(&free_, kFrames, &place) == kFrames);
  for (std::uint32_t i = 0; i < kFrames; ++i)
    *xsk_ring_prod__fill_addr(&free_, place + i) = i * kFrameSize;
  xsk_ring_prod__submit(&free_, kFrames);

  xsk_socket_config config{};
  config.rx_size = kRingSize;
  config.libxdp_flags = XSK_LIBXDP_FLAGS__INHIBIT_PROG_LOAD;
  if (bind_mode == "copy") config.bind_flags = XDP_COPY;
  if (bind_mode == "zerocopy") config.bind_flags = XDP_ZEROCOPY;
  xsk_socket* socket = nullptr;
  Require(xsk_socket__create(&socket, interface_.c_str(), /*queue_id=*/0,
                             umem_.get(), &filled_, nullptr, &config),
          "bind an AF_XDP socket to " + interface_ + " in mode " + bind_mode);
  socket_.reset(socket);
  const auto options = OptionOf<xdp_options>(socket, XDP_OPTIONS);
  kind_ = (options.flags & XDP_OPTIONS_ZEROCOPY) != 0
              ? ReceiverKind::kAfXdpZeroCopy
              : ReceiverKind::kAfXdpCopy;
}

void AfXdpReceiver::LoadFilter(const LiveConfig& live) {
  bpf_object_open_opts options{};
  options.sz = sizeof(options);
  options.object_name = "feed_filter";
  filter_.reset(bpf_object__open_mem(kFeedFilterObject.data(),
                                     kFeedFilterObject.size(), &options));
  if (!filter_) Require(-errno, "read the filter");
  const FeedFilterSettings settings{
      .address = MakeAddress(live.feed_address, 0).sin_addr.s_addr,
      .first_port = first_port_,
      .port_count = kFeedStreamCount};
  Require(bpf_map__set_initial_value(
              bpf_object__find_map_by_name(filter_.get(), ".rodata"), &settings,
              sizeof(settings)),
          "set the ports of the filter");
  Require(bpf_object__load(filter_.get()), "load the filter into the kernel");
}

void AfXdpReceiver::AttachFilter() {
  const int interface = static_cast<int>(if_nametoindex(interface_.c_str()));
  link_.reset(bpf_program__attach_xdp(
      bpf_object__find_program_by_name(filter_.get(), "feed_filter"),
      interface));
  if (!link_) Require(-errno, "attach the filter to " + interface_);
  bpf_xdp_query_opts query{};
  query.sz = sizeof(query);
  Require(bpf_xdp_query(interface, /*flags=*/0, &query),
          "find the filter of " + interface_);
  if (query.attach_mode == XDP_ATTACHED_SKB)
    kind_ = ReceiverKind::kAfXdpGeneric;
}

// How many receive queues the network card uses, or 0 if its driver does not
// say.
std::uint32_t AfXdpReceiver::CountQueues() const {
  ethtool_channels channels{};
  channels.cmd = ETHTOOL_GCHANNELS;
  ifreq request{};
  interface_.copy(request.ifr_name, IF_NAMESIZE - 1);
  request.ifr_data = reinterpret_cast<char*>(&channels);
  if (ioctl(membership_.get(), SIOCETHTOOL, &request) != 0) return 0;
  return channels.rx_count + channels.combined_count;
}

// A network card with several queues may bring the feed to any of them, but the
// socket belongs to the first one. Without this check, the market maker would
// miss packets.
void AfXdpReceiver::CheckQueues() const {
  if (CountQueues() == 1) return;
  std::this_thread::sleep_for(std::chrono::seconds{1});
  const int counters = MapNamed("counters");
  for (std::uint32_t queue = 1; queue < FEED_FILTER_QUEUES; ++queue) {
    if (CountersOf(counters, queue).early == 0) continue;
    throw std::runtime_error("queue " + std::to_string(queue) + " of " +
                             interface_ +
                             " receives packets of the feed, but all must go "
                             "to queue 0: use scripts/steer_feed.sh");
  }
  if (CountersOf(counters, 0).early == 0) {
    throw std::runtime_error("no packet of the feed has arrived at " +
                             interface_ +
                             " within 1 s, so nobody knows "
                             "whether its queue 0 gets them");
  }
}

int AfXdpReceiver::MapNamed(const char* name) const {
  return bpf_object__find_map_fd_by_name(filter_.get(), name);
}

void AfXdpReceiver::Reject(FrameStatus status) {
  constexpr std::uint64_t kFirst = 100;
  ++rejected_;
  if (status != FrameStatus::kBadChecksum) return;
  ++bad_checksums_;
  if (received_ + rejected_ > kFirst || bad_checksums_ <= kFirst / 2) return;
  throw std::runtime_error(
      "most packets of the feed have wrong checksums. If the sender is on this "
      "machine, its virtual network interface leaves them to a card that does "
      "not exist. Turn off transmit offload there, with \"ethtool -K INTERFACE "
      "tx off\". The loopback interface does not allow that, so AF_XDP does "
      "not "
      "work there");
}

std::string AfXdpReceiver::Describe() const {
  const bool copies = kind_ != ReceiverKind::kAfXdpZeroCopy;
  const bool is_in_driver = kind_ != ReceiverKind::kAfXdpGeneric;
  return "AF_XDP on queue 0 of " + interface_ + ", " +
         (copies ? "with a copy" : "without a copy") + ", filter in the " +
         (is_in_driver ? "driver" : "kernel, because the driver has no XDP");
}

FeedReceived AfXdpReceiver::Finish() {
  Require(bpf_link__detach(link_.get()), "detach the filter");
  // Another processor may still be working on the last packets.
  std::this_thread::sleep_for(std::chrono::milliseconds{10});
  const std::uint64_t received = received_;
  while (Poll([](FeedStream, std::span<const std::byte>) {}) > 0) {
  }
  std::uint64_t seen = 0;
  for (std::uint32_t queue = 0; queue < FEED_FILTER_QUEUES; ++queue)
    seen += CountersOf(MapNamed("counters"), queue).seen;
  const auto statistics =
      OptionOf<xdp_statistics>(socket_.get(), XDP_STATISTICS);
  return {.receiver = static_cast<std::uint64_t>(kind_),
          .seen = seen,
          .received = received,
          .rejected = rejected_,
          .unread = received_ - received,
          .dropped = statistics.rx_dropped + statistics.rx_ring_full};
}

}  // namespace strikeline

// NOLINTEND(misc-include-cleaner)

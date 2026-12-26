#ifndef STRIKELINE_BYPASS_AFXDP_RECEIVER_H_
#define STRIKELINE_BYPASS_AFXDP_RECEIVER_H_

#include <bpf/libbpf.h>
#include <linux/if_xdp.h>
#include <xdp/xsk.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "base/check.h"
#include "bypass/ethernet.h"
#include "journal/records.h"
#include "live/file.h"
#include "live/live_config.h"
#include "protocol/feed_messages.h"

namespace strikeline {

// Receives the future's feed through AF_XDP, which bypasses the kernel's
// network stack. A filter in the network driver (bpf/feed_filter.bpf.c) sends
// the packets of the three streams to memory that this process shares with the
// kernel. Two rings say who owns which part of it, a frame. A third one is for
// sending and stays empty.
//
// Needs root. What sets it up throws std::system_error or std::runtime_error.
class AfXdpReceiver {
 public:
  // After another receiver has ended, the kernel may need some time until the
  // network interface is free. Tries again for up to 2 s.
  [[nodiscard]] static std::unique_ptr<AfXdpReceiver> Open(
      const LiveConfig& live);

  // libxdp keeps pointers to the rings.
  AfXdpReceiver(const AfXdpReceiver&) = delete;
  AfXdpReceiver& operator=(const AfXdpReceiver&) = delete;
  ~AfXdpReceiver() = default;

  // Calls handler(stream, packet) for at most as many packets as there are
  // streams. Returns how many it has taken from the kernel. A packet stays
  // valid until the handler returns. Throws std::runtime_error if most of the
  // first packets have wrong checksums, because then this can never work.
  template <class Handler>
  int Poll(Handler&& handler);

  // For people.
  [[nodiscard]] std::string Describe() const;

  // Gives the packets back to the kernel's network stack. Call it last.
  FeedReceived Finish();

 private:
  struct CloseObject {
    void operator()(bpf_object* object) const { bpf_object__close(object); }
  };
  struct DestroyLink {
    void operator()(bpf_link* link) const { bpf_link__destroy(link); }
  };
  struct DeleteUmem {
    void operator()(xsk_umem* umem) const { xsk_umem__delete(umem); }
  };
  struct DeleteSocket {
    void operator()(xsk_socket* socket) const { xsk_socket__delete(socket); }
  };
  // The memory must begin at a page of the kernel. With pages of more than
  // 4,096 bytes, which x86-64 does not have, Open fails.
  static constexpr std::size_t kFrameSize = 4'096;
  struct alignas(kFrameSize) Frame {
    std::array<std::byte, kFrameSize> bytes;
  };
  static constexpr std::uint32_t kFrames = 4'096;
  // Twice as many places as frames. The kernel announces a packet before it
  // frees the place from which it took the frame, so with fewer places a ring
  // could be full for a moment.
  static constexpr std::uint32_t kRingSize = 2 * kFrames;

  explicit AfXdpReceiver(const LiveConfig& live);
  void OpenSocket(const std::string& bind_mode);
  void LoadFilter(const LiveConfig& live);
  void AttachFilter();
  [[nodiscard]] std::uint32_t CountQueues() const;
  void CheckQueues() const;
  [[nodiscard]] int MapNamed(const char* name) const;
  void Reject(FrameStatus status);

  std::string interface_;  // its name
  std::uint16_t first_port_;
  FileDescriptor membership_;
  // In this order, because each uses those before it.
  std::vector<Frame> memory_;
  xsk_ring_prod free_{};       // frames for the kernel to fill
  xsk_ring_cons completed_{};  // for sending
  xsk_ring_cons filled_{};
  std::unique_ptr<xsk_umem, DeleteUmem> umem_;
  std::unique_ptr<xsk_socket, DeleteSocket> socket_;
  std::unique_ptr<bpf_object, CloseObject> filter_;
  // The kernel removes the filter from the interface when this is closed, also
  // if the process is killed.
  std::unique_ptr<bpf_link, DestroyLink> link_;

  ReceiverKind kind_{};
  std::uint64_t received_ = 0;
  std::uint64_t rejected_ = 0;
  std::uint64_t bad_checksums_ = 0;  // of these
};

// Implementation details below.

template <class Handler>
int AfXdpReceiver::Poll(Handler&& handler) {
  std::uint32_t first = 0;
  const std::uint32_t count =
      xsk_ring_cons__peek(&filled_, kFeedStreamCount, &first);
  if (count == 0) return 0;
  const auto memory = std::as_bytes(std::span(memory_));
  std::uint32_t place = 0;
  SL_CHECK(xsk_ring_prod__reserve(&free_, count, &place) == count);
  for (std::uint32_t i = 0; i < count; ++i) {
    const xdp_desc& frame = *xsk_ring_cons__rx_desc(&filled_, first + i);
    const UdpFrame packet = ReadUdpFrame(memory.subspan(frame.addr, frame.len));
    const int stream = packet.port - first_port_;
    if (packet.status == FrameStatus::kGood && stream >= 0 &&
        stream < static_cast<int>(kFeedStreamCount)) [[likely]] {
      ++received_;
      handler(static_cast<FeedStream>(stream), packet.payload);
    } else {
      Reject(packet.status);
    }
    // The kernel finds the start of the frame from any address in it.
    *xsk_ring_prod__fill_addr(&free_, place + i) = frame.addr;
  }
  xsk_ring_prod__submit(&free_, count);
  xsk_ring_cons__release(&filled_, count);
  return static_cast<int>(count);
}

}  // namespace strikeline

#endif  // STRIKELINE_BYPASS_AFXDP_RECEIVER_H_

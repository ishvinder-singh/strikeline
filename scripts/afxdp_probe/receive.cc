// Receives <count> UDP packets through AF_XDP on <interface>, or fails after 10
// seconds.
#include <bpf/bpf.h>
#include <bpf/libbpf.h>
#include <linux/if_link.h>
#include <linux/if_xdp.h>
#include <net/if.h>
#include <sys/mman.h>
#include <xdp/xsk.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

constexpr std::uint32_t kFrames = 4096;
constexpr std::uint32_t kFrameSize = XSK_UMEM__DEFAULT_FRAME_SIZE;

void Require(bool ok, const char* step, int error) {
  if (ok) return;
  std::fprintf(stderr, "%s failed: %s\n", step,
               std::strerror(error < 0 ? -error : error));
  std::exit(1);
}

}  // namespace

int main(int argc, char** argv) {
  Require(argc == 4, "usage: receive <interface> <filter.bpf.o> <count>",
          EINVAL);
  const auto interface = static_cast<int>(if_nametoindex(argv[1]));
  const int wanted = std::atoi(argv[3]);

  bpf_object* object = bpf_object__open_file(argv[2], nullptr);
  Require(object != nullptr, "open filter", errno);
  int error = bpf_object__load(object);
  Require(error == 0, "load filter", error);
  // The kernel detaches the filter when this process ends, because it holds the
  // only reference to the link.
  const bpf_link* link = bpf_program__attach_xdp(
      bpf_object__find_program_by_name(object, "filter"), interface);
  Require(link != nullptr, "attach filter", errno);

  void* memory =
      mmap(nullptr, std::size_t{kFrames} * kFrameSize, PROT_READ | PROT_WRITE,
           MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  Require(memory != MAP_FAILED, "mmap", errno);
  xsk_ring_prod fill{};
  xsk_ring_cons completion{};
  xsk_umem* umem = nullptr;
  error = xsk_umem__create(&umem, memory, std::uint64_t{kFrames} * kFrameSize,
                           &fill, &completion, nullptr);
  Require(error == 0, "register memory", error);

  xsk_socket_config config{};
  config.rx_size = XSK_RING_CONS__DEFAULT_NUM_DESCS;
  config.libxdp_flags = XSK_LIBXDP_FLAGS__INHIBIT_PROG_LOAD;
  config.bind_flags = XDP_COPY;
  xsk_ring_cons received{};
  xsk_socket* socket = nullptr;
  error = xsk_socket__create(&socket, argv[1], 0, umem, &received, nullptr,
                             &config);
  Require(error == 0, "bind socket", error);
  const std::uint32_t queue = 0;
  const int descriptor = xsk_socket__fd(socket);
  error =
      bpf_map_update_elem(bpf_object__find_map_fd_by_name(object, "sockets"),
                          &queue, &descriptor, BPF_ANY);
  Require(error == 0, "register socket", error);

  constexpr std::uint32_t kFilled = XSK_RING_PROD__DEFAULT_NUM_DESCS;
  std::uint32_t slot = 0;
  Require(xsk_ring_prod__reserve(&fill, kFilled, &slot) == kFilled, "fill ring",
          ENOBUFS);
  for (std::uint32_t i = 0; i < kFilled; ++i)
    *xsk_ring_prod__fill_addr(&fill, slot + i) = std::uint64_t{i} * kFrameSize;
  xsk_ring_prod__submit(&fill, kFilled);
  std::puts("ready");
  std::fflush(stdout);

  int count = 0;
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (count < wanted && std::chrono::steady_clock::now() < deadline) {
    std::uint32_t first = 0;
    const std::uint32_t batch = xsk_ring_cons__peek(&received, 64, &first);
    if (batch == 0) continue;
    while (xsk_ring_prod__reserve(&fill, batch, &slot) != batch) {
    }
    for (std::uint32_t i = 0; i < batch; ++i) {
      const std::uint64_t address =
          xsk_ring_cons__rx_desc(&received, first + i)->addr;
      *xsk_ring_prod__fill_addr(&fill, slot + i) =
          address & ~std::uint64_t{kFrameSize - 1};
    }
    xsk_ring_prod__submit(&fill, batch);
    xsk_ring_cons__release(&received, batch);
    count += static_cast<int>(batch);
  }
  std::printf("received %d of %d\n", count, wanted);
  return count == wanted ? 0 : 1;
}

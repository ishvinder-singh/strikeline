// The kernel runs this program for each packet that a network interface
// receives, before its own network stack. Packets of the feed on queue 0 go to
// the market maker's AF_XDP socket, and all others to the kernel.

#include "feed_filter.h"

#include <bpf/bpf_endian.h>
#include <bpf/bpf_helpers.h>
#include <linux/bpf.h>
#include <linux/if_ether.h>
#include <linux/in.h>
#include <linux/ip.h>
#include <linux/udp.h>

const volatile struct FeedFilterSettings settings;

struct {
  __uint(type, BPF_MAP_TYPE_XSKMAP);
  __uint(max_entries, 1);
  __type(key, __u32);
  __type(value, __u32);
} sockets SEC(".maps");

struct {
  __uint(type, BPF_MAP_TYPE_ARRAY);
  __uint(max_entries, FEED_FILTER_QUEUES);
  __type(key, __u32);
  __type(value, struct FeedFilterCounters);
} counters SEC(".maps");

static __always_inline int IsOfFeed(const struct xdp_md* context) {
  const void* end = (const void*)(long)context->data_end;
  const struct ethhdr* ethernet = (const void*)(long)context->data;
  const struct iphdr* ip = (const void*)(ethernet + 1);
  const struct udphdr* udp = (const void*)(ip + 1);
  if ((const void*)(udp + 1) > end) return 0;
  const __u16 fragment_bits = 0x3fff;
  if (ethernet->h_proto != bpf_htons(ETH_P_IP) || ip->version != 4 ||
      ip->ihl != 5 || ip->protocol != IPPROTO_UDP ||
      (ip->frag_off & bpf_htons(fragment_bits)) != 0 ||
      ip->daddr != settings.address) {
    return 0;
  }
  const __u32 port = bpf_ntohs(udp->dest);
  return port >= settings.first_port &&
         port < (__u32)settings.first_port + settings.port_count;
}

SEC("xdp")
int feed_filter(struct xdp_md* context) {
  if (!IsOfFeed(context)) return XDP_PASS;
  const __u32 queue = context->rx_queue_index;
  const __u32 last = FEED_FILTER_QUEUES - 1;
  const __u32 key = queue < last ? queue : last;
  struct FeedFilterCounters* counter = bpf_map_lookup_elem(&counters, &key);
  if (counter == 0) return XDP_PASS;  // impossible, but the kernel asks for it
  // Several processors may handle packets of one queue, so the additions are
  // atomic.
  const __u32 first = 0;
  if (bpf_map_lookup_elem(&sockets, &first) == 0) {
    __sync_fetch_and_add(&counter->early, 1);
    return XDP_PASS;
  }
  __sync_fetch_and_add(&counter->seen, 1);
  // XDP_PASS if this is another queue than that of the socket.
  return bpf_redirect_map(&sockets, queue, XDP_PASS);
}

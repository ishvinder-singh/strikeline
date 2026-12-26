#ifndef STRIKELINE_BPF_FEED_FILTER_H_
#define STRIKELINE_BPF_FEED_FILTER_H_

// What the filter in the kernel and the market maker share. The filter is a C
// program.

#include <linux/types.h>

// The packets of the feed that the filter looks for. Set before it is loaded.
struct FeedFilterSettings {
  __be32 address;  // where they go
  __u16 first_port;
  __u16 port_count;
};

// For each receive queue of the network card. The last one also counts for all
// queues after it.
struct FeedFilterCounters {
  // Packets of the feed before there was a socket, and since then.
  __u64 early;
  __u64 seen;
};
#define FEED_FILTER_QUEUES 64

#endif  // STRIKELINE_BPF_FEED_FILTER_H_

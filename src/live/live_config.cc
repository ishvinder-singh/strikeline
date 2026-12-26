#include "live/live_config.h"

#include <cstdint>
#include <set>
#include <string>

#include "base/config.h"
#include "base/time.h"
#include "protocol/feed_messages.h"

namespace strikeline {

void AddLiveKeys(Config& config, LiveConfig& live) {
  constexpr const char* kLive = "live";
  constexpr std::int64_t kLastPort = 65'535;
  constexpr std::int64_t kLastCpu = 1'023;
  config.AddText(kLive, "interface", &live.interface);
  config.AddText(kLive, "feed_address", &live.feed_address);
  config.AddInteger(
      kLive, "feed_port", &live.feed_port, 1,
      kLastPort + 1 - 2 * static_cast<std::int64_t>(kFeedStreamCount));
  config.AddText(kLive, "order_address", &live.order_address);
  config.AddInteger(kLive, "order_port", &live.order_port, 1, kLastPort);
  config.AddInteger(kLive, "cpu_hot", &live.cpu_hot, -1, kLastCpu);
  config.AddInteger(kLive, "cpu_fit", &live.cpu_fit, -1, kLastCpu);
  config.AddInteger(kLive, "cpu_record", &live.cpu_record, -1, kLastCpu);
  config.AddInteger(kLive, "cpu_world", &live.cpu_world, -1, kLastCpu);
  config.AddChoice(kLive, "receiver", &live.receiver, {"kernel", "afxdp"});
  config.AddChoice(kLive, "bind_mode", &live.bind_mode,
                   {"auto", "copy", "zerocopy"});
  config.AddTime(kLive, "busy_poll", &live.busy_poll, 0, kMillisecond);
  config.AddPath(kLive, "journal", &live.journal);
  config.AddPath(kLive, "wire_log", &live.wire_log);
  config.AddPath(kLive, "fit_log", &live.fit_log);
  config.AddPath(kLive, "state_file", &live.state_file);
}

std::string CheckLiveConfig(const LiveConfig& live) {
  if (live.interface.empty() || live.feed_address.empty() ||
      live.order_address.empty() || live.feed_port == 0 ||
      live.order_port == 0) {
    return "[live] needs interface, feed_address, feed_port, order_address "
           "and order_port";
  }
  const std::set<std::int64_t> cpus = {live.cpu_hot, live.cpu_fit,
                                       live.cpu_record, live.cpu_world};
  if (cpus.size() != 4 && cpus != std::set<std::int64_t>{-1})
    return "cpu_hot, cpu_fit, cpu_record and cpu_world must be different";
  if (cpus.size() == 4 && cpus.contains(-1))
    return "cpu_hot, cpu_fit, cpu_record and cpu_world belong together";
  return {};
}

}  // namespace strikeline

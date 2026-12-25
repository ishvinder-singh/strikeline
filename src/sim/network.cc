#include "sim/network.h"

#include <algorithm>
#include <cstdint>
#include <utility>

#include "base/random.h"
#include "base/time.h"
#include "base/types.h"
#include "protocol/feed_messages.h"
#include "sim/faults.h"
#include "sim/sim_config.h"

namespace strikeline {
namespace {

constexpr std::uint32_t kNetworkNumbers = 101;  // a component of Random

}  // namespace

Network::Network(const SimConfig& config) {
  std::uint32_t number = 0;
  const auto make_link = [&](TimeNs delay) {
    return Link{.delay = delay,
                .mean_jitter = config.delay_jitter,
                .jitter = Random(static_cast<std::uint64_t>(config.world.seed),
                                 kNetworkNumbers, number++)};
  };
  for (const Product channel : {Product::kFuture, Product::kOptions}) {
    for (const FeedStream stream :
         {FeedStream::kLineA, FeedStream::kLineB, FeedStream::kSnapshot}) {
      streams_[IndexOf(channel, stream)] =
          make_link(stream == FeedStream::kLineB ? config.delay_line_b
                                                 : config.delay_line_a);
    }
  }
  to_exchange_ = make_link(config.delay_tcp);
  to_client_ = make_link(config.delay_tcp);
}

TimeNs Network::Link::Arrival(TimeNs now) {
  const double extra = jitter.Exponential(static_cast<double>(mean_jitter));
  last_arrival = std::max(
      {last_arrival, stalled_until, now + delay + static_cast<TimeNs>(extra)});
  return last_arrival;
}

void Network::Begin(const Fault& fault) {
  if (fault.type == FaultType::kStall) {
    for (Link* link : {&to_exchange_, &to_client_}) {
      link->stalled_until =
          std::max(link->stalled_until, fault.start + fault.duration);
    }
    last_harm_ = std::max(last_harm_, fault.start + fault.duration);
    return;
  }
  for (const Product channel : {Product::kFuture, Product::kOptions}) {
    if (fault.type == FaultType::kLostSnapshots)
      losses_[IndexOf(channel, FeedStream::kSnapshot)].lost += fault.count;
    for (const FeedStream line : {FeedStream::kLineA, FeedStream::kLineB}) {
      if (!(line == FeedStream::kLineA ? fault.line_a : fault.line_b)) continue;
      Loss& loss = losses_[IndexOf(channel, line)];
      switch (fault.type) {
        case FaultType::kLostPacket:
        case FaultType::kLostOnBoth:
        case FaultType::kBurst:
          loss.next_lost += fault.count;
          break;
        case FaultType::kRepeatOrDelay:
          loss.next_copies += fault.count;
          loss.next_delay += fault.duration;
          break;
        case FaultType::kDeadLine:
        case FaultType::kDeadLines:
          loss.dead_until =
              std::max(loss.dead_until, fault.start + fault.duration);
          break;
        default:
          break;
      }
    }
  }
}

Network::Delivery Network::SendPacket(TimeNs now, Product channel,
                                      FeedStream stream, PacketKind kind) {
  // Draws for lost packets too, so that a fault does not change the delays of
  // all others.
  Delivery delivery{.copies = 1,
                    .time = streams_[IndexOf(channel, stream)].Arrival(now)};
  Loss& loss = losses_[IndexOf(channel, stream)];
  if (kind == PacketKind::kIncremental) {
    loss.lost += std::exchange(loss.next_lost, 0);
    if (loss.next_copies > 0 || loss.next_delay > 0) {
      delivery.copies += static_cast<int>(std::exchange(loss.next_copies, 0));
      delivery.time += std::exchange(loss.next_delay, 0);
      last_harm_ = std::max(last_harm_, delivery.time);
    }
  }
  if (now < loss.dead_until) delivery.copies = 0;
  if (loss.lost > 0) {
    --loss.lost;
    delivery.copies = 0;
  }
  if (delivery.copies == 0) last_harm_ = std::max(last_harm_, now);
  return delivery;
}

}  // namespace strikeline

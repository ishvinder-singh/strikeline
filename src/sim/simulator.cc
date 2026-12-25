#include "sim/simulator.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "base/config.h"
#include "base/time.h"
#include "base/types.h"
#include "exchange/exchange.h"
#include "exchange/exchange_config.h"
#include "journal/journal.h"
#include "journal/records.h"
#include "protocol/feed_messages.h"
#include "protocol/order_messages.h"
#include "protocol/wire.h"
#include "sim/faults.h"
#include "sim/invariants.h"
#include "sim/network.h"
#include "sim/sim_client.h"
#include "sim/sim_config.h"
#include "world/script.h"
#include "world/world.h"
#include "world/world_config.h"

namespace strikeline {
namespace {

// The client connects again after this time.
constexpr TimeNs kReconnectDelay = 100 * kMillisecond;
// Requests between two comparisons with the second exchange.
constexpr std::uint64_t kComparisonInterval = 50;

// The latest time at which a fault can still lose something.
TimeNs EndOf(const Fault& fault, const WorldConfig& world) {
  TimeNs packet_interval = 0;
  if (fault.type == FaultType::kLostSnapshots) {
    packet_interval = std::max(world.snapshot_interval_future,
                               world.snapshot_interval_options);
  } else if (fault.type != FaultType::kCut) {
    packet_interval = world.heartbeat_interval;
  }
  return fault.start + fault.duration + fault.count * packet_interval;
}

}  // namespace

std::string DescribeInput(const SimInput& input) {
  SimConfig sim = input.config;
  Config config;
  AddSimKeys(config, sim);
  std::string text = config.Write();
  for (const Fault& fault : input.faults)
    text += "# fault: " + Describe(fault) + "\n";
  if (input.script.moves) {
    for (const ScriptedMove& move : *input.script.moves)
      text += "# move: " + Describe(move) + "\n";
  }
  if (input.script.trades) {
    for (const ScriptedTrade& trade : *input.script.trades)
      text += "# trade: " + Describe(trade) + "\n";
  }
  return text;
}

Simulator::Simulator(const SimInput& input, SimClient& client,
                     BookOracle* oracle)
    : input_(input),
      client_(client),
      oracle_(oracle),
      journal_(Program::kSim,
               static_cast<std::uint64_t>(input.config.world.seed),
               input.commit, DescribeInput(input)),
      invariants_(MakeExchangeConfig(input.config.world), oracle,
                  kComparisonInterval),
      network_(input.config),
      world_(input.config.world, input.script, now_, oracle) {
  for (std::size_t i = 0; i < input_.faults.size(); ++i) {
    Push({.time = input_.faults[i].start,
          .type = EventType::kFault,
          .fault = i});
  }
  // After the faults, so that these can hit the first packets.
  Push({.type = EventType::kStart});
  if (client_.wants_connection()) Push({.type = EventType::kConnect});
}

void Simulator::Run() {
  while (!violation()) {
    const TimeNs event = events_.empty() ? kNever : events_.top().time;
    const NextWork next = current_work_ == Work::kNone
                              ? FindWork()
                              : NextWork{work_end_, current_work_};
    const TimeNs exchange_timer = world_.exchange().NextTimer();
    const TimeNs client_timer = client_.NextTimer();
    // At the same time, the first in this list comes first.
    const TimeNs time =
        std::min({event, next.start, exchange_timer, client_timer});
    if (time > input_.config.world.duration) break;
    now_ = time;
    if (event == time) {
      const Event top = events_.top();
      events_.pop();
      OnEvent(top);
    } else if (next.start == time) {
      if (current_work_ == Work::kNone && TakesTime(next.work)) {
        current_work_ = next.work;
        work_end_ = now_ + input_.config.world.exchange_cost;
      } else {
        current_work_ = Work::kNone;
        DoWork(next.work);
        invariants_.OnExchangeIdle(now_, world_.exchange());
      }
    } else if (exchange_timer == time) {
      world_.exchange().OnTimer(now_, *this);
    } else {
      client_.OnTimer(now_, *this);
    }
  }
  if (!violation()) now_ = input_.config.world.duration;
  if (HadTimeToRecover()) invariants_.OnRecoveryTime(now_, client_);
  invariants_.OnEnd(now_, world_.exchange());
}

bool Simulator::HadTimeToRecover() const {
  const SimConfig& config = input_.config;
  const TimeNs snapshots_future = config.world.snapshot_interval_future;
  const TimeNs snapshots_options = config.world.snapshot_interval_options;
  // Without snapshots, a gap may never close.
  if (snapshots_future == 0 || snapshots_options == 0) return false;
  // Hardly any random delay is 20 times as long as their mean.
  const TimeNs needed = 3 * kSecond +
                        2 * std::max(snapshots_future, snapshots_options) +
                        std::max(config.delay_line_a, config.delay_line_b) +
                        20 * config.delay_jitter;
  TimeNs last_end = 0;
  for (const Fault& fault : input_.faults)
    last_end = std::max(last_end, EndOf(fault, config.world));
  return last_end + needed <= now_;
}

// Events

void Simulator::Push(Event event) {
  event.number = events_pushed_++;
  events_.push(event);
}

std::size_t Simulator::StoreBytes(std::span<const std::byte> bytes) {
  if (free_buffers_.empty()) {
    free_buffers_.push_back(buffers_.size());
    buffers_.emplace_back();
  }
  const std::size_t index = free_buffers_.back();
  free_buffers_.pop_back();
  buffers_[index].assign(bytes.begin(), bytes.end());
  return index;
}

void Simulator::OnEvent(const Event& event) {
  switch (event.type) {
    case EventType::kFault:
      OnFault(input_.faults[event.fault]);
      break;
    case EventType::kStart:
      world_.Start(now_, *this);
      break;
    case EventType::kConnect:
      Connect();
      break;
    case EventType::kPacket:
      client_.OnFeedPacket(now_, event.channel, event.stream,
                           buffers_[event.buffer], *this);
      invariants_.OnDelivery(event.channel,
                             Load<PacketHeader>(buffers_[event.buffer]));
      free_buffers_.push_back(event.buffer);
      CheckClientBook(event.channel);
      break;
    case EventType::kClientBytes:
      if (connections_[event.connection].client_open)
        client_.OnOrderBytes(now_, buffers_[event.buffer], *this);
      free_buffers_.push_back(event.buffer);
      break;
    case EventType::kClientEnd:
      OnClientEnd(event.connection);
      break;
    default:
      arrivals_.push_back(event);
      break;
  }
}

void Simulator::OnFault(const Fault& fault) {
  if (fault.type == FaultType::kCut) {
    cut_after_ = static_cast<std::size_t>(fault.count);
  } else if (fault.type == FaultType::kRestart) {
    arrivals_.push_back({.time = now_, .type = EventType::kRestart});
  } else if (fault.type == FaultType::kSnapshot) {
    world_.exchange().SendSnapshot(now_, Product::kFuture, *this);
  } else {
    network_.Begin(fault);
  }
}

void Simulator::CheckClientBook(Product channel) {
  if (const auto belief = client_.BeliefAbout(channel))
    invariants_.OnClientBook(now_, channel, *belief);
}

// The client's connection

void Simulator::Connect() {
  connection_ = static_cast<ConnectionId>((connection_ + 1) % kMaxConnections);
  connections_[connection_] = {.client_open = true, .exchange_open = true};
  arrivals_.push_back(
      {.time = now_, .type = EventType::kConnected, .connection = connection_});
  client_.OnConnected(now_, *this);
}

void Simulator::OnClientEnd(ConnectionId connection) {
  if (!std::exchange(connections_[connection].client_open, false)) return;
  Push({.time = now_ + kReconnectDelay, .type = EventType::kConnect});
  client_.OnDisconnected(now_, *this);
}

void Simulator::SendBytes(EventType type, ConnectionId connection,
                          std::span<const std::byte> bytes) {
  Connection& c = connections_[connection];
  // One end may not know yet that the connection has ended.
  if (!c.client_open || !c.exchange_open || c.cut) return;
  if (cut_after_ > 0) {
    c.cut = bytes.size() >= cut_after_;
    bytes = bytes.first(std::min(bytes.size(), cut_after_));
    cut_after_ -= bytes.size();
  }
  Push({.time = type == EventType::kExchangeBytes
                    ? network_.SendToExchange(now_)
                    : network_.SendToClient(now_),
        .type = type,
        .connection = connection,
        .buffer = StoreBytes(bytes)});
  if (c.cut) {
    SendEnd(EventType::kExchangeEnd, connection);
    SendEnd(EventType::kClientEnd, connection);
  }
}

void Simulator::SendEnd(EventType type, ConnectionId connection) {
  Push({.time = type == EventType::kExchangeEnd ? network_.SendToExchange(now_)
                                                : network_.SendToClient(now_),
        .type = type,
        .connection = connection});
}

void Simulator::Send(std::span<const std::byte> message) {
  SendBytes(EventType::kExchangeBytes, connection_, message);
}

void Simulator::CloseConnection() {
  const Connection& c = connections_[connection_];
  if (!c.client_open) return;
  if (!c.cut) SendEnd(EventType::kExchangeEnd, connection_);
  OnClientEnd(connection_);
}

// The exchange

Simulator::NextWork Simulator::FindWork() const {
  NextWork next;
  const auto consider = [&next](TimeNs arrival, Work work) {
    if (arrival < next.start) next = {.start = arrival, .work = work};
  };
  consider(world_.exchange().NextRelease(), Work::kRelease);
  consider(world_.NextTimer(), Work::kWorld);
  if (!arrivals_.empty()) consider(arrivals_.front().time, Work::kArrival);
  if (next.work != Work::kNone) next.start = std::max(next.start, now_);
  return next;
}

bool Simulator::TakesTime(Work work) const {
  if (input_.config.world.exchange_cost == 0) return false;
  switch (work) {
    case Work::kRelease:
      return true;
    case Work::kWorld:
      return world_.next_is_order();
    default:
      return arrivals_.front().type == EventType::kExchangeBytes;
  }
}

void Simulator::DoWork(Work work) {
  switch (work) {
    case Work::kRelease:
      if (oracle_ != nullptr) oracle_->OnRelease(now_);
      world_.exchange().ReleaseDeferred(now_, *this);
      break;
    case Work::kWorld:
      world_.OnTimer(now_, *this);
      break;
    default: {
      const Event arrival = arrivals_.front();
      arrivals_.pop_front();
      OnArrival(arrival);
      break;
    }
  }
}

void Simulator::OnArrival(const Event& arrival) {
  Exchange& exchange = world_.exchange();
  switch (arrival.type) {
    case EventType::kConnected:
      exchange.OnConnected(now_, arrival.connection);
      break;
    case EventType::kExchangeBytes:
      OnExchangeBytes(arrival);
      break;
    case EventType::kExchangeEnd:
      OnSessionEnd(arrival.connection);
      exchange.OnDisconnected(now_, arrival.connection, *this);
      break;
    default:
      world_.Restart(now_, *this);
      break;
  }
}

void Simulator::OnExchangeBytes(const Event& arrival) {
  const std::span<const std::byte> bytes = buffers_[arrival.buffer];
  // A cut can leave a part of a message. The exchange waits for the rest.
  const bool is_whole = bytes.size() >= sizeof(MessageHeader) &&
                        bytes.size() == Load<MessageHeader>(bytes).length;
  if (connections_[arrival.connection].exchange_open && is_whole) {
    if (Load<MessageHeader>(bytes).type == MessageType::kLogon)
      logged_on_ = arrival.connection;
    if (oracle_ != nullptr) oracle_->OnMessage(now_, kMaker, bytes);
  }
  world_.exchange().OnBytes(now_, arrival.connection, bytes, *this);
  free_buffers_.push_back(arrival.buffer);
}

void Simulator::OnSessionEnd(ConnectionId connection) {
  connections_[connection].exchange_open = false;
  if (logged_on_ != connection) return;
  logged_on_.reset();
  if (oracle_ != nullptr) oracle_->OnDisconnected(now_, kMaker);
}

std::size_t Simulator::Send(ConnectionId connection,
                            std::span<const std::byte> bytes) {
  SendBytes(EventType::kClientBytes, connection, bytes);
  return bytes.size();
}

void Simulator::Close(ConnectionId connection) {
  OnSessionEnd(connection);
  if (!connections_[connection].cut) SendEnd(EventType::kClientEnd, connection);
}

void Simulator::SendPacket(Product channel, FeedStream stream,
                           std::span<const std::byte> packet) {
  const auto kind = Load<PacketHeader>(packet).kind;
  if (kind == PacketKind::kIncremental && stream == FeedStream::kLineA)
    invariants_.OnIncrementalPacket(now_, channel, packet, world_.exchange());
  const Network::Delivery delivery =
      network_.SendPacket(now_, channel, stream, kind);
  for (int i = 0; i < delivery.copies; ++i) {
    Push({.time = delivery.time,
          .type = EventType::kPacket,
          .channel = channel,
          .stream = stream,
          .buffer = StoreBytes(packet)});
  }
}

void Simulator::Journal(const Record& record) {
  journal_.Append(record);
  invariants_.OnRecord(record);
}

}  // namespace strikeline

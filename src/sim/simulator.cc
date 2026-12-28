#include "sim/simulator.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "base/check.h"
#include "base/config.h"
#include "base/time.h"
#include "base/types.h"
#include "exchange/exchange.h"
#include "exchange/exchange_config.h"
#include "journal/journal.h"
#include "journal/records.h"
#include "maker/fit_path.h"
#include "maker/hot_path.h"
#include "maker/maker_config.h"
#include "maker/path_messages.h"
#include "protocol/feed_messages.h"
#include "protocol/order_messages.h"
#include "protocol/wire.h"
#include "sim/core_scope.h"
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
// If one line lags further behind the other, the packets that come meanwhile
// can fill a feed handler's buffer again and again.
constexpr TimeNs kLargestLag = kMillisecond;

}  // namespace

std::string DescribeInput(const SimInput& input) {
  SimConfig sim = input.config;
  Config config;
  AddSimKeys(config, sim);
  std::string text = config.Write();
  for (const Fault& fault : input.faults)
    text += "# fault: " + Describe(fault) + "\n";
  if (input.script.moves) {
    text += "# moves: " + std::to_string(input.script.moves->size()) + "\n";
    for (const ScriptedMove& move : *input.script.moves)
      text += "# move: " + Describe(move) + "\n";
  }
  if (input.script.trades) {
    text += "# trades: " + std::to_string(input.script.trades->size()) + "\n";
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
      maker_invariants_(input.config),
      network_(input.config),
      world_(input.config.world, input.script, now_, oracle) {
  for (std::size_t i = 0; i < input_.faults.size(); ++i) {
    Push({.time = input_.faults[i].start,
          .type = EventType::kFault,
          .fault = i});
  }
  // After the faults, so that these can hit the first packets.
  Push({.type = EventType::kStart});
  connect_time_ = 0;
  Push({.type = EventType::kConnect});
}

void Simulator::Run() {
  while (!violation()) {
    const TimeNs event = events_.empty() ? kNever : events_.top().time;
    const NextWork next = current_work_ == Work::kNone
                              ? FindWork()
                              : NextWork{work_end_, current_work_};
    const TimeNs exchange_timer = world_.exchange().NextTimer();
    const TimeNs client =
        std::max({client_inputs_.empty() ? client_.NextTimer() : now_,
                  client_free_, now_});
    const TimeNs fit = std::max(client_.NextFitTimer(), now_);
    // At the same time, the first in this list comes first.
    const TimeNs time =
        std::min({event, next.start, exchange_timer, client, fit});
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
      const CoreScope core(true);
      world_.exchange().OnTimer(now_, *this);
    } else if (client == time) {
      RunClient();
    } else {
      const CoreScope core(true);
      client_.OnFitTimer(now_, *this);
      SL_CHECK(outgoing_.empty() && !client_closes_);
    }
    CheckMaker();
  }
  if (!violation()) now_ = input_.config.world.duration;
  const auto allowed = TimeToRecover();
  if (allowed && last_harm() + *allowed <= now_)
    invariants_.OnRecoveryTime(now_, client_);
  invariants_.OnEnd(now_, world_.exchange());
}

std::optional<TimeNs> Simulator::TimeToRecover() const {
  const SimConfig& config = input_.config;
  const TimeNs snapshots_future = config.world.snapshot_interval_future;
  const TimeNs snapshots_options = config.world.snapshot_interval_options;
  // Without snapshots, a gap may never close.
  if (snapshots_future == 0 || snapshots_options == 0) return std::nullopt;
  const TimeNs jitter = LargestJitter(config);
  const auto [faster, slower] =
      std::minmax({config.delay_line_a, config.delay_line_b});
  if (slower - faster + jitter > kLargestLag) return std::nullopt;
  return 3 * kSecond + 2 * std::max(snapshots_future, snapshots_options) +
         slower + jitter;
}

void Simulator::CheckMaker() {
  const HotPath* const maker = client_.maker();
  if (maker == nullptr) return;
  const Connection& connection = connections_[connection_];
  maker_invariants_.Check(now_, *maker, world_.exchange(),
                          connection.client_open && connection.exchange_open);
  if (last_harm() > checked_harm_) {
    checked_harm_ = last_harm();
    maker_invariants_.OnHarm(checked_harm_);
  }
  if (const FitPath* const fit_path = client_.fit_path())
    maker_invariants_.CheckFit(now_, fit_path->inputs());
  if (const auto allowed = TimeToRecover()) {
    maker_invariants_.CheckRecovery(
        now_, *allowed,
        client_.BeliefAbout(Product::kFuture).has_value() &&
            client_.BeliefAbout(Product::kOptions).has_value(),
        *maker, world_);
  }
}

// Events

void Simulator::Push(Event event) {
  const CoreScope core(false);
  event.number = events_pushed_++;
  events_.push(event);
}

std::size_t Simulator::StoreBytes(std::span<const std::byte> bytes) {
  if (free_buffers_.empty()) {
    free_buffers_.push_back(buffers_.size());
    buffers_.emplace_back();
    // So that giving a buffer back never needs memory.
    free_buffers_.reserve(buffers_.capacity());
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
    case EventType::kStart: {
      const CoreScope core(true);
      world_.Start(now_, *this);
      if (const auto surface = SurfaceForClient())
        client_.OnSurface(now_, *surface, *this);
      break;
    }
    case EventType::kConnect:
      // Another one may have been scheduled in the meantime.
      if (event.time == connect_time_) client_inputs_.push_back(event);
      break;
    case EventType::kPacket:
      if (event.channel == Product::kFuture) {
        client_inputs_.push_back(event);
      } else {
        HandClientInput(event);
        SL_CHECK(outgoing_.empty() && !client_closes_);
      }
      break;
    case EventType::kClientBytes:
    case EventType::kClientEnd:
      client_inputs_.push_back(event);
      break;
    case EventType::kSurface:
      if (event.time - input_.config.fit_cost < client_start_) {
        // The process that made this fit has ended.
        free_buffers_.push_back(event.buffer);
      } else {
        client_inputs_.push_back(event);
      }
      break;
    case EventType::kDeparture:
      SendBytes(EventType::kExchangeBytes, event.connection,
                buffers_[event.buffer]);
      free_buffers_.push_back(event.buffer);
      break;
    case EventType::kClientClose:
      if (!connections_[event.connection].client_open) break;
      if (!connections_[event.connection].cut)
        SendEnd(EventType::kExchangeEnd, event.connection);
      client_inputs_.push_back({.time = now_,
                                .type = EventType::kClientEnd,
                                .connection = event.connection});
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
  } else if (fault.type == FaultType::kPause) {
    client_free_ = std::max(client_free_, now_) + fault.duration;
    last_harm_ = client_free_;
  } else if (fault.type == FaultType::kNoFit) {
    no_fit_until_ = std::max(no_fit_until_, now_ + fault.duration);
    last_harm_ = std::max(last_harm_, no_fit_until_);
  } else if (fault.type == FaultType::kClientRestart) {
    RestartClient();
  } else if (fault.type == FaultType::kSnapshot) {
    const CoreScope core(true);
    world_.exchange().SendSnapshot(now_, Product::kFuture, *this);
  } else {
    if (fault.type == FaultType::kStall)
      maker_invariants_.OnStall(now_ + fault.duration);
    network_.Begin(fault);
  }
}

void Simulator::CheckClientBook(Product channel) {
  const CoreScope core(false);
  if (const auto belief = client_.BeliefAbout(channel))
    invariants_.OnClientBook(now_, channel, *belief);
}

// The client

void Simulator::RunClient() {
  if (client_inputs_.empty()) {
    const CoreScope core(true);
    client_.OnTimer(now_, *this);
  } else {
    const Event input = client_inputs_.front();
    client_inputs_.pop_front();
    HandClientInput(input);
  }
  const SimConfig& config = input_.config;
  client_free_ =
      now_ + config.cost_event + (client_repriced_ ? config.cost_reprice : 0);
  for (const std::size_t buffer : outgoing_) {
    client_free_ += config.cost_message;
    Push({.time = client_free_,
          .type = EventType::kDeparture,
          .connection = connection_,
          .buffer = buffer});
  }
  if (client_closes_) {
    Push({.time = client_free_,
          .type = EventType::kClientClose,
          .connection = connection_});
  }
  outgoing_.clear();
  client_repriced_ = false;
  client_closes_ = false;
}

void Simulator::HandClientInput(const Event& input) {
  const CoreScope core(true);
  switch (input.type) {
    case EventType::kConnect:
      connect_time_ = kNever;
      if (!client_.wants_connection()) break;
      connection_ =
          static_cast<ConnectionId>((connection_ + 1) % kMaxConnections);
      connections_[connection_] = {.client_open = true, .exchange_open = true};
      Push({.time = now_,
            .type = EventType::kConnected,
            .connection = connection_});
      maker_invariants_.OnConnected();
      client_.OnConnected(now_, *this);
      break;
    case EventType::kPacket:
      client_.OnFeedPacket(now_, input.channel, input.stream,
                           buffers_[input.buffer], *this);
      invariants_.OnDelivery(input.channel,
                             Load<PacketHeader>(buffers_[input.buffer]));
      free_buffers_.push_back(input.buffer);
      CheckClientBook(input.channel);
      break;
    case EventType::kClientBytes:
      if (connections_[input.connection].client_open)
        client_.OnOrderBytes(now_, buffers_[input.buffer], *this);
      free_buffers_.push_back(input.buffer);
      break;
    case EventType::kSurface:
      if (const auto surface = SurfaceForClient()) {
        client_.OnSurface(now_, *surface, *this);
      } else {
        SurfaceUpdate update;
        std::memcpy(&update, buffers_[input.buffer].data(), sizeof(update));
        client_.OnSurface(now_, update, *this);
        free_buffers_.push_back(input.buffer);
      }
      break;
    default:
      OnClientEnd(input.connection);
      break;
  }
}

std::optional<SurfaceUpdate> Simulator::SurfaceForClient() const {
  const SimConfig& config = input_.config;
  switch (VolSourceOf(config.maker)) {
    case VolSource::kTrue:
      return SurfaceUpdate{.surface = world_.surface()};
    case VolSource::kFixed:
      return SurfaceUpdate{
          .surface = MakeFixedSurface(config.maker, world_.contracts())};
    case VolSource::kFitted:
      break;
  }
  return std::nullopt;
}

void Simulator::ScheduleConnect() {
  connect_time_ = now_ + kReconnectDelay;
  Push({.time = connect_time_, .type = EventType::kConnect});
}

void Simulator::OnClientEnd(ConnectionId connection) {
  if (!std::exchange(connections_[connection].client_open, false)) return;
  ScheduleConnect();
  client_.OnDisconnected(now_, *this);
}

void Simulator::RestartClient() {
  const CoreScope core(false);  // a start may allocate memory
  const bool fits = VolSourceOf(input_.config.maker) == VolSource::kFitted;
  for (const Event& input : client_inputs_) {
    if (input.type == EventType::kPacket ||
        input.type == EventType::kClientBytes ||
        (input.type == EventType::kSurface && fits)) {
      free_buffers_.push_back(input.buffer);
    }
  }
  client_inputs_.clear();
  client_free_ = now_;
  client_start_ = now_;
  Connection& connection = connections_[connection_];
  if (std::exchange(connection.client_open, false) && !connection.cut)
    SendEnd(EventType::kExchangeEnd, connection_);
  ScheduleConnect();
  client_.OnRestart(now_);
  if (const auto surface = SurfaceForClient())
    client_.OnSurface(now_, *surface, *this);
  invariants_.OnClientRestart();
  maker_invariants_.OnRestart();
  last_harm_ = now_;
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
    last_harm_ = now_;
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
  const CoreScope core(false);
  outgoing_.push_back(StoreBytes(message));
}

void Simulator::CloseConnection() { client_closes_ = true; }

void Simulator::SendSurface(const SurfaceUpdate& update) {
  const CoreScope core(false);
  if (now_ < no_fit_until_) return;
  Push({.time = now_ + input_.config.fit_cost,
        .type = EventType::kSurface,
        .buffer = StoreBytes(std::as_bytes(std::span(&update, 1)))});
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
  const CoreScope core(true);
  switch (work) {
    case Work::kRelease:
      if (oracle_ != nullptr) oracle_->OnRelease(now_);
      world_.exchange().ReleaseDeferred(now_, *this);
      break;
    case Work::kWorld: {
      const double factor = world_.surface().factor;
      world_.OnTimer(now_, *this);
      if (world_.surface().factor != factor &&
          VolSourceOf(input_.config.maker) == VolSource::kTrue) {
        const CoreScope simulator(false);
        client_inputs_.push_back({.time = now_, .type = EventType::kSurface});
      }
      break;
    }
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
      last_harm_ = now_;
      break;
  }
}

void Simulator::OnExchangeBytes(const Event& arrival) {
  const std::span<const std::byte> bytes = buffers_[arrival.buffer];
  // A cut can leave a part of a message. The exchange waits for the rest.
  const bool is_whole = bytes.size() >= sizeof(MessageHeader) &&
                        bytes.size() == Load<MessageHeader>(bytes).length;
  if (connections_[arrival.connection].exchange_open && is_whole) {
    const CoreScope core(false);
    maker_invariants_.OnRequest(now_, bytes);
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
  const CoreScope core(false);
  maker_invariants_.OnResponse(bytes);
  SendBytes(EventType::kClientBytes, connection, bytes);
  return bytes.size();
}

void Simulator::Close(ConnectionId connection) {
  const CoreScope core(false);
  OnSessionEnd(connection);
  if (!connections_[connection].cut) SendEnd(EventType::kClientEnd, connection);
}

void Simulator::SendPacket(Product channel, FeedStream stream,
                           std::span<const std::byte> packet) {
  const CoreScope core(false);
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
  const CoreScope core(false);
  if (record.type == RecordType::kRepriced) client_repriced_ = true;
  journal_.Append(record);
  invariants_.OnRecord(record);
  maker_invariants_.OnRecord(record);
}

}  // namespace strikeline

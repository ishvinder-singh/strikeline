#ifndef STRIKELINE_SIM_SIMULATOR_H_
#define STRIKELINE_SIM_SIMULATOR_H_

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <queue>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "base/time.h"
#include "base/types.h"
#include "exchange/exchange_config.h"
#include "exchange/exchange_sink.h"
#include "journal/journal.h"
#include "journal/records.h"
#include "maker/path_messages.h"
#include "protocol/feed_messages.h"
#include "sim/faults.h"
#include "sim/invariants.h"
#include "sim/maker_invariants.h"
#include "sim/network.h"
#include "sim/sim_client.h"
#include "sim/sim_config.h"
#include "world/script.h"
#include "world/world.h"

namespace strikeline {

// What a run consists of. The same input gives the same journal.
struct SimInput {
  SimConfig config;
  WorldScript script;
  std::vector<Fault> faults;
  std::string commit;  // of the source code, for the journal's header
};

// The configuration, and as comments the faults and the script, for the
// journal.
[[nodiscard]] std::string DescribeInput(const SimInput& input);

// Runs the world, a network with faults, and a client in one thread and in
// simulated time.
//
// The exchange works on one thing at a time, in the order of arrival. An order
// or a message of the client takes it `exchange_cost`, and its effects happen
// at the end of that time. The client works on one thing at a time too. It
// decides at the beginning, and its messages leave at the end.
class Simulator final : private ExchangeSink, private ClientSink {
 public:
  // `client` and `oracle` must outlive the simulator. `oracle` may be null.
  Simulator(const SimInput& input, SimClient& client,
            BookOracle* oracle = nullptr);

  // Runs to the end, or to the first violation of an invariant.
  void Run();

  [[nodiscard]] const std::optional<Violation>& violation() const {
    // Another client may do what a market maker must not. If a market maker
    // breaks the rules of the exchange, both may fail at once, and the first of
    // these names the cause.
    const bool blames_maker =
        client_.maker() != nullptr && maker_invariants_.violation();
    return blames_maker ? maker_invariants_.violation()
                        : invariants_.violation();
  }
  [[nodiscard]] const Invariants& invariants() const { return invariants_; }
  [[nodiscard]] const World& world() const { return world_; }
  [[nodiscard]] TimeNs now() const { return now_; }
  // The bytes of the journal.
  [[nodiscard]] std::span<const std::byte> journal() const {
    return journal_.bytes();
  }

 private:
  // The last four happen at the exchange. It may be busy at that time, and so
  // may the client.
  enum class EventType : std::uint8_t {
    kFault,
    kStart,        // the market opens
    kConnect,      // the client may connect
    kPacket,       // reaches the client
    kClientBytes,  // reach the client
    kClientEnd,    // the client learns that its connection has ended
    kSurface,      // reaches the client: the true one or that of its fit
    kDeparture,    // a message leaves the client
    kClientClose,  // the client ends its connection
    kConnected,
    kExchangeBytes,
    kExchangeEnd,
    kRestart,
  };
  struct Event {
    TimeNs time = 0;
    std::uint64_t number = 0;  // decides between events at the same time
    EventType type{};
    Product channel{};
    FeedStream stream{};
    ConnectionId connection = 0;
    std::size_t fault = 0;   // position in the list
    std::size_t buffer = 0;  // with the bytes
  };
  struct IsLater {
    bool operator()(const Event& a, const Event& b) const {
      return a.time != b.time ? a.time > b.time : a.number > b.number;
    }
  };
  enum class Work : std::uint8_t { kNone, kRelease, kWorld, kArrival };

  // A TCP connection. Its ends learn at different times that it has ended.
  struct Connection {
    bool client_open = false;
    bool exchange_open = false;
    bool cut = false;  // nothing new gets through
  };

  // How long after the last harm the client's books must be complete, or
  // nothing if this cannot be said.
  [[nodiscard]] std::optional<TimeNs> TimeToRecover() const;
  [[nodiscard]] TimeNs last_harm() const {
    return std::max(network_.last_harm(), last_harm_);
  }
  void CheckMaker();

  // Events
  void Push(Event event);
  void OnEvent(const Event& event);
  void OnFault(const Fault& fault);
  void ScheduleConnect();
  void OnClientEnd(ConnectionId connection);
  // Lets the client handle its next event, or its timer if none waits.
  void RunClient();
  void HandClientInput(const Event& input);
  void RestartClient();
  // The one that the client may know, or null.
  [[nodiscard]] std::optional<SurfaceUpdate> SurfaceForClient() const;
  std::size_t StoreBytes(std::span<const std::byte> bytes);
  // Sends bytes over a connection, `type` says to which end.
  void SendBytes(EventType type, ConnectionId connection,
                 std::span<const std::byte> bytes);
  // Tells an end of a connection, after the network's delay.
  void SendEnd(EventType type, ConnectionId connection);

  // The exchange
  struct NextWork {
    TimeNs start = kNever;
    Work work = Work::kNone;
  };
  [[nodiscard]] NextWork FindWork() const;
  [[nodiscard]] bool TakesTime(Work work) const;
  void DoWork(Work work);
  void OnArrival(const Event& arrival);
  void OnExchangeBytes(const Event& arrival);
  // The exchange knows that the connection has ended.
  void OnSessionEnd(ConnectionId connection);

  void CheckClientBook(Product channel);

  // ExchangeSink
  std::size_t Send(ConnectionId connection,
                   std::span<const std::byte> bytes) override;
  void Close(ConnectionId connection) override;
  void SendPacket(Product channel, FeedStream stream,
                  std::span<const std::byte> packet) override;
  // Both sinks
  void Journal(const Record& record) override;
  // ClientSink
  void Send(std::span<const std::byte> message) override;
  void CloseConnection() override;
  void SendSurface(const SurfaceUpdate& update) override;

  SimInput input_;
  SimClient& client_;
  BookOracle* oracle_;
  TimeNs now_ = 0;
  JournalWriter journal_;
  Invariants invariants_;
  MakerInvariants maker_invariants_;
  Network network_;
  World world_;

  std::priority_queue<Event, std::vector<Event>, IsLater> events_;
  std::uint64_t events_pushed_ = 0;
  std::vector<std::vector<std::byte>> buffers_;  // used again and again
  std::vector<std::size_t> free_buffers_;

  std::deque<Event> client_inputs_;  // that wait for the client
  TimeNs client_free_ = 0;           // when it has finished its work
  TimeNs client_start_ = 0;          // of its process
  TimeNs no_fit_until_ = 0;
  std::vector<std::size_t> outgoing_;  // buffers with its latest messages
  bool client_repriced_ = false;       // during its latest work
  bool client_closes_ = false;

  std::deque<Event> arrivals_;  // that wait for the exchange
  Work current_work_ = Work::kNone;
  TimeNs work_end_ = 0;  // when the effects of current_work_ happen

  std::array<Connection, kMaxConnections> connections_{};
  ConnectionId connection_ = 0;            // the client's latest
  std::optional<ConnectionId> logged_on_;  // as the exchange sees it
  TimeNs connect_time_ = kNever;           // when the client does that next
  std::size_t cut_after_ = 0;              // so many bytes, or 0: no cut
  // The last restart of either side, cut of the connection or end of a pause.
  TimeNs last_harm_ = 0;
  TimeNs checked_harm_ = 0;  // that the invariants know
};

}  // namespace strikeline

#endif  // STRIKELINE_SIM_SIMULATOR_H_

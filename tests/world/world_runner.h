#ifndef STRIKELINE_TESTS_WORLD_WORLD_RUNNER_H_
#define STRIKELINE_TESTS_WORLD_WORLD_RUNNER_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "base/time.h"
#include "base/types.h"
#include "exchange/exchange_config.h"
#include "exchange/exchange_sink.h"
#include "journal/records.h"
#include "protocol/feed_messages.h"
#include "protocol/order_messages.h"
#include "world/script.h"
#include "world/world.h"
#include "world/world_config.h"

namespace strikeline {

// Runs a world without network and without a cost of requests. The maker can
// log on and quote.
class WorldRunner final : public ExchangeSink {
 public:
  explicit WorldRunner(const WorldConfig& config, WorldScript script = {});

  // Does everything that is due up to `time`.
  void RunUntil(TimeNs time);
  // Does the next work, and returns its time.
  TimeNs Step();
  void Restart() { world_.Restart(now_, *this); }

  void LogOnMaker();
  void SendQuotes(const std::vector<QuoteEntry>& entries);

  [[nodiscard]] World& world() { return world_; }
  [[nodiscard]] TimeNs now() const { return now_; }
  [[nodiscard]] const std::vector<Record>& records() const { return records_; }
  // The records of type Body, with their times.
  template <class Body>
  struct Timed {
    TimeNs time;
    Body body;
  };
  template <class Body>
  [[nodiscard]] std::vector<Timed<Body>> All() const {
    std::vector<Timed<Body>> found;
    for (const Record& record : records_) {
      if (record.type == Body::kType)
        found.push_back({record.time, BodyOf<Body>(record)});
    }
    return found;
  }

  // ExchangeSink
  std::size_t Send(ConnectionId connection,
                   std::span<const std::byte> bytes) override;
  void Close(ConnectionId connection) override;
  void SendPacket(Product channel, FeedStream stream,
                  std::span<const std::byte> packet) override;
  void Journal(const Record& record) override;

 private:
  void SendBytes(std::span<const std::byte> bytes);

  TimeNs now_ = 0;
  std::uint32_t next_seq_ = 1;
  std::vector<Record> records_;
  World world_;
};

}  // namespace strikeline

#endif  // STRIKELINE_TESTS_WORLD_WORLD_RUNNER_H_

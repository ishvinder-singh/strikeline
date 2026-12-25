#include "tests/exchange/journal_checker.h"

#include <cstddef>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "base/time.h"
#include "base/types.h"
#include "book/order_book.h"
#include "exchange/exchange.h"
#include "exchange/exchange_config.h"
#include "gtest/gtest.h"
#include "journal/records.h"
#include "protocol/order_messages.h"

namespace strikeline {

void JournalChecker::OnRecord(TimeNs now, const Record& record) {
  EXPECT_EQ(record.time, now);
  EXPECT_EQ(record.actor, Actor::kExchange);
  const std::string text = Describe(record);
  records_.push_back(text.substr(text.find("#0 ") + 3));

  switch (record.type) {
    case RecordType::kRequest: {
      const auto request = BodyOf<RequestHandled>(record);
      if (MessageType{request.message_type} == MessageType::kDeleteAllQuotes &&
          request.reject_reason == 0) {
        DeleteQuotes(request.participant);
      }
      break;
    }
    case RecordType::kQuoteChange: {
      const auto change = BodyOf<QuoteChange>(record);
      EXPECT_TRUE(logged_on_[change.participant]);
      const Key key{change.participant, change.instrument, change.side};
      if (change.order_id == 0) {
        EXPECT_EQ(quotes_.erase(key), 1u) << text;
      } else {
        quotes_[key] = change;
      }
      break;
    }
    case RecordType::kMatch: {
      const auto match = BodyOf<MatchMade>(record);
      matched_qty_[match.instrument == kFutureId ? 0 : 1] += match.qty;
      break;
    }
    case RecordType::kProtectionActed:
      DeleteQuotes(BodyOf<ProtectionActed>(record).participant);
      break;
    case RecordType::kConnectionChange: {
      const auto change = BodyOf<ConnectionChange>(record);
      EXPECT_NE(logged_on_[change.participant], change.is_open == 1);
      logged_on_[change.participant] = change.is_open == 1;
      DeleteQuotes(change.participant);
      break;
    }
    case RecordType::kEpochStarted:
      quotes_.clear();
      break;
    case RecordType::kPacketSent:
      break;
    default:
      ADD_FAILURE() << text;
  }
}

void JournalChecker::DeleteQuotes(ParticipantId participant) {
  std::erase_if(quotes_, [participant](const auto& entry) {
    return entry.first.participant == participant;
  });
}

void JournalChecker::ExpectQuotes(const Exchange& exchange,
                                  const ExchangeConfig& config) const {
  std::size_t count = 0;
  for (ParticipantId i = 0; i < config.participants.size(); ++i) {
    if (!config.participants[i].may_log_on) continue;
    for (std::size_t option = 1; option <= config.option_count; ++option) {
      for (const Side side : kSides) {
        const auto instrument = static_cast<InstrumentId>(option);
        const Order* const quote = exchange.FindQuote(i, instrument, side);
        if (quote == nullptr) continue;
        ++count;
        const auto found = quotes_.find({i, instrument, side});
        ASSERT_NE(found, quotes_.end());
        EXPECT_EQ(found->second.order_id, quote->id);
        EXPECT_EQ(found->second.price, quote->price);
        EXPECT_EQ(found->second.open_qty, quote->qty);
      }
    }
  }
  EXPECT_EQ(quotes_.size(), count);
}

std::vector<std::string> JournalChecker::Take() {
  return std::exchange(records_, {});
}

}  // namespace strikeline

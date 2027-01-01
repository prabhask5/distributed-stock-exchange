#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

#include "dse/wire/accountPubSubTypes.hpp"
#include "dse/wire/bundlePubSubTypes.hpp"
#include "dse/wire/copyPubSubTypes.hpp"
#include "dse/wire/enginePubSubTypes.hpp"
#include "dse/wire/execPubSubTypes.hpp"
#include "dse/wire/firmsPubSubTypes.hpp"
#include "dse/wire/mdPubSubTypes.hpp"
#include "dse/wire/newsPubSubTypes.hpp"
#include "dse/wire/nodePubSubTypes.hpp"
#include "dse/wire/ordersPubSubTypes.hpp"
#include "dse/wire/refPubSubTypes.hpp"
#include "dse/wire/relayPubSubTypes.hpp"
#include "dse/wire/retransmitPubSubTypes.hpp"
#include "dse/wire/rpcPubSubTypes.hpp"
#include "dse/wire/snapshotPubSubTypes.hpp"

/// The topic table of § Messaging as code: every topic's name, type and quality of
/// service. Writers and readers are only made from these, so the table is what runs.
namespace dse::dds {

enum class Reliability : std::uint8_t { best_effort, reliable };

enum class Durability : std::uint8_t {
  /// A reader gets what is written while it is matched.
  volatile_,
  /// A reader that joins late gets what the writer's history still holds.
  transient_local,
};

/// What partitions a topic's traffic (§ Topology).
enum class Partitioning : std::uint8_t { none, market, shard, gateway };

struct TopicDescription {
  std::string_view name;
  Reliability reliability = Reliability::reliable;
  /// What a reader asks for; a reliable writer also serves best-effort readers.
  Reliability reader_reliability = Reliability::reliable;
  Durability durability = Durability::volatile_;
  /// Samples kept per instance: the oldest goes when there is one more, whether every reader has
  /// it or not. A writer never waits for a reader, least of all for one that is gone (§ Messaging).
  std::int32_t history_depth = 0;
  /// Samples a writer has memory for beyond that. A new one gets its memory before the oldest gives
  /// up its own, and one that is on its way to a reader that asked for it again keeps it until it
  /// is sent. Fast DDS has one to spare, and refuses the new sample when that is gone: so many
  /// datagrams' worth never are on their way at once.
  std::int32_t to_spare = 256;
  /// Samples a reader and a writer have memory for from the start, each as large as the type can
  /// be; they get more once they need it.
  std::int32_t at_first = 100;
  /// A reader that holds `history_depth` samples nobody has taken yet accepts no more, and its
  /// writers send them again; otherwise its oldest goes. For what cannot be asked for again.
  bool reader_keeps_all = false;
  /// The type has a key: history and durability are per key value.
  bool keyed = false;
  Partitioning partitioning = Partitioning::none;
};

/// A topic and the generated type support of its type.
template <class Support>
struct Topic {
  using Type = typename Support::type;
  TopicDescription description;
};

/// What is asked, what is answered and what an account is told: nothing of it can be asked for by
/// its number, so a reader keeps all it has not taken. What is lost all the same is asked again,
/// or its sender is told that it did not come through (§ Gateway).
inline constexpr std::int32_t kRequestDepth = 8192;

/// What goes through an engine has memory for these at first. A bundle has room for 8 KB, and a
/// data service reads six streams of them; the same one by one is for a release that reads no
/// bundles.
inline constexpr std::int32_t kFewAtFirst = 4;

inline constexpr Topic<wire::OrderRequestPubSubType> kOrders{{
    .name = "dse.orders.v1",
    .history_depth = kRequestDepth,
    .at_first = kFewAtFirst,
    .reader_keeps_all = true,
    .partitioning = Partitioning::market,
}};

/// What an engine puts out is keep-last: its publisher must never wait for a
/// reader, least of all one that is gone. A reader that falls further behind
/// than this sees the gap in its sequence numbers and asks the engine, which
/// keeps far more (§ Messaging).
inline constexpr std::int32_t kEngineOutputDepth = 8192;

inline constexpr Topic<wire::ExecutionReportPubSubType> kExecutionReports{{
    .name = "dse.exec.v1",
    .history_depth = kEngineOutputDepth,
    .at_first = kFewAtFirst,
    .partitioning = Partitioning::market,
}};

inline constexpr Topic<wire::MarketDataUpdatePubSubType> kMarketData{{
    .name = "dse.md.v1",
    .history_depth = 4096,
    .at_first = kFewAtFirst,
    .partitioning = Partitioning::market,
}};

/// The same reports and updates, many in one sample (`dse/dds/bundle.hpp`): what an engine writes
/// to whoever reads these. The two above are for a release that does not.
inline constexpr std::int32_t kOutputBundleDepth = 256;

inline constexpr Topic<wire::BundlePubSubType> kExecutionBundles{{
    .name = "dse.exec.bundle.v1",
    .history_depth = kOutputBundleDepth,
    .to_spare = 32,
    .at_first = kFewAtFirst,
    .partitioning = Partitioning::market,
}};

inline constexpr Topic<wire::BundlePubSubType> kMarketDataBundles{{
    .name = "dse.md.bundle.v1",
    .history_depth = kOutputBundleDepth,
    .to_spare = 32,
    .at_first = kFewAtFirst,
    .partitioning = Partitioning::market,
}};

/// And what a gateway asks of an engine, many requests in one sample: they cannot be asked for by
/// their numbers, so the reader keeps all it has not taken.
inline constexpr Topic<wire::BundlePubSubType> kOrderBundles{{
    .name = "dse.orders.bundle.v1",
    .history_depth = 1024,
    .to_spare = 32,
    .at_first = kFewAtFirst,
    .reader_keeps_all = true,
    .partitioning = Partitioning::market,
}};

inline constexpr Topic<wire::BookSnapshotPubSubType> kSnapshots{{
    .name = "dse.snapshot.v1",
    .reader_reliability = Reliability::best_effort,
    .history_depth = 64,
    .partitioning = Partitioning::market,
}};

inline constexpr Topic<wire::RetransmitRequestPubSubType> kRetransmitRequests{{
    .name = "dse.retransmit.request.v1",
    .history_depth = kRequestDepth,
    .reader_keeps_all = true,
    .partitioning = Partitioning::market,
}};

inline constexpr Topic<wire::RetransmitReplyPubSubType> kRetransmitReplies{{
    .name = "dse.retransmit.reply.v1",
    .history_depth = kEngineOutputDepth,
    .partitioning = Partitioning::market,
}};

inline constexpr Topic<wire::EngineStatusPubSubType> kEngineStatus{{
    .name = "dse.engine.v1",
    .durability = Durability::transient_local,
    .history_depth = 1,
    .keyed = true,
}};

/// What each gateway and data service says of itself (the topology page's).
inline constexpr Topic<wire::NodeStatusPubSubType> kNodeStatus{{
    .name = "dse.node.v1",
    .durability = Durability::transient_local,
    .history_depth = 1,
    .keyed = true,
}};

/// How long the engines took to answer each gateway's orders.
inline constexpr Topic<wire::GatewayTimesPubSubType> kGatewayTimes{{
    .name = "dse.times.v1",
    .durability = Durability::transient_local,
    .history_depth = 1,
    .keyed = true,
}};

inline constexpr Topic<wire::ReferenceRecordPubSubType> kReference{{
    .name = "dse.ref.v1",
    .durability = Durability::transient_local,
    .history_depth = 1,
    .keyed = true,
}};

inline constexpr Topic<wire::ServiceRequestPubSubType> kRpcRequests{{
    .name = "dse.rpc.request.v1",
    .history_depth = kRequestDepth,
    .reader_keeps_all = true,
    .partitioning = Partitioning::shard,
}};

inline constexpr Topic<wire::ServiceReplyPubSubType> kRpcReplies{{
    .name = "dse.rpc.reply.v1",
    .history_depth = kRequestDepth,
    .reader_keeps_all = true,
    .partitioning = Partitioning::shard,
}};

inline constexpr Topic<wire::AccountEventPubSubType> kAccountEvents{{
    .name = "dse.account.v1",
    .history_depth = kRequestDepth,
    .reader_keeps_all = true,
    .partitioning = Partitioning::shard,
}};

/// A session of an account that another gateway has (§ Gateway). Keep-last, as an engine's output
/// is: a gateway never waits for one that is gone, and one that missed a message sees the gap.
inline constexpr Topic<wire::RelayMessagePubSubType> kRelay{{
    .name = "dse.relay.v1",
    .history_depth = 8192,
    .partitioning = Partitioning::gateway,
}};

/// Between the copies of a data service (§ Data service). Keep-last: the one that leads never waits
/// for one that is gone, and what is missed is sent again.
inline constexpr Topic<wire::CopyMessagePubSubType> kCopies{{
    .name = "dse.copy.v1",
    .history_depth = 1024,
    .partitioning = Partitioning::shard,
}};

/// What the simulated traders do (§ Simulator): each firm's day, how people stand against them, and
/// their trades by the second. All of it pushed to the gateways, which answer from what they have.
inline constexpr Topic<wire::FirmFiguresPubSubType> kFirms{{
    .name = "dse.firms.v1",
    .durability = Durability::transient_local,
    .history_depth = 1,
    .keyed = true,
}};

inline constexpr Topic<wire::ResultChunkPubSubType> kResults{{
    .name = "dse.results.v1",
    .durability = Durability::transient_local,
    .history_depth = 1,
    .keyed = true,
}};

/// Five minutes of a busy market, for a gateway that starts.
inline constexpr Topic<wire::FloorSecondPubSubType> kFloor{{
    .name = "dse.floor.v1",
    .durability = Durability::transient_local,
    .history_depth = 2048,
}};

/// What happens in the world of the exchange (§ News): a gateway asks for a headline, the data
/// service keeps it and lets it out, and everybody hears of it at the same moment.
inline constexpr Topic<wire::HeadlinePubSubType> kNewsAsked{{
    .name = "dse.news.ask.v1",
    .history_depth = 64,
}};

inline constexpr Topic<wire::HeadlinePubSubType> kNews{{
    .name = "dse.news.v1",
    .durability = Durability::transient_local,
    .history_depth = 128,
}};

/// What the simulated traders say of their trades.
inline constexpr Topic<wire::SaidPubSubType> kSaid{{
    .name = "dse.said.v1",
    .durability = Durability::transient_local,
    .history_depth = 512,
}};

/// Races for a stale quote, from the gateway that runs the simulated traders.
inline constexpr Topic<wire::RaceRunPubSubType> kRaces{{
    .name = "dse.race.v1",
    .durability = Durability::transient_local,
    .history_depth = 128,
}};

/// How the lead market makers keep to their duties, from the same gateway: the last of each symbol.
inline constexpr Topic<wire::QuotingPubSubType> kQuoting{{
    .name = "dse.quoting.v1",
    .durability = Durability::transient_local,
    .history_depth = 1,
    .keyed = true,
}};

/// The firms that have gone under: the last message is all of them.
inline constexpr Topic<wire::ClosedFirmsPubSubType> kClosedFirms{{
    .name = "dse.closed.v1",
    .durability = Durability::transient_local,
    .history_depth = 1,
}};

inline constexpr Topic<wire::CompanyPubSubType> kCompanies{{
    .name = "dse.company.v1",
    .durability = Durability::transient_local,
    .history_depth = 1,
    .keyed = true,
}};

inline constexpr Topic<wire::RecordSetPubSubType> kRecords{{
    .name = "dse.record.v1",
    .durability = Durability::transient_local,
    .history_depth = 1,
    .keyed = true,
}};

inline constexpr Topic<wire::DayReportPubSubType> kDays{{
    .name = "dse.day.v1",
    .durability = Durability::transient_local,
    .history_depth = 8,
}};

inline constexpr Topic<wire::WholePausePubSubType> kWholePause{{
    .name = "dse.pause.v1",
    .durability = Durability::transient_local,
    .history_depth = 1,
}};

inline constexpr Topic<wire::FortunePubSubType> kFortunes{{
    .name = "dse.fortune.v1",
    .durability = Durability::transient_local,
    .history_depth = 1,
    .keyed = true,
}};

inline constexpr Topic<wire::ExchangeDaysPubSubType> kExchangeDays{{
    .name = "dse.exchange.v1",
    .durability = Durability::transient_local,
    .history_depth = 1,
}};

inline constexpr Topic<wire::MarginCallPubSubType> kMarginCalls{{
    .name = "dse.margin.v1",
    .history_depth = 256,
}};

/// Every topic, in the order of the table in § Messaging.
inline constexpr std::array<const TopicDescription*, 34> kAllTopics{{
    &kOrders.description,
    &kExecutionReports.description,
    &kMarketData.description,
    &kExecutionBundles.description,
    &kMarketDataBundles.description,
    &kOrderBundles.description,
    &kSnapshots.description,
    &kRetransmitRequests.description,
    &kRetransmitReplies.description,
    &kEngineStatus.description,
    &kNodeStatus.description,
    &kReference.description,
    &kRpcRequests.description,
    &kRpcReplies.description,
    &kAccountEvents.description,
    &kRelay.description,
    &kCopies.description,
    &kGatewayTimes.description,
    &kFirms.description,
    &kResults.description,
    &kFloor.description,
    &kNewsAsked.description,
    &kNews.description,
    &kSaid.description,
    &kCompanies.description,
    &kRaces.description,
    &kQuoting.description,
    &kClosedFirms.description,
    &kRecords.description,
    &kDays.description,
    &kWholePause.description,
    &kFortunes.description,
    &kExchangeDays.description,
    &kMarginCalls.description,
}};

/// The partition of a market's traffic: `m<market_id>`.
[[nodiscard]] std::string market_partition(std::uint16_t market_id);

/// The partition of a data-service shard's traffic: `s<shard>`.
[[nodiscard]] std::string shard_partition(std::uint32_t shard);

/// The partition of what is asked of one copy of a data service: `s<shard>.<copy>`.
[[nodiscard]] std::string copy_partition(std::uint32_t shard, std::uint64_t copy);

/// The partition of what is for one gateway: `g<gateway_id>`.
[[nodiscard]] std::string gateway_partition(std::uint64_t gateway_id);

}  // namespace dse::dds

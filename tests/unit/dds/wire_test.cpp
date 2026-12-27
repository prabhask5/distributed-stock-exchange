#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <vector>

#include <fastdds/dds/core/policy/QosPolicies.hpp>
#include <fastdds/rtps/common/SerializedPayload.hpp>

#include "dse/dds/topics.hpp"
#include "dse/dds/wire.hpp"

// What Fast DDS 3.6.3 does with a union it cannot place (§ Messaging, contracts),
// and that `well_formed` tells the result from a sample that is safe to read.

namespace dse::dds {
namespace {

constexpr auto kRepresentation =
    eprosima::fastdds::dds::DataRepresentationId_t::XCDR2_DATA_REPRESENTATION;
constexpr std::uint32_t kRevision = 0xAABBCCDD;
constexpr std::uint8_t kUnknownBranch = 99;

/// A reference record of a market, encoded; `discriminator` is where its
/// union's discriminator is, eight bytes after the revision.
struct EncodedRecord {
  std::vector<std::uint8_t> bytes;
  std::size_t discriminator = 0;
};

EncodedRecord encoded_market_record() {
  wire::Market market;
  market.name("MAIN");
  wire::ReferenceRecord record;
  record.id("1");
  record.revision(kRevision);
  record.body().market(market);

  wire::ReferenceRecordPubSubType support;
  const std::uint32_t size = support.calculate_serialized_size(&record, kRepresentation);
  eprosima::fastdds::rtps::SerializedPayload_t payload(size);
  EXPECT_TRUE(support.serialize(&record, payload, kRepresentation));
  EncodedRecord encoded{.bytes = {payload.data, payload.data + payload.length}};
  for (std::size_t i = 0; i + 4 <= encoded.bytes.size(); ++i) {
    std::uint32_t word = 0;
    std::memcpy(&word, &encoded.bytes[i], sizeof word);
    if (word == kRevision) {
      encoded.discriminator = i + 8;
    }
  }
  EXPECT_NE(encoded.discriminator, 0U);
  return encoded;
}

bool decode(const std::vector<std::uint8_t>& bytes, wire::ReferenceRecord& record) {
  wire::ReferenceRecordPubSubType support;
  eprosima::fastdds::rtps::SerializedPayload_t payload(static_cast<std::uint32_t>(bytes.size()));
  std::memcpy(payload.data, bytes.data(), bytes.size());
  payload.length = static_cast<std::uint32_t>(bytes.size());
  return support.deserialize(payload, &record);
}

// Why a union never gains a branch within a topic version: a reader built
// before the branch existed cannot read anything of the sample.
TEST(WireUnions, ASampleWithABranchTheReaderDoesNotKnowDoesNotDecode) {
  EncodedRecord encoded = encoded_market_record();
  wire::ReferenceRecord record;
  ASSERT_TRUE(decode(encoded.bytes, record));
  ASSERT_TRUE(well_formed(record));

  encoded.bytes[encoded.discriminator] = kUnknownBranch;
  EXPECT_FALSE(decode(encoded.bytes, record));
}

// Found by the wire_decode fuzz target: a union that ends after its
// discriminator decodes, with no branch, and still names its first branch.
TEST(WireUnions, AUnionThatIsOnlyADiscriminatorDecodesWithoutABranch) {
  EncodedRecord encoded = encoded_market_record();
  encoded.bytes[encoded.discriminator] = kUnknownBranch;
  encoded.bytes.resize(encoded.discriminator + 4);
  // The lengths that delimit the union and the record, now that they are shorter.
  encoded.bytes[encoded.discriminator - 4] = 4;
  encoded.bytes[4] = static_cast<std::uint8_t>(encoded.bytes.size() - 8);

  wire::ReferenceRecord record;
  ASSERT_TRUE(decode(encoded.bytes, record));
  EXPECT_EQ(record.body()._d(), wire::ReferenceKind::MARKET_RECORD);
  EXPECT_FALSE(has_branch(record.body()));
  EXPECT_FALSE(well_formed(record));
  // It cannot be written back either.
  wire::ReferenceRecordPubSubType support;
  EXPECT_EQ(support.calculate_serialized_size(&record, kRepresentation), 0U);
}

TEST(WireUnions, EveryTopicTypeWithAUnionIsCheckedForItsBranch) {
  wire::OrderRequest order;
  EXPECT_TRUE(well_formed(order));
  order.body()._default();
  EXPECT_FALSE(well_formed(order));

  wire::MarketDataUpdate update;
  EXPECT_TRUE(well_formed(update));
  update.body()._default();
  EXPECT_FALSE(well_formed(update));

  wire::ReferenceRecord record;
  EXPECT_TRUE(well_formed(record));
  record.body()._default();
  EXPECT_FALSE(well_formed(record));

  wire::ServiceRequest request;
  EXPECT_TRUE(well_formed(request));
  request.body()._default();
  EXPECT_FALSE(well_formed(request));

  wire::RetransmitReply retransmit;
  EXPECT_TRUE(well_formed(retransmit));
  retransmit.body()._default();
  EXPECT_FALSE(well_formed(retransmit));

  wire::ServiceReply reply;
  EXPECT_TRUE(well_formed(reply));
  reply.body()._default();
  EXPECT_FALSE(well_formed(reply));
}

TEST(WireUnions, AUnionInsideABranchIsCheckedToo) {
  wire::RetransmitReply retransmit;
  retransmit.body().update(wire::MarketDataUpdate{});
  EXPECT_TRUE(well_formed(retransmit));
  retransmit.body().update().body()._default();
  EXPECT_FALSE(well_formed(retransmit));

  wire::ServiceReply reply;
  reply.body().history(wire::HistoryPage{});
  EXPECT_TRUE(well_formed(reply));
  reply.body().history().rows()._default();
  EXPECT_FALSE(well_formed(reply));
}

TEST(WireUnions, TypesWithoutUnionsAreWellFormedOnceDecoded) {
  EXPECT_TRUE(well_formed(wire::ExecutionReport{}));
  EXPECT_TRUE(well_formed(wire::BookSnapshot{}));
  EXPECT_TRUE(well_formed(wire::RetransmitRequest{}));
  EXPECT_TRUE(well_formed(wire::EngineStatus{}));
  EXPECT_TRUE(well_formed(wire::AccountEvent{}));
}

// An enumerator added later is only a number to an older reader: it decodes,
// and it is written back unchanged.
TEST(WireEnums, AnEnumeratorTheReaderDoesNotKnowDecodesAsItsNumber) {
  wire::ExecutionReport report;
  // A value no enumerator has is the case under test.
  // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
  report.exec_type(static_cast<wire::ExecType>(77));
  wire::ExecutionReportPubSubType support;
  const std::uint32_t size = support.calculate_serialized_size(&report, kRepresentation);
  ASSERT_GT(size, 0U);
  eprosima::fastdds::rtps::SerializedPayload_t payload(size);
  ASSERT_TRUE(support.serialize(&report, payload, kRepresentation));
  wire::ExecutionReport decoded;
  ASSERT_TRUE(support.deserialize(payload, &decoded));
  EXPECT_EQ(static_cast<int>(decoded.exec_type()), 77);
}

}  // namespace
}  // namespace dse::dds

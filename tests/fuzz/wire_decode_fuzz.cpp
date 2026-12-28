#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#include <fastdds/dds/core/policy/QosPolicies.hpp>
#include <fastdds/rtps/common/SerializedPayload.hpp>

#include "dse/dds/wire.hpp"
#include "dse/wire/accountPubSubTypes.hpp"
#include "dse/wire/copyPubSubTypes.hpp"
#include "dse/wire/enginePubSubTypes.hpp"
#include "dse/wire/execPubSubTypes.hpp"
#include "dse/wire/firmsPubSubTypes.hpp"
#include "dse/wire/mdPubSubTypes.hpp"
#include "dse/wire/nodePubSubTypes.hpp"
#include "dse/wire/ordersPubSubTypes.hpp"
#include "dse/wire/refPubSubTypes.hpp"
#include "dse/wire/relayPubSubTypes.hpp"
#include "dse/wire/retransmitPubSubTypes.hpp"
#include "dse/wire/rpcPubSubTypes.hpp"
#include "dse/wire/snapshotPubSubTypes.hpp"

// Decoding of every topic type: any bytes either fail to decode or give a
// value that can be judged and handled without a crash. A value that is well
// formed (dse/dds/wire.hpp) either encodes to bytes that decode again, or is
// refused by the encoder (a sequence longer than its bound decodes, and is
// not written back). The first byte chooses the type.

namespace {

template <class Support, class Value>
void decode_and_encode(const std::uint8_t* data, std::size_t size) {
  Support support;
  eprosima::fastdds::rtps::SerializedPayload_t payload(static_cast<std::uint32_t>(size));
  std::memcpy(payload.data, data, size);
  payload.length = static_cast<std::uint32_t>(size);
  Value value;
  if (!support.deserialize(payload, &value) || !dse::dds::well_formed(value)) {
    return;
  }
  constexpr auto representation =
      eprosima::fastdds::dds::DataRepresentationId_t::XCDR_DATA_REPRESENTATION;
  const std::uint32_t encoded_size = support.calculate_serialized_size(&value, representation);
  if (encoded_size == 0) {
    return;
  }
  eprosima::fastdds::rtps::SerializedPayload_t encoded(encoded_size);
  if (!support.serialize(&value, encoded, representation)) {
    return;
  }
  Value again;
  if (!support.deserialize(encoded, &again)) {
    std::abort();
  }
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size);

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  using namespace dse::wire;
  // The type selector and at least one byte to decode: an empty payload has no buffer.
  if (size < 2) {
    return 0;
  }
  const std::uint8_t* const body = data + 1;
  const std::size_t body_size = size - 1;
  switch (data[0] % 17) {
    case 0:
      decode_and_encode<OrderRequestPubSubType, OrderRequest>(body, body_size);
      break;
    case 1:
      decode_and_encode<ExecutionReportPubSubType, ExecutionReport>(body, body_size);
      break;
    case 2:
      decode_and_encode<MarketDataUpdatePubSubType, MarketDataUpdate>(body, body_size);
      break;
    case 3:
      decode_and_encode<BookSnapshotPubSubType, BookSnapshot>(body, body_size);
      break;
    case 4:
      decode_and_encode<RetransmitRequestPubSubType, RetransmitRequest>(body, body_size);
      break;
    case 5:
      decode_and_encode<RetransmitReplyPubSubType, RetransmitReply>(body, body_size);
      break;
    case 6:
      decode_and_encode<EngineStatusPubSubType, EngineStatus>(body, body_size);
      break;
    case 7:
      decode_and_encode<ReferenceRecordPubSubType, ReferenceRecord>(body, body_size);
      break;
    case 8:
      decode_and_encode<ServiceRequestPubSubType, ServiceRequest>(body, body_size);
      break;
    case 9:
      decode_and_encode<ServiceReplyPubSubType, ServiceReply>(body, body_size);
      break;
    case 10:
      decode_and_encode<AccountEventPubSubType, AccountEvent>(body, body_size);
      break;
    case 11:
      decode_and_encode<RelayMessagePubSubType, RelayMessage>(body, body_size);
      break;
    case 12:
      decode_and_encode<GatewayTimesPubSubType, GatewayTimes>(body, body_size);
      break;
    case 13:
      decode_and_encode<FirmFiguresPubSubType, FirmFigures>(body, body_size);
      break;
    case 14:
      decode_and_encode<ResultChunkPubSubType, ResultChunk>(body, body_size);
      break;
    case 15:
      decode_and_encode<FloorSecondPubSubType, FloorSecond>(body, body_size);
      break;
    default:
      decode_and_encode<CopyMessagePubSubType, CopyMessage>(body, body_size);
      break;
  }
  return 0;
}

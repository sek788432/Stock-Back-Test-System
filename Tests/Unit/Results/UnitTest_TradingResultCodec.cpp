#include "TradingResultCodec.h"

#include "Bte/Core/CanonicalJson.h"

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace {

bte::core::Timestamp sampleTimestamp() {
  return bte::core::Timestamp{std::chrono::sys_days{std::chrono::year{2024} /
                                                    std::chrono::January / 2}};
}

TEST(TradingResultCodecTest, DescriptorRoundTripsWithExactSupportedPolicy) {
  const bte::results::TradingDescriptor descriptor{
      .modeVersion = 1,
      .startMode = bte::results::TradingStartMode::randomDayBlind,
      .resolvedStartBarIndex = 12,
      .resolvedStartTimestamp = sampleTimestamp(),
      .initialCapitalMicrodollars = 12'345'000'000,
  };
  const auto encoded =
      bte::results::detail::serializeTradingDescriptor(descriptor);
  ASSERT_TRUE(encoded.ok()) << encoded.error().message;
  const auto decoded =
      bte::results::detail::parseTradingDescriptor(encoded.value());
  ASSERT_TRUE(decoded.ok()) << decoded.error().message;
  EXPECT_EQ(decoded.value(), descriptor);
}

TEST(TradingResultCodecTest,
     TypedRecordVariantsRoundTripAndRejectMalformedFields) {
  using namespace bte::results;
  const std::array<TradingRecordPayload, 6> payloads{
      TradingActionRecord{.actionOrdinal = 0,
                          .sourceBarIndex = 12,
                          .effectiveBarIndex = 13,
                          .kind = TradingActionKind::buyShares,
                          .orderId = "order-1",
                          .side = OrderSide::buy,
                          .quantityShares = 5,
                          .stopLossNanodollars = std::nullopt,
                          .takeProfitNanodollars = std::nullopt},
      TradingOrderRecord{.orderId = "order-1",
                         .revision = 1,
                         .replacesOrderId = std::nullopt,
                         .role = TradingOrderRole::entry,
                         .side = OrderSide::buy,
                         .type = TradingOrderType::market,
                         .quantityShares = 5,
                         .activationBarIndex = 13,
                         .status = TradingOrderStatus::filled,
                         .reason = std::nullopt},
      TradingFillRecord{.fillId = "fill-1",
                        .orderId = "order-1",
                        .sourceBarIndex = 13,
                        .side = OrderSide::buy,
                        .quantityShares = 5,
                        .priceNanodollars = 10'010'000'000,
                        .notionalMicrodollars = 50'050'000,
                        .feeMicrodollars = 0,
                        .slippageMicrodollars = 50'000,
                        .reason = TradingFillReason::nextBarOpen},
      TradingPortfolioRecord{.sourceBarIndex = 13,
                             .cashMicrodollars = 49'950'000,
                             .positionShares = 5,
                             .openBasisMicrodollars = 50'050'000,
                             .markPriceNanodollars = 10'000'000'000,
                             .marketValueMicrodollars = 50'000'000,
                             .equityMicrodollars = 99'950'000,
                             .realizedPnlMicrodollars = 0,
                             .unrealizedPnlMicrodollars = -50'000,
                             .totalPnlMicrodollars = -50'000,
                             .returnPartsPerBillion = -500'000},
      TradingWarningRecord{.sourceBarIndex = 13,
                           .code = "ambiguous-protection",
                           .text = "Stop executed when both levels touched"},
      TradingTerminalRecord{.reason = TradingTerminalReason::userEnded,
                            .finalBarIndex = 13}};

  for (std::size_t index = 0; index < payloads.size(); ++index) {
    const TradingRecord record{.sequence = index,
                               .timestamp = sampleTimestamp(),
                               .payload = payloads.at(index)};
    const auto encoded = detail::serializeTradingRecord(record);
    ASSERT_TRUE(encoded.ok()) << encoded.error().message;
    const auto decoded = detail::parseTradingRecord(
        record.sequence, record.timestamp, encoded.value());
    ASSERT_TRUE(decoded.ok())
        << decoded.error().message << " JSON: " << encoded.value();
    EXPECT_EQ(decoded.value(), record);

    const auto parsed = bte::core::parseCanonicalJson(encoded.value());
    ASSERT_TRUE(parsed.ok());
    for (auto field = parsed.value().begin(); field != parsed.value().end();
         ++field) {
      SCOPED_TRACE(field.key());
      auto missing = parsed.value();
      missing.erase(field.key());
      const auto withoutField = bte::core::serializeCanonicalJson(missing);
      ASSERT_TRUE(withoutField.ok());
      EXPECT_FALSE(detail::parseTradingRecord(record.sequence, record.timestamp,
                                              withoutField.value())
                       .ok());
      auto invalidType = parsed.value();
      invalidType[field.key()] = nlohmann::json::array();
      const auto malformed = bte::core::serializeCanonicalJson(invalidType);
      ASSERT_TRUE(malformed.ok());
      const auto rejected = detail::parseTradingRecord(
          record.sequence, record.timestamp, malformed.value());
      ASSERT_FALSE(rejected.ok());
      EXPECT_EQ(rejected.error().code, bte::core::ErrorCode::invalidArgument);
    }
  }
}

TEST(TradingResultCodecTest, RejectsUnknownFieldsAndUnsupportedPolicies) {
  using namespace bte::results;
  TradingRecord record{.sequence = 0,
                       .timestamp = sampleTimestamp(),
                       .payload = TradingWarningRecord{.sourceBarIndex = 1,
                                                       .code = "test",
                                                       .text = "warning"}};
  const auto encoded = detail::serializeTradingRecord(record);
  ASSERT_TRUE(encoded.ok());
  auto parsed = bte::core::parseCanonicalJson(encoded.value());
  ASSERT_TRUE(parsed.ok());
  auto document = parsed.value();
  document["unexpected"] = true;
  const auto malformed = bte::core::serializeCanonicalJson(document);
  ASSERT_TRUE(malformed.ok());
  EXPECT_FALSE(detail::parseTradingRecord(record.sequence, record.timestamp,
                                          malformed.value())
                   .ok());

  auto unsupported = TradingDescriptor{};
  unsupported.pricePolicy = "unknown-policy";
  EXPECT_FALSE(detail::serializeTradingDescriptor(unsupported).ok());
}

TEST(TradingResultCodecTest, RejectsInvalidCanonicalIdentity) {
  using namespace bte::results;
  constexpr std::uint64_t maximumIndex = 9'007'199'254'740'991ULL;
  TradingRecord record{
      .sequence = maximumIndex,
      .timestamp = sampleTimestamp(),
      .payload = TradingWarningRecord{
          .sourceBarIndex = maximumIndex, .code = "test", .text = "warning"}};
  const auto encoded = detail::serializeTradingRecord(record);
  ASSERT_TRUE(encoded.ok());
  EXPECT_TRUE(detail::parseTradingRecord(record.sequence, record.timestamp,
                                         encoded.value())
                  .ok());
  EXPECT_FALSE(detail::parseTradingRecord(record.sequence - 1, record.timestamp,
                                          encoded.value())
                   .ok());
  EXPECT_FALSE(detail::parseTradingRecord(
                   record.sequence, record.timestamp + std::chrono::seconds{1},
                   encoded.value())
                   .ok());
  EXPECT_FALSE(
      detail::parseTradingRecord(record.sequence, record.timestamp, "{").ok());
  EXPECT_FALSE(detail::parseTradingRecord(record.sequence, record.timestamp,
                                          " " + encoded.value())
                   .ok());
  record.sequence += 1;
  EXPECT_FALSE(detail::serializeTradingRecord(record).ok());
  record.sequence = 0;
  record.payload = TradingTerminalRecord{
      .reason = static_cast<TradingTerminalReason>(255), .finalBarIndex = 0};
  EXPECT_FALSE(detail::serializeTradingRecord(record).ok());

  auto invalidAction = TradingActionRecord{};
  invalidAction.kind = static_cast<TradingActionKind>(255);
  record.payload = invalidAction;
  EXPECT_FALSE(detail::serializeTradingRecord(record).ok());
  auto invalidOrder = TradingOrderRecord{};
  invalidOrder.side = OrderSide::none;
  record.payload = invalidOrder;
  EXPECT_FALSE(detail::serializeTradingRecord(record).ok());
  auto invalidFill = TradingFillRecord{};
  invalidFill.side = OrderSide::none;
  record.payload = invalidFill;
  EXPECT_FALSE(detail::serializeTradingRecord(record).ok());

  const TradingDescriptor descriptor{.resolvedStartBarIndex = maximumIndex,
                                     .resolvedStartTimestamp =
                                         sampleTimestamp(),
                                     .initialCapitalMicrodollars = 1};
  const auto encodedDescriptor = detail::serializeTradingDescriptor(descriptor);
  ASSERT_TRUE(encodedDescriptor.ok());
  const auto parsed = bte::core::parseCanonicalJson(encodedDescriptor.value());
  ASSERT_TRUE(parsed.ok());
  EXPECT_FALSE(detail::parseTradingDescriptor("{").ok());
  EXPECT_FALSE(
      detail::parseTradingDescriptor(" " + encodedDescriptor.value()).ok());
  for (const auto *field : {"startMode", "initialCapitalMicrodollars",
                            "resolvedStartBarIndex", "modeVersion"}) {
    SCOPED_TRACE(field);
    auto bad = parsed.value();
    bad[field] = "unsupported";
    const auto malformed = bte::core::serializeCanonicalJson(bad);
    ASSERT_TRUE(malformed.ok());
    EXPECT_FALSE(detail::parseTradingDescriptor(malformed.value()).ok());
  }
  for (const auto &index : {nlohmann::json(-1), nlohmann::json(1.25)}) {
    auto bad = parsed.value();
    bad["resolvedStartBarIndex"] = index;
    const auto malformed = bte::core::serializeCanonicalJson(bad);
    ASSERT_TRUE(malformed.ok());
    EXPECT_FALSE(detail::parseTradingDescriptor(malformed.value()).ok());
  }
  auto futureVersion = parsed.value();
  futureVersion["modeVersion"] = 3U;
  const auto newer = bte::core::serializeCanonicalJson(futureVersion);
  ASSERT_TRUE(newer.ok());
  EXPECT_FALSE(detail::parseTradingDescriptor(newer.value()).ok());
  auto versionTwo = descriptor;
  versionTwo.modeVersion = 2U;
  const auto encodedTwo = detail::serializeTradingDescriptor(versionTwo);
  ASSERT_TRUE(encodedTwo.ok());
  const auto parsedTwo = detail::parseTradingDescriptor(encodedTwo.value());
  ASSERT_TRUE(parsedTwo.ok());
  EXPECT_EQ(parsedTwo.value(), versionTwo);
}

} // namespace

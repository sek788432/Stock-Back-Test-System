#include "ManualTradingResultCodec.h"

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

TEST(ManualTradingResultCodecTest,
     DescriptorRoundTripsWithExactSupportedPolicy) {
  const bte::results::ManualTradingDescriptor descriptor{
      .modeVersion = 1,
      .startMode = bte::results::ManualTradingStartMode::randomDayBlind,
      .resolvedStartBarIndex = 12,
      .resolvedStartTimestamp = sampleTimestamp(),
      .initialCapitalMicrodollars = 12'345'000'000,
  };
  const auto encoded =
      bte::results::detail::serializeManualTradingDescriptor(descriptor);
  ASSERT_TRUE(encoded.ok()) << encoded.error().message;
  const auto decoded =
      bte::results::detail::parseManualTradingDescriptor(encoded.value());
  ASSERT_TRUE(decoded.ok()) << decoded.error().message;
  EXPECT_EQ(decoded.value(), descriptor);
}

TEST(ManualTradingResultCodecTest,
     TypedRecordVariantsRoundTripAndRejectMalformedFields) {
  using namespace bte::results;
  const std::array<ManualTradingRecordPayload, 6> payloads{
      ManualTradingActionRecord{.actionOrdinal = 0,
                                .sourceBarIndex = 12,
                                .effectiveBarIndex = 13,
                                .kind = ManualTradingActionKind::buyShares,
                                .orderId = "order-1",
                                .side = OrderSide::buy,
                                .quantityShares = 5,
                                .stopLossNanodollars = std::nullopt,
                                .takeProfitNanodollars = std::nullopt},
      ManualTradingOrderRecord{.orderId = "order-1",
                               .revision = 1,
                               .replacesOrderId = std::nullopt,
                               .role = ManualTradingOrderRole::entry,
                               .side = OrderSide::buy,
                               .type = ManualTradingOrderType::market,
                               .quantityShares = 5,
                               .activationBarIndex = 13,
                               .status = ManualTradingOrderStatus::filled,
                               .reason = std::nullopt},
      ManualTradingFillRecord{.fillId = "fill-1",
                              .orderId = "order-1",
                              .sourceBarIndex = 13,
                              .side = OrderSide::buy,
                              .quantityShares = 5,
                              .priceNanodollars = 10'010'000'000,
                              .notionalMicrodollars = 50'050'000,
                              .feeMicrodollars = 0,
                              .slippageMicrodollars = 50'000,
                              .reason = ManualTradingFillReason::nextBarOpen},
      ManualTradingPortfolioRecord{.sourceBarIndex = 13,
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
      ManualTradingWarningRecord{.sourceBarIndex = 13,
                                 .code = "ambiguous-protection",
                                 .text =
                                     "Stop executed when both levels touched"},
      ManualTradingTerminalRecord{.reason =
                                      ManualTradingTerminalReason::userEnded,
                                  .finalBarIndex = 13}};

  for (std::size_t index = 0; index < payloads.size(); ++index) {
    const ManualTradingRecord record{.sequence = index,
                                     .timestamp = sampleTimestamp(),
                                     .payload = payloads.at(index)};
    const auto encoded = detail::serializeManualTradingRecord(record);
    ASSERT_TRUE(encoded.ok()) << encoded.error().message;
    const auto decoded = detail::parseManualTradingRecord(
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
      EXPECT_FALSE(detail::parseManualTradingRecord(
                       record.sequence, record.timestamp, withoutField.value())
                       .ok());
      auto invalidType = parsed.value();
      invalidType[field.key()] = nlohmann::json::array();
      const auto malformed = bte::core::serializeCanonicalJson(invalidType);
      ASSERT_TRUE(malformed.ok());
      const auto rejected = detail::parseManualTradingRecord(
          record.sequence, record.timestamp, malformed.value());
      ASSERT_FALSE(rejected.ok());
      EXPECT_EQ(rejected.error().code, bte::core::ErrorCode::invalidArgument);
    }
  }
}

TEST(ManualTradingResultCodecTest, RejectsUnknownFieldsAndUnsupportedPolicies) {
  using namespace bte::results;
  ManualTradingRecord record{
      .sequence = 0,
      .timestamp = sampleTimestamp(),
      .payload = ManualTradingWarningRecord{
          .sourceBarIndex = 1, .code = "test", .text = "warning"}};
  const auto encoded = detail::serializeManualTradingRecord(record);
  ASSERT_TRUE(encoded.ok());
  auto parsed = bte::core::parseCanonicalJson(encoded.value());
  ASSERT_TRUE(parsed.ok());
  auto document = parsed.value();
  document["unexpected"] = true;
  const auto malformed = bte::core::serializeCanonicalJson(document);
  ASSERT_TRUE(malformed.ok());
  EXPECT_FALSE(detail::parseManualTradingRecord(
                   record.sequence, record.timestamp, malformed.value())
                   .ok());

  auto unsupported = ManualTradingDescriptor{};
  unsupported.pricePolicy = "unknown-policy";
  EXPECT_FALSE(detail::serializeManualTradingDescriptor(unsupported).ok());
}

TEST(ManualTradingResultCodecTest, RejectsInvalidCanonicalIdentity) {
  using namespace bte::results;
  constexpr std::uint64_t maximumIndex = 9'007'199'254'740'991ULL;
  ManualTradingRecord record{
      .sequence = maximumIndex,
      .timestamp = sampleTimestamp(),
      .payload = ManualTradingWarningRecord{
          .sourceBarIndex = maximumIndex, .code = "test", .text = "warning"}};
  const auto encoded = detail::serializeManualTradingRecord(record);
  ASSERT_TRUE(encoded.ok());
  EXPECT_TRUE(detail::parseManualTradingRecord(
                  record.sequence, record.timestamp, encoded.value())
                  .ok());
  EXPECT_FALSE(detail::parseManualTradingRecord(
                   record.sequence - 1, record.timestamp, encoded.value())
                   .ok());
  EXPECT_FALSE(detail::parseManualTradingRecord(
                   record.sequence, record.timestamp + std::chrono::seconds{1},
                   encoded.value())
                   .ok());
  EXPECT_FALSE(
      detail::parseManualTradingRecord(record.sequence, record.timestamp, "{")
          .ok());
  EXPECT_FALSE(detail::parseManualTradingRecord(
                   record.sequence, record.timestamp, " " + encoded.value())
                   .ok());
  record.sequence += 1;
  EXPECT_FALSE(detail::serializeManualTradingRecord(record).ok());
  record.sequence = 0;
  record.payload = ManualTradingTerminalRecord{
      .reason = static_cast<ManualTradingTerminalReason>(255),
      .finalBarIndex = 0};
  EXPECT_FALSE(detail::serializeManualTradingRecord(record).ok());

  auto invalidAction = ManualTradingActionRecord{};
  invalidAction.kind = static_cast<ManualTradingActionKind>(255);
  record.payload = invalidAction;
  EXPECT_FALSE(detail::serializeManualTradingRecord(record).ok());
  auto invalidOrder = ManualTradingOrderRecord{};
  invalidOrder.side = OrderSide::none;
  record.payload = invalidOrder;
  EXPECT_FALSE(detail::serializeManualTradingRecord(record).ok());
  auto invalidFill = ManualTradingFillRecord{};
  invalidFill.side = OrderSide::none;
  record.payload = invalidFill;
  EXPECT_FALSE(detail::serializeManualTradingRecord(record).ok());

  const ManualTradingDescriptor descriptor{
      .resolvedStartBarIndex = maximumIndex,
      .resolvedStartTimestamp = sampleTimestamp(),
      .initialCapitalMicrodollars = 1};
  const auto encodedDescriptor =
      detail::serializeManualTradingDescriptor(descriptor);
  ASSERT_TRUE(encodedDescriptor.ok());
  const auto parsed = bte::core::parseCanonicalJson(encodedDescriptor.value());
  ASSERT_TRUE(parsed.ok());
  EXPECT_FALSE(detail::parseManualTradingDescriptor("{").ok());
  EXPECT_FALSE(
      detail::parseManualTradingDescriptor(" " + encodedDescriptor.value())
          .ok());
  for (const auto *field : {"startMode", "initialCapitalMicrodollars",
                            "resolvedStartBarIndex", "modeVersion"}) {
    SCOPED_TRACE(field);
    auto bad = parsed.value();
    bad[field] = "unsupported";
    const auto malformed = bte::core::serializeCanonicalJson(bad);
    ASSERT_TRUE(malformed.ok());
    EXPECT_FALSE(detail::parseManualTradingDescriptor(malformed.value()).ok());
  }
  for (const auto &index : {nlohmann::json(-1), nlohmann::json(1.25)}) {
    auto bad = parsed.value();
    bad["resolvedStartBarIndex"] = index;
    const auto malformed = bte::core::serializeCanonicalJson(bad);
    ASSERT_TRUE(malformed.ok());
    EXPECT_FALSE(detail::parseManualTradingDescriptor(malformed.value()).ok());
  }
  auto futureVersion = parsed.value();
  futureVersion["modeVersion"] = 2U;
  const auto newer = bte::core::serializeCanonicalJson(futureVersion);
  ASSERT_TRUE(newer.ok());
  EXPECT_FALSE(detail::parseManualTradingDescriptor(newer.value()).ok());
}

} // namespace

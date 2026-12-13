#include "Bte/Bindings/ManualTradingIndicators.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <vector>

namespace {

bte::core::Bar makeBar(const int index) {
  const auto close = 10.0 + static_cast<double>(index);
  return {.ts = bte::core::Timestamp{std::chrono::sys_days{
                                         std::chrono::year{2024} / 1 / 1} +
                                     std::chrono::hours{index}},
          .open = close,
          .high = close + 1.0,
          .low = close - 1.0,
          .close = close,
          .volume = 1'000.0};
}

std::vector<bte::core::Bar> makeBars(const int count) {
  std::vector<bte::core::Bar> bars;
  bars.reserve(static_cast<std::size_t>(count));
  for (auto index = 0; index < count; ++index) {
    bars.push_back(makeBar(index));
  }
  return bars;
}

} // namespace

TEST(ManualTradingIndicatorsTest,
     LateOverlayUsesFixedSeedAndStreamsOnlyTheNextReachedBar) {
  const auto bars = makeBars(40);
  auto session = bte::bindings::ManualTradingIndicators::start(bars, 25U, 22U);
  ASSERT_TRUE(session.ok()) << session.error().message;

  const auto seeded =
      session.value()->enable(bte::bindings::ManualIndicatorId::sma20);
  ASSERT_TRUE(seeded.ok()) << seeded.error().message;
  ASSERT_EQ(seeded.value().size(), 4U);
  EXPECT_EQ(seeded.value().front().timestamp, bars[22].ts);
  EXPECT_DOUBLE_EQ(seeded.value().front().value, 10.0 + 12.5);
  EXPECT_EQ(seeded.value().back().timestamp, bars[25].ts);
  EXPECT_DOUBLE_EQ(seeded.value().back().value, 10.0 + 15.5);

  const auto next = session.value()->advance(bars[26]);
  ASSERT_TRUE(next.ok()) << next.error().message;
  ASSERT_EQ(next.value().size(), 1U);
  EXPECT_EQ(next.value().front().timestamp, bars[26].ts);
  EXPECT_DOUBLE_EQ(next.value().front().value, 10.0 + 16.5);
}

TEST(ManualTradingIndicatorsTest,
     MultiOutputIndicatorsKeepOneOutputPointPerLineAndCanBeRebuilt) {
  const auto bars = makeBars(60);
  auto session = bte::bindings::ManualTradingIndicators::start(bars, 59U, 60U);
  ASSERT_TRUE(session.ok());

  const auto macd =
      session.value()->enable(bte::bindings::ManualIndicatorId::macd);
  ASSERT_TRUE(macd.ok());
  ASSERT_FALSE(macd.value().empty());
  for (const auto output : {bte::bindings::ManualIndicatorOutput::value,
                            bte::bindings::ManualIndicatorOutput::signal,
                            bte::bindings::ManualIndicatorOutput::histogram}) {
    EXPECT_GT(std::ranges::count_if(macd.value(),
                                    [output](const auto &point) {
                                      return point.output == output;
                                    }),
              0);
  }
  EXPECT_FALSE(
      session.value()->enable(bte::bindings::ManualIndicatorId::macd).ok());
  session.value()->disable(bte::bindings::ManualIndicatorId::macd);
  const auto rebuilt =
      session.value()->enable(bte::bindings::ManualIndicatorId::macd);
  ASSERT_TRUE(rebuilt.ok());
  EXPECT_EQ(rebuilt.value(), macd.value());
}

TEST(ManualTradingIndicatorsTest, RejectsInvalidSeedAndStaleBars) {
  const auto bars = makeBars(4);
  EXPECT_FALSE(bte::bindings::ManualTradingIndicators::start(bars, 4U).ok());
  auto session = bte::bindings::ManualTradingIndicators::start(bars, 2U);
  ASSERT_TRUE(session.ok());
  EXPECT_FALSE(session.value()->advance(bars[2]).ok());
}

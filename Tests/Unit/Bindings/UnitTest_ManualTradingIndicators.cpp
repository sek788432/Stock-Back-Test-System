#include "Bte/Bindings/ManualTradingIndicators.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <limits>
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
  auto bars = makeBars(4);
  EXPECT_FALSE(bte::bindings::ManualTradingIndicators::start({}, 0U).ok());
  EXPECT_FALSE(bte::bindings::ManualTradingIndicators::start(bars, 4U).ok());
  EXPECT_FALSE(
      bte::bindings::ManualTradingIndicators::start(bars, 2U, 0U).ok());
  auto session = bte::bindings::ManualTradingIndicators::start(bars, 2U);
  ASSERT_TRUE(session.ok());
  EXPECT_FALSE(session.value()->advance(bars[2]).ok());
  const auto unknown = session.value()->enable(
      static_cast<bte::bindings::ManualIndicatorId>(255));
  ASSERT_FALSE(unknown.ok());
  EXPECT_EQ(unknown.error().code, bte::core::ErrorCode::invalidArgument);
  auto invalid = bars[3];
  invalid.high = invalid.low - 1.0;
  EXPECT_FALSE(session.value()->advance(invalid).ok());
  EXPECT_TRUE(session.value()->advance(bars[3]).ok());

  bars[2].ts = bars[1].ts;
  const auto repeated = bte::bindings::ManualTradingIndicators::start(bars, 2U);
  ASSERT_FALSE(repeated.ok());
  EXPECT_EQ(repeated.error().code, bte::core::ErrorCode::invalidArgument);
  bars[2] = invalid;
  EXPECT_FALSE(bte::bindings::ManualTradingIndicators::start(bars, 2U).ok());
}

TEST(ManualTradingIndicatorsTest, RejectsAnUnrepresentableIndicatorOutput) {
  using bte::bindings::ManualIndicatorId;
  auto bars = makeBars(20);
  constexpr auto huge = std::numeric_limits<double>::max();
  for (std::size_t index = 10; index < bars.size(); ++index) {
    auto &bar = bars[index];
    bar.open = huge;
    bar.high = huge;
    bar.low = huge;
    bar.close = huge;
  }
  auto seeded = bte::bindings::ManualTradingIndicators::start(bars, 19U);
  ASSERT_TRUE(seeded.ok());
  const auto failed = seeded.value()->enable(ManualIndicatorId::bollinger20);
  ASSERT_FALSE(failed.ok());
  EXPECT_EQ(failed.error().code, bte::core::ErrorCode::invalidArgument);
  EXPECT_TRUE(seeded.value()->enable(ManualIndicatorId::sma20).ok());

  auto streaming = bte::bindings::ManualTradingIndicators::start(bars, 18U);
  ASSERT_TRUE(streaming.ok());
  const auto warmed = streaming.value()->enable(ManualIndicatorId::bollinger20);
  ASSERT_TRUE(warmed.ok());
  EXPECT_TRUE(warmed.value().empty());
  const auto advanced = streaming.value()->advance(bars.back());
  ASSERT_FALSE(advanced.ok());
  EXPECT_EQ(advanced.error().code, bte::core::ErrorCode::invalidArgument);
}

TEST(ManualTradingIndicatorsTest,
     EnabledOverlaysAndOscillatorsTrackReachedBar) {
  using bte::bindings::ManualIndicatorId;
  using bte::bindings::ManualIndicatorOutput;

  const auto bars = makeBars(61);
  auto session = bte::bindings::ManualTradingIndicators::start(bars, 59U);
  ASSERT_TRUE(session.ok());
  for (const auto indicator :
       {ManualIndicatorId::sma50, ManualIndicatorId::ema20,
        ManualIndicatorId::bollinger20, ManualIndicatorId::rsi14,
        ManualIndicatorId::stochastic14}) {
    const auto seeded = session.value()->enable(indicator);
    ASSERT_TRUE(seeded.ok());
    ASSERT_FALSE(seeded.value().empty());
    EXPECT_EQ(seeded.value().back().timestamp, bars[59].ts);
  }

  const auto frame = session.value()->advance(bars[60]);
  ASSERT_TRUE(frame.ok());
  ASSERT_EQ(frame.value().size(), 8U);
  const auto check = [&](ManualIndicatorId indicator,
                         ManualIndicatorOutput output, double expected) {
    const auto point =
        std::ranges::find_if(frame.value(), [&](const auto &item) {
          return item.id == indicator && item.output == output;
        });
    ASSERT_NE(point, frame.value().end());
    EXPECT_EQ(point->timestamp, bars[60].ts);
    EXPECT_NEAR(point->value, expected, 1e-9);
  };
  check(ManualIndicatorId::sma50, ManualIndicatorOutput::value, 45.5);
  check(ManualIndicatorId::ema20, ManualIndicatorOutput::value, 60.5);
  const double deviation = 2.0 * std::sqrt(33.25);
  check(ManualIndicatorId::bollinger20, ManualIndicatorOutput::upper,
        60.5 + deviation);
  check(ManualIndicatorId::bollinger20, ManualIndicatorOutput::middle, 60.5);
  check(ManualIndicatorId::bollinger20, ManualIndicatorOutput::lower,
        60.5 - deviation);
  check(ManualIndicatorId::rsi14, ManualIndicatorOutput::value, 100.0);
  check(ManualIndicatorId::stochastic14, ManualIndicatorOutput::percentK,
        100.0 * 14.0 / 15.0);
  check(ManualIndicatorId::stochastic14, ManualIndicatorOutput::percentD,
        100.0 * 14.0 / 15.0);
}

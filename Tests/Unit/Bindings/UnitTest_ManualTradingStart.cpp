#include "Bte/Bindings/ManualTradingStart.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <set>
#include <vector>

namespace {

using namespace std::chrono;

bte::core::Bar barAt(const sys_days day, const hours hour = hours{0}) {
  return {.ts = bte::core::Timestamp{day + hour},
          .open = 10.0,
          .high = 11.0,
          .low = 9.0,
          .close = 10.0,
          .volume = 100.0};
}

const std::vector<bte::core::Bar> &unequalDayBars() {
  static const auto bars = [] {
    const auto first = sys_days{year{2024} / January / 2};
    const auto second = sys_days{year{2024} / January / 3};
    const auto third = sys_days{year{2024} / January / 4};
    return std::vector<bte::core::Bar>{
        barAt(first, hours{1}), barAt(first, hours{2}), barAt(first, hours{3}),
        barAt(second, hours{1}), barAt(third, hours{1}),
        barAt(third, hours{2})};
  }();
  return bars;
}

TEST(ManualTradingStartTest, RequestedDateResolvesForwardToFirstEligibleDataDay) {
  const auto requested = sys_days{year{2024} / January / 3};
  const auto resolved = bte::bindings::resolveManualTradingDate(
      unequalDayBars(), bte::core::Timestamp{requested});

  ASSERT_TRUE(resolved.ok()) << resolved.error().message;
  EXPECT_EQ(resolved.value().barIndex, 3U);
  EXPECT_EQ(resolved.value().utcDayOffset,
            (sys_days{year{2024} / January / 3}.time_since_epoch().count()));
}

TEST(ManualTradingStartTest, RequestedDateRejectsNonUtcMidnight) {
  const auto requested =
      sys_days{year{2024} / January / 2} + hours{1};
  const auto resolved = bte::bindings::resolveManualTradingDate(
      unequalDayBars(), bte::core::Timestamp{requested});

  ASSERT_FALSE(resolved.ok());
  EXPECT_EQ(resolved.error().code, bte::core::ErrorCode::invalidArgument);
}

TEST(ManualTradingStartTest, RequestedDateAndRandomDayRejectMissingFutureBar) {
  const auto requested = sys_days{year{2024} / January / 5};
  const auto resolved = bte::bindings::resolveManualTradingDate(
      unequalDayBars(), bte::core::Timestamp{requested});
  const auto empty = bte::bindings::chooseRandomManualTradingDay({}, 7U);
  const std::vector<bte::core::Bar> oneBar{unequalDayBars().front()};
  const auto single = bte::bindings::chooseRandomManualTradingDay(oneBar, 7U);

  EXPECT_FALSE(resolved.ok());
  EXPECT_FALSE(empty.ok());
  EXPECT_FALSE(single.ok());
  EXPECT_EQ(empty.error().code, bte::core::ErrorCode::dataUnavailable);
}

TEST(ManualTradingStartTest, SnapshotLoaderRejectsEmptySymbolBeforeOpeningData) {
  const auto loaded = bte::bindings::loadManualTradingData({}, {}, {});

  ASSERT_FALSE(loaded.ok());
  EXPECT_EQ(loaded.error().code, bte::core::ErrorCode::invalidArgument);
}

TEST(ManualTradingStartTest, RandomDayIsDeterministicAndSamplesDistinctDays) {
  const auto &bars = unequalDayBars();
  const auto first = bte::bindings::chooseRandomManualTradingDay(bars, 13U);
  const auto repeated = bte::bindings::chooseRandomManualTradingDay(bars, 13U);

  ASSERT_TRUE(first.ok());
  ASSERT_TRUE(repeated.ok());
  EXPECT_EQ(first.value(), repeated.value());
  EXPECT_TRUE(first.value().barIndex == 0U || first.value().barIndex == 3U ||
              first.value().barIndex == 4U);

  std::set<std::size_t> sampledDayIndexes;
  for (std::uint64_t seed = 0U; seed < 100U; ++seed) {
    const auto selected =
        bte::bindings::chooseRandomManualTradingDay(bars, seed);
    ASSERT_TRUE(selected.ok());
    EXPECT_TRUE(selected.value().barIndex == 0U ||
                selected.value().barIndex == 3U ||
                selected.value().barIndex == 4U);
    sampledDayIndexes.insert(selected.value().barIndex);
  }
  EXPECT_EQ(sampledDayIndexes, (std::set<std::size_t>{0U, 3U, 4U}));
}

} // namespace

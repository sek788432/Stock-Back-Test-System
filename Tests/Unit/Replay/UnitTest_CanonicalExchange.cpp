#include "Bte/Bindings/ResultReplay.h"
#include "Bte/Core/Time.h"
#include "Bte/Results/ResultStore.h"

#include <gtest/gtest.h>

#include <QString>
#include <QTemporaryDir>
#include <QtGlobal>

#include <array>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <string>
#include <utility>

namespace {

TEST(CanonicalExchange, reopensFrozenRecordsAndReplaysRetainedSegments) {
  const auto importDirectory = qEnvironmentVariable("BTE_CANONICAL_IMPORT");
  ASSERT_FALSE(importDirectory.isEmpty());
  const auto root = std::filesystem::path{importDirectory.toStdU16String()};
  auto store = bte::results::ResultStore::open(root / "Results", root / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  const auto listed = store.value()->list();
  ASSERT_TRUE(listed.ok()) << listed.error().message;
  ASSERT_EQ(listed.value().size(), 1U);
  const auto resultId = listed.value().front().resultId;
  const auto opened = store.value()->openResult(resultId);
  ASSERT_TRUE(opened.ok()) << opened.error().message;
  EXPECT_EQ(opened.value().canonicalResultHash,
            "58a417196a79d53ed986cfa227ff5e2bf97f618a618763bed0417669b157cec9");
  EXPECT_EQ(opened.value().records.size(), 19U);
  auto replay = bte::bindings::ResultReplay::open(
      root / "Results", root / "Data", resultId,
      bte::bindings::ResultReplayTimeframe::hourly);
  ASSERT_TRUE(replay.ok()) << replay.error().message;
  ASSERT_EQ(replay.value()->totalFrames(), 5U);
  constexpr auto expectedHours = std::array{0, 1, 3, 4, 6};
  constexpr auto expectedShares = std::array{0, 10, 0, 10, 0};
  for (std::size_t index = 0; index < expectedHours.size(); ++index) {
    const auto &frame = replay.value()->timeline()[index];
    const auto timestamp = bte::core::Timestamp{
        std::chrono::sys_days{std::chrono::year{2024} / 1 / 2} +
        std::chrono::hours{expectedHours[index]}};
    EXPECT_EQ(frame.candle.ts, timestamp);
    EXPECT_EQ(frame.portfolio.positionShares, expectedShares[index]);
    EXPECT_EQ(frame.fills.size(), index == 0 ? 0U : 1U);
  }
  EXPECT_DOUBLE_EQ(replay.value()->timeline().back().portfolio.equity, 9'999.6);
}

TEST(CanonicalExchange, refusesMissingSegmentsAndCorruptResults) {
  const auto importDirectory = qEnvironmentVariable("BTE_CANONICAL_IMPORT");
  ASSERT_FALSE(importDirectory.isEmpty());
  const auto source = std::filesystem::path{importDirectory.toStdU16String()};
  QTemporaryDir copies;
  ASSERT_TRUE(copies.isValid());
  const auto copyRoot = std::filesystem::path{copies.path().toStdU16String()};
  const auto missing = copyRoot / "MissingSegments";
  const auto corrupt = copyRoot / "CorruptResult";
  for (const auto &destination : {missing, corrupt}) {
    std::filesystem::copy(source, destination,
                          std::filesystem::copy_options::recursive);
  }

  auto store =
      bte::results::ResultStore::open(missing / "Results", missing / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  const auto listed = store.value()->list();
  ASSERT_TRUE(listed.ok()) << listed.error().message;
  ASSERT_EQ(listed.value().size(), 1U);
  const auto resultId = listed.value().front().resultId;
  std::move(store).value().reset();

  ASSERT_GT(std::filesystem::remove_all(missing / "Data" / "Segments"), 0U);
  EXPECT_FALSE(bte::bindings::ResultReplay::open(
                   missing / "Results", missing / "Data", resultId,
                   bte::bindings::ResultReplayTimeframe::hourly)
                   .ok());

  const auto artifact =
      corrupt / "Results" / "Results" / (resultId + ".bteresult");
  ASSERT_TRUE(std::filesystem::is_regular_file(artifact));
  {
    std::ofstream output{artifact, std::ios::binary | std::ios::trunc};
    ASSERT_TRUE(output.is_open());
    output << "corrupt result";
    ASSERT_TRUE(output.good());
  }
  EXPECT_FALSE(bte::bindings::ResultReplay::open(
                   corrupt / "Results", corrupt / "Data", resultId,
                   bte::bindings::ResultReplayTimeframe::hourly)
                   .ok());
}

} // namespace

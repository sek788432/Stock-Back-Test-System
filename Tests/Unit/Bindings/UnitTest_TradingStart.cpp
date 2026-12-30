#include "Bte/Bindings/TradingStart.h"
#include "Bte/Core/Digest.h"
#include "Bte/Core/Time.h"
#include "Bte/Data/ReleaseSnapshot.h"

#include "ResultStoreTestHooks.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <set>
#include <string>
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
        barAt(first, hours{1}), barAt(first, hours{2}),
        barAt(first, hours{3}), barAt(second, hours{1}),
        barAt(third, hours{1}), barAt(third, hours{2})};
  }();
  return bars;
}

class TemporaryDirectory final {
public:
  TemporaryDirectory() {
    static std::uint64_t nextId = 0;
    path_ = std::filesystem::temp_directory_path() /
            ("bte-manual-trading-recorded-" + std::to_string(++nextId));
    std::filesystem::remove_all(path_);
    std::filesystem::create_directories(path_);
  }
  ~TemporaryDirectory() { std::filesystem::remove_all(path_); }
  [[nodiscard]] const std::filesystem::path &path() const { return path_; }

private:
  std::filesystem::path path_;
};

TEST(TradingStartTest, RequestedDateResolvesForwardToFirstEligibleDataDay) {
  const auto requested = sys_days{year{2024} / January / 3};
  const auto resolved = bte::bindings::resolveTradingDate(
      unequalDayBars(), bte::core::Timestamp{requested});

  ASSERT_TRUE(resolved.ok()) << resolved.error().message;
  EXPECT_EQ(resolved.value().barIndex, 3U);
  EXPECT_EQ(resolved.value().utcDayOffset,
            (sys_days{year{2024} / January / 3}.time_since_epoch().count()));
}

TEST(TradingStartTest, RequestedDateRejectsNonUtcMidnight) {
  const auto requested = sys_days{year{2024} / January / 2} + hours{1};
  const auto resolved = bte::bindings::resolveTradingDate(
      unequalDayBars(), bte::core::Timestamp{requested});

  ASSERT_FALSE(resolved.ok());
  EXPECT_EQ(resolved.error().code, bte::core::ErrorCode::invalidArgument);
}

TEST(TradingStartTest, RequestedDateAndRandomDayRejectMissingFutureBar) {
  const auto requested = sys_days{year{2024} / January / 5};
  const auto resolved = bte::bindings::resolveTradingDate(
      unequalDayBars(), bte::core::Timestamp{requested});
  const auto empty = bte::bindings::chooseRandomTradingDay({}, 7U);
  const auto emptyDate =
      bte::bindings::resolveTradingDate({}, bte::core::Timestamp{requested});
  const std::vector<bte::core::Bar> oneBar{unequalDayBars().front()};
  const auto single = bte::bindings::chooseRandomTradingDay(oneBar, 7U);

  EXPECT_FALSE(resolved.ok());
  EXPECT_FALSE(empty.ok());
  ASSERT_FALSE(emptyDate.ok());
  EXPECT_EQ(emptyDate.error().code, bte::core::ErrorCode::dataUnavailable);
  EXPECT_FALSE(single.ok());
  EXPECT_EQ(empty.error().code, bte::core::ErrorCode::dataUnavailable);
}

TEST(TradingStartTest, SnapshotLoaderRejectsEmptySymbolBeforeOpeningData) {
  const auto loaded = bte::bindings::loadTradingData({});

  ASSERT_FALSE(loaded.ok());
  EXPECT_EQ(loaded.error().code, bte::core::ErrorCode::invalidArgument);
}

TEST(TradingStartTest, InMemorySessionCannotPublishOrDiscard) {
  using bte::bindings::TradingSession;
  const auto invalid = TradingSession::start({}, 0U, 1);
  ASSERT_FALSE(invalid.ok());
  EXPECT_EQ(invalid.error().code, bte::core::ErrorCode::invalidArgument);
  auto session = TradingSession::start(unequalDayBars(), 0U, 100'000'000);
  ASSERT_TRUE(session.ok());
  EXPECT_TRUE(session.value()->resultId().empty());
  EXPECT_FALSE(session.value()->save().ok());
  EXPECT_FALSE(session.value()->discard().ok());
  ASSERT_TRUE(session.value()->buy(1).ok());
  ASSERT_TRUE(session.value()->cancelWorkingOrder().ok());
  ASSERT_TRUE(session.value()->buyByCashPercent(5'000).ok());
  ASSERT_TRUE(session.value()->advance().ok());
  ASSERT_TRUE(session.value()->setProtection(9'000'000'000, std::nullopt).ok());
  ASSERT_TRUE(session.value()->closePosition().ok());
  ASSERT_TRUE(session.value()->advance().ok());
  EXPECT_EQ(session.value()->snapshot().positionShares, 0);
  ASSERT_TRUE(session.value()->sellShort(1).ok());
  ASSERT_TRUE(session.value()->cancelWorkingOrder().ok());
  ASSERT_TRUE(session.value()->sellShortByCashPercent(5'000).ok());
  ASSERT_TRUE(session.value()->advance().ok());
  EXPECT_LT(session.value()->snapshot().positionShares, 0);
  ASSERT_TRUE(session.value()->closePosition().ok());
  ASSERT_TRUE(session.value()->advance().ok());
  EXPECT_EQ(session.value()->snapshot().positionShares, 0);
  ASSERT_TRUE(session.value()->end().ok());
  EXPECT_TRUE(session.value()->snapshot().isEnded);
}

TEST(TradingStartTest, ExtremeLongAndShortReturnsSaturateWithoutOverflow) {
  const auto day = sys_days{year{2024} / January / 2};
  auto first = barAt(day);
  first.open = first.high = first.low = first.close = 0.000001;
  auto second = first;
  second.ts += hours{1};
  auto third = first;
  third.ts += hours{2};
  third.open = third.high = third.low = third.close = 30'000.0;
  for (const bool isShort : {false, true}) {
    auto session =
        bte::bindings::TradingSession::start({first, second, third}, 0U, 2);
    ASSERT_TRUE(session.ok());
    ASSERT_TRUE(
        (isShort ? session.value()->sellShort(1) : session.value()->buy(1))
            .ok());
    ASSERT_TRUE(session.value()->advance().ok());
    const auto marked = session.value()->advance();
    ASSERT_TRUE(marked.ok());
    EXPECT_EQ(marked.value().returnPartsPerBillion,
              isShort ? std::numeric_limits<std::int64_t>::min()
                      : std::numeric_limits<std::int64_t>::max());
  }
}

TEST(TradingStartTest, SessionLibraryReportsAStoreThatCannotBeOpened) {
  TemporaryDirectory temporary;
  const auto blockedStore = temporary.path() / "Blocked";
  {
    std::ofstream blocked{blockedStore};
    blocked << "Keep this file";
    ASSERT_TRUE(blocked.good());
  }
  const auto data = temporary.path() / "Data";
  const std::string id(32, 'a');
  const auto listed = bte::bindings::listTradingSessions(blockedStore, data);
  const auto opened = bte::bindings::openTradingSession(blockedStore, data, id);
  const auto saved = bte::bindings::publishTradingDraft(blockedStore, data, id);
  const auto removed =
      bte::bindings::discardTradingDraft(blockedStore, data, id);
  ASSERT_FALSE(listed.ok());
  ASSERT_FALSE(opened.ok());
  ASSERT_FALSE(saved.ok());
  ASSERT_FALSE(removed.ok());
  EXPECT_EQ(opened.error().code, listed.error().code);
  EXPECT_EQ(saved.error().code, listed.error().code);
  EXPECT_EQ(removed.error().code, listed.error().code);
  std::ifstream original{blockedStore};
  std::string content;
  std::getline(original, content);
  EXPECT_EQ(content, "Keep this file");
}

TEST(TradingStartTest, RandomDayIsDeterministicAndSamplesDistinctDays) {
  const auto &bars = unequalDayBars();
  const auto first = bte::bindings::chooseRandomTradingDay(bars, 13U);
  const auto repeated = bte::bindings::chooseRandomTradingDay(bars, 13U);

  ASSERT_TRUE(first.ok());
  ASSERT_TRUE(repeated.ok());
  EXPECT_EQ(first.value(), repeated.value());
  EXPECT_TRUE(first.value().barIndex == 0U || first.value().barIndex == 3U ||
              first.value().barIndex == 4U);

  std::set<std::size_t> sampledDayIndexes;
  for (std::uint64_t seed = 0U; seed < 100U; ++seed) {
    const auto selected = bte::bindings::chooseRandomTradingDay(bars, seed);
    ASSERT_TRUE(selected.ok());
    EXPECT_TRUE(selected.value().barIndex == 0U ||
                selected.value().barIndex == 3U ||
                selected.value().barIndex == 4U);
    sampledDayIndexes.insert(selected.value().barIndex);
  }
  EXPECT_EQ(sampledDayIndexes, (std::set<std::size_t>{0U, 3U, 4U}));
}

TEST(TradingStartTest, JournalsAnEngineStopAtAHalfNanodollarBoundary) {
  TemporaryDirectory temporary;
  const auto root = temporary.path();
  ASSERT_TRUE(std::filesystem::create_directory(root / "Source"));
  {
    std::ofstream source{root / "Source" / "SYN.csv"};
    source << "symbol,ts,open,high,low,close,volume,schemaName\n"
              "SYN,2024-01-01 "
              "00:00:00+00:00,4500001,4500002,4500000,4500001,1,ohlcv-1h\n"
              "SYN,2024-01-01 "
              "01:00:00+00:00,4500001,4500002,4500000,4500001,1,ohlcv-1h\n"
              "SYN,2024-01-01 "
              "02:00:00+00:00,4500000.000000005,4500002,4500000.000000005,"
              "4500001,1,ohlcv-1h\n";
    ASSERT_TRUE(source.good());
  }
  const auto built = bte::data::buildReleaseSnapshot({
      .sourceDirectory = root / "Source",
      .storeDirectory = root / "Data",
      .symbols = {"SYN"},
      .rowsPerSegment = 2,
      .calendarHash = std::string(64, 'a'),
      .splitManifestHash = std::string(64, 'b'),
  });
  ASSERT_TRUE(built.ok()) << built.error().message;
  const auto data =
      bte::bindings::loadTradingData({.dataStore = root / "Data",
                                      .snapshotId = built.value().snapshotId,
                                      .symbol = "SYN"});
  ASSERT_TRUE(data.ok()) << data.error().message;
  auto session = bte::bindings::TradingSession::startRecorded(
      data.value().bars, 0U, 10'000'000'000'000, root / "Results",
      root / "Data", data.value().identity, "SYN",
      bte::results::TradingStartMode::selectedDate);
  ASSERT_TRUE(session.ok()) << session.error().message;
  ASSERT_TRUE(session.value()->buy(1).ok());
  ASSERT_TRUE(session.value()->advance().ok());
  ASSERT_TRUE(
      session.value()->setProtection(4'500'000'000'000'004, std::nullopt).ok());
  const auto exit = session.value()->advance();
  ASSERT_TRUE(exit.ok()) << exit.error().message;
  EXPECT_EQ(exit.value().positionShares, 0);
  EXPECT_TRUE(exit.value().protectionFilled);
  const auto draft = bte::bindings::openTradingSession(
      root / "Results", root / "Data", session.value()->resultId());
  ASSERT_TRUE(draft.ok()) << draft.error().message;
  const auto &records = draft.value().opened.result.tradingRecords;
  const auto stop = std::ranges::find_if(records, [](const auto &record) {
    const auto *fill =
        std::get_if<bte::results::TradingFillRecord>(&record.payload);
    return fill != nullptr && fill->side == bte::results::OrderSide::sell;
  });
  ASSERT_NE(stop, records.end());
  EXPECT_EQ(std::get<bte::results::TradingFillRecord>(stop->payload).reason,
            bte::results::TradingFillReason::stopOpenGap);
}

TEST(TradingStartTest,
     RecordedSessionPersistsActionsOrdersFillsPortfolioAndTerminalState) {
  TemporaryDirectory temporary;
  const auto root = temporary.path();
  std::filesystem::create_directories(root / "Source");
  std::ofstream source{root / "Source" / "SYN.csv"};
  source << "symbol,ts,open,high,low,close,volume,schemaName\n"
            "SYN,2024-01-01 00:00:00+00:00,10,11,9,10,1000,ohlcv-1h\n"
            "SYN,2024-01-01 01:00:00+00:00,10,11,9,10,1000,ohlcv-1h\n"
            "SYN,2024-01-01 02:00:00+00:00,10,13,9,10,1000,ohlcv-1h\n";
  source.close();
  const auto built = bte::data::buildReleaseSnapshot({
      .sourceDirectory = root / "Source",
      .storeDirectory = root / "Data",
      .symbols = {"SYN"},
      .rowsPerSegment = 2,
      .calendarHash = std::string(64, 'a'),
      .splitManifestHash = std::string(64, 'b'),
  });
  ASSERT_TRUE(built.ok()) << built.error().message;
  auto reader = bte::data::ReleaseSnapshotReader::open(
      root / "Data", built.value().snapshotId);
  ASSERT_TRUE(reader.ok()) << reader.error().message;
  const auto startTime =
      bte::core::time::parseIso8601("2024-01-01 00:00:00+00:00");
  ASSERT_TRUE(startTime.ok());
  auto selection =
      reader.value()->select({.symbols = {"SYN"},
                              .range = {.start = startTime.value(),
                                        .end = startTime.value() + hours{3}},
                              .timeframe = "ohlcv-1h"});
  ASSERT_TRUE(selection.ok()) << selection.error().message;
  std::vector<bte::core::Bar> bars;
  for (const auto &bar : selection.value().bars) {
    bars.push_back(
        {.ts = bar.timestamp,
         .open = static_cast<double>(bar.openNanodollars) / 1'000'000'000.0,
         .high = static_cast<double>(bar.highNanodollars) / 1'000'000'000.0,
         .low = static_cast<double>(bar.lowNanodollars) / 1'000'000'000.0,
         .close = static_cast<double>(bar.closeNanodollars) / 1'000'000'000.0,
         .volume = static_cast<double>(bar.volumeMicroshares) / 1'000'000.0});
  }
  using bte::bindings::TradingSession;
  using bte::core::ErrorCode;
  constexpr auto startMode = bte::results::TradingStartMode::selectedDate;
  const auto invalidSymbol = TradingSession::startRecorded(
      bars, 0U, 100'000'000, root / "Results", root / "Data",
      selection.value().identity, "", startMode);
  ASSERT_FALSE(invalidSymbol.ok());
  EXPECT_EQ(invalidSymbol.error().code, ErrorCode::invalidArgument);
  EXPECT_FALSE(std::filesystem::exists(root / "Results"));
  EXPECT_FALSE(TradingSession::startRecorded(
                   bars, 0U, 0, root / "Results", root / "Data",
                   selection.value().identity, "SYN", startMode)
                   .ok());
  EXPECT_FALSE(TradingSession::startRecorded(
                   bars, 0U, 100'000'000, root / "Source" / "SYN.csv",
                   root / "Data", selection.value().identity, "SYN", startMode)
                   .ok());
  const auto missingSymbol =
      bte::bindings::loadTradingData({.dataStore = root / "Data",
                                      .snapshotId = built.value().snapshotId,
                                      .symbol = "MISSING"});
  EXPECT_FALSE(missingSymbol.ok());
  const auto missingSnapshot =
      bte::bindings::loadTradingData({.dataStore = root / "Data",
                                      .snapshotId = std::string(64, 'f'),
                                      .symbol = "SYN"});
  EXPECT_FALSE(missingSnapshot.ok());
  ASSERT_FALSE(selection.value().identity.spans.empty());
  const auto segment =
      root / "Data" / "Segments" /
      (selection.value().identity.spans.front().segmentId + ".btedata");
  const auto hiddenSegment = segment.string() + ".hidden";
  std::filesystem::rename(segment, hiddenSegment);
  const auto missingSegment =
      bte::bindings::loadTradingData({.dataStore = root / "Data",
                                      .snapshotId = built.value().snapshotId,
                                      .symbol = "SYN"});
  std::filesystem::rename(hiddenSegment, segment);
  EXPECT_FALSE(missingSegment.ok());
  {
    const auto otherStore =
        bte::results::ResultStore::open(root / "OtherResults", root / "Data");
    ASSERT_TRUE(otherStore.ok());
    const bte::results::RunDescriptor descriptor{
        .universe = {"SYN"},
        .range = {.start = startTime.value(),
                  .end = startTime.value() + hours{3}},
        .initialCapitalMicrodollars = 100'000'000,
        .strategyId = "starter",
        .strategyHash = std::string(64, 'c'),
        .dataSelection = selection.value().identity,
        .provenance = {}};
    auto writer = otherStore.value()->begin(descriptor);
    ASSERT_TRUE(writer.ok()) << writer.error().message;
    const bte::results::CanonicalRecord checkpoint{
        .sequence = 0,
        .timestamp = startTime.value(),
        .symbol = "SYN",
        .family = bte::results::RecordFamily::portfolio,
        .cashMicrodollars = 100'000'000,
        .marketValueMicrodollars = 0,
        .equityMicrodollars = 100'000'000,
        .pnlMicrodollars = 0,
        .positionShares = 0};
    ASSERT_TRUE(writer.value()->append({checkpoint}).ok());
    const auto saved = writer.value()->finalizeAndPromote(
        bte::results::RunStatus::completed,
        {.finalEquityMicrodollars = 100'000'000, .pnlMicrodollars = 0}, "");
    ASSERT_TRUE(saved.ok()) << saved.error().message;
    const auto review = bte::bindings::openTradingSession(
        root / "OtherResults", root / "Data", saved.value().resultId);
    ASSERT_FALSE(review.ok());
    EXPECT_EQ(review.error().code, ErrorCode::schemaMismatch);
  }
  auto session = bte::bindings::TradingSession::startRecorded(
      bars, 0U, 100'000'000, root / "Results", root / "Data",
      selection.value().identity, "SYN",
      bte::results::TradingStartMode::selectedDate);
  ASSERT_TRUE(session.ok()) << session.error().message;
  ASSERT_TRUE(session.value()->buyByCashPercent(5'000).ok());
  ASSERT_TRUE(session.value()->cancelWorkingOrder().ok());
  ASSERT_TRUE(session.value()->buy(2).ok());
  ASSERT_TRUE(session.value()->advance().ok());
  ASSERT_EQ(session.value()->snapshot().positionShares, 2);
  ASSERT_TRUE(
      session.value()->setProtection(7'000'000'000LL, 13'000'000'000LL).ok());
  ASSERT_TRUE(
      session.value()->setProtection(8'000'000'000LL, 12'000'000'000LL).ok());
  ASSERT_TRUE(session.value()->setProtection(std::nullopt, std::nullopt).ok());
  EXPECT_FALSE(session.value()->snapshot().stopLossNanodollars.has_value());
  EXPECT_FALSE(session.value()->snapshot().takeProfitNanodollars.has_value());
  ASSERT_TRUE(
      session.value()->setProtection(8'000'000'000LL, 12'000'000'000LL).ok());
  ASSERT_TRUE(session.value()->closePosition().ok());
  const auto exhausted = session.value()->advance();
  ASSERT_TRUE(exhausted.ok()) << exhausted.error().message;
  ASSERT_FALSE(exhausted.value().hasNextBar);
  EXPECT_TRUE(exhausted.value().protectionFilled);
  EXPECT_EQ(exhausted.value().positionShares, 0);
  EXPECT_EQ(exhausted.value().totalPnlMicrodollars, 3'998'000);
  EXPECT_EQ(exhausted.value().returnPartsPerBillion, 39'980'000);
  const auto draftId = session.value()->resultId();
  const auto draftReview = bte::bindings::openTradingSession(
      root / "Results", root / "Data", draftId);
  ASSERT_TRUE(draftReview.ok()) << draftReview.error().message;
  EXPECT_TRUE(draftReview.value().isDraft);
  const auto saved = bte::bindings::publishTradingDraft(root / "Results",
                                                        root / "Data", draftId);
  ASSERT_TRUE(saved.ok()) << saved.error().message;
  auto store = bte::results::ResultStore::open(root / "Results", root / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  const auto opened = store.value()->openResult(saved.value().resultId);
  ASSERT_TRUE(opened.ok()) << opened.error().message;
  EXPECT_EQ(opened.value().schemaVersion, 4);
  EXPECT_EQ(opened.value().tradingRecords.front().sequence, 0U);
  EXPECT_TRUE(std::holds_alternative<bte::results::TradingPortfolioRecord>(
      opened.value().tradingRecords.front().payload));
  EXPECT_TRUE(std::ranges::any_of(
      opened.value().tradingRecords, [](const auto &record) {
        return std::holds_alternative<bte::results::TradingActionRecord>(
            record.payload);
      }));
  EXPECT_TRUE(std::ranges::any_of(
      opened.value().tradingRecords, [](const auto &record) {
        return std::holds_alternative<bte::results::TradingFillRecord>(
            record.payload);
      }));
  EXPECT_TRUE(std::ranges::any_of(
      opened.value().tradingRecords, [](const auto &record) {
        const auto *action =
            std::get_if<bte::results::TradingActionRecord>(&record.payload);
        return action != nullptr &&
               action->kind == bte::results::TradingActionKind::setProtection;
      }));
  EXPECT_TRUE(std::ranges::any_of(
      opened.value().tradingRecords, [](const auto &record) {
        const auto *order =
            std::get_if<bte::results::TradingOrderRecord>(&record.payload);
        return order != nullptr &&
               order->role == bte::results::TradingOrderRole::takeProfit &&
               order->status == bte::results::TradingOrderStatus::filled;
      }));
  EXPECT_TRUE(std::ranges::any_of(
      opened.value().tradingRecords, [](const auto &record) {
        const auto *fill =
            std::get_if<bte::results::TradingFillRecord>(&record.payload);
        return fill != nullptr && fill->side == bte::results::OrderSide::sell &&
               fill->reason == bte::results::TradingFillReason::targetTouch;
      }));
  using OrderRecord = bte::results::TradingOrderRecord;
  using OrderStatus = bte::results::TradingOrderStatus;
  EXPECT_EQ(std::ranges::count_if(
                opened.value().tradingRecords,
                [](const auto &record) {
                  const auto *order = std::get_if<OrderRecord>(&record.payload);
                  return order != nullptr &&
                         order->replacesOrderId.has_value() &&
                         order->status == OrderStatus::working;
                }),
            2);
  EXPECT_EQ(std::ranges::count_if(
                opened.value().tradingRecords,
                [](const auto &record) {
                  const auto *order = std::get_if<OrderRecord>(&record.payload);
                  return order != nullptr &&
                         order->status == OrderStatus::canceled &&
                         order->reason == "ProtectionReplacedOrRemoved";
                }),
            4);
  EXPECT_TRUE(std::ranges::any_of(
      opened.value().tradingRecords, [](const auto &record) {
        const auto *order =
            std::get_if<bte::results::TradingOrderRecord>(&record.payload);
        return order != nullptr &&
               order->role ==
                   bte::results::TradingOrderRole::discretionaryExit &&
               order->status == bte::results::TradingOrderStatus::canceled &&
               order->reason == "ProtectiveExitTookPriority";
      }));
  EXPECT_TRUE(std::holds_alternative<bte::results::TradingTerminalRecord>(
      opened.value().tradingRecords.back().payload));
  EXPECT_EQ(opened.value().status, bte::results::RunStatus::completed);
  const auto listed =
      bte::bindings::listTradingSessions(root / "Results", root / "Data");
  ASSERT_TRUE(listed.ok()) << listed.error().message;
  ASSERT_EQ(listed.value().size(), 1U);
  EXPECT_EQ(listed.value().front().summary.resultId, saved.value().resultId);
  EXPECT_FALSE(listed.value().front().isDraft);
  const auto review = bte::bindings::openTradingSession(
      root / "Results", root / "Data", saved.value().resultId);
  ASSERT_TRUE(review.ok()) << review.error().message;
  EXPECT_FALSE(review.value().isDraft);
  EXPECT_EQ(review.value().opened.selection.bars.size(), 3U);

  const auto closedSession = TradingSession::startRecorded(
      bars, 0U, 100'000'000, root / "Results", root / "Data",
      selection.value().identity, "SYN", startMode);
  ASSERT_TRUE(closedSession.ok());
  auto &closedTrading = *closedSession.value();
  ASSERT_TRUE(closedTrading.buy(1).ok());
  ASSERT_TRUE(closedTrading.advance().ok());
  ASSERT_TRUE(closedTrading.setProtection(7'000'000'000, 20'000'000'000).ok());
  ASSERT_TRUE(closedTrading.closePosition().ok());
  const auto closedPosition = closedTrading.advance();
  ASSERT_TRUE(closedPosition.ok());
  EXPECT_EQ(closedPosition.value().positionShares, 0);
  EXPECT_FALSE(closedPosition.value().stopLossNanodollars.has_value());
  EXPECT_FALSE(closedPosition.value().takeProfitNanodollars.has_value());
  const auto closedReview = bte::bindings::openTradingSession(
      root / "Results", root / "Data", closedTrading.resultId());
  ASSERT_TRUE(closedReview.ok()) << closedReview.error().message;
  EXPECT_EQ(std::ranges::count_if(
                closedReview.value().opened.result.tradingRecords,
                [](const auto &record) {
                  const auto *order = std::get_if<OrderRecord>(&record.payload);
                  return order != nullptr &&
                         order->status == OrderStatus::canceled &&
                         order->reason == "PositionClosed";
                }),
            2);

  const auto shortSession = TradingSession::startRecorded(
      bars, 0U, 100'000'000, root / "Results", root / "Data",
      selection.value().identity, "SYN", startMode);
  ASSERT_TRUE(shortSession.ok());
  auto &shortTrading = *shortSession.value();
  ASSERT_TRUE(shortTrading.sellShort(1).ok());
  const auto shortEntry = shortTrading.advance();
  ASSERT_TRUE(shortEntry.ok());
  ASSERT_EQ(shortEntry.value().positionShares, -1);
  ASSERT_TRUE(shortTrading.setProtection(20'000'000'000, 7'000'000'000).ok());
  ASSERT_TRUE(shortTrading.closePosition().ok());
  const auto shortExit = shortTrading.advance();
  ASSERT_TRUE(shortExit.ok());
  EXPECT_EQ(shortExit.value().positionShares, 0);
  const auto shortReview = bte::bindings::openTradingSession(
      root / "Results", root / "Data", shortTrading.resultId());
  ASSERT_TRUE(shortReview.ok()) << shortReview.error().message;
  ASSERT_TRUE(shortReview.value().opened.result.trading.has_value());
  EXPECT_EQ(shortReview.value().opened.result.trading->modeVersion, 2U);
  const auto &shortRecords = shortReview.value().opened.result.tradingRecords;
  EXPECT_TRUE(std::ranges::any_of(shortRecords, [](const auto &record) {
    const auto *action =
        std::get_if<bte::results::TradingActionRecord>(&record.payload);
    return action != nullptr &&
           action->kind == bte::results::TradingActionKind::sellShortShares &&
           action->side == bte::results::OrderSide::sell;
  }));
  EXPECT_EQ(std::ranges::count_if(
                shortRecords,
                [](const auto &record) {
                  const auto *order = std::get_if<OrderRecord>(&record.payload);
                  return order != nullptr &&
                         order->status == OrderStatus::canceled &&
                         order->side == bte::results::OrderSide::buy &&
                         order->reason == "PositionClosed";
                }),
            2);

  const auto protectiveShort = TradingSession::startRecorded(
      bars, 0U, 100'000'000, root / "Results", root / "Data",
      selection.value().identity, "SYN", startMode);
  ASSERT_TRUE(protectiveShort.ok());
  auto &protectedTrading = *protectiveShort.value();
  ASSERT_TRUE(protectedTrading.sellShortByCashPercent(2'000).ok());
  ASSERT_TRUE(protectedTrading.advance().ok());
  ASSERT_TRUE(
      protectedTrading.setProtection(12'000'000'000, 7'000'000'000).ok());
  const auto protectiveExit = protectedTrading.advance();
  ASSERT_TRUE(protectiveExit.ok());
  EXPECT_TRUE(protectiveExit.value().protectionFilled);
  EXPECT_EQ(protectiveExit.value().positionShares, 0);
  const auto protectiveReview = bte::bindings::openTradingSession(
      root / "Results", root / "Data", protectedTrading.resultId());
  ASSERT_TRUE(protectiveReview.ok()) << protectiveReview.error().message;
  const auto &protectiveRecords =
      protectiveReview.value().opened.result.tradingRecords;
  EXPECT_TRUE(std::ranges::any_of(protectiveRecords, [](const auto &record) {
    const auto *fill =
        std::get_if<bte::results::TradingFillRecord>(&record.payload);
    return fill != nullptr && fill->side == bte::results::OrderSide::buy &&
           fill->reason == bte::results::TradingFillReason::stopTouch;
  }));
  EXPECT_TRUE(std::ranges::any_of(protectiveRecords, [](const auto &record) {
    const auto *order = std::get_if<OrderRecord>(&record.payload);
    return order != nullptr && order->side == bte::results::OrderSide::buy &&
           order->role == bte::results::TradingOrderRole::takeProfit &&
           order->status == OrderStatus::canceled &&
           order->reason == "OcoSiblingFilled";
  }));

  const auto unfinished = TradingSession::startRecorded(
      bars, 0U, 100'000'000, root / "Results", root / "Data",
      selection.value().identity, "SYN", startMode);
  ASSERT_TRUE(unfinished.ok()) << unfinished.error().message;
  auto &ending = *unfinished.value();
  ASSERT_TRUE(ending.buy(2).ok());
  ASSERT_TRUE(ending.advance().ok());
  ASSERT_TRUE(ending.setProtection(8'000'000'000, 12'000'000'000).ok());
  ASSERT_TRUE(ending.closePosition().ok());
  const auto equityBeforeEnd = ending.snapshot().equityMicrodollars;
  const auto ended = ending.end();
  ASSERT_TRUE(ended.ok()) << ended.error().message;
  EXPECT_EQ(ended.value().positionShares, 2);
  EXPECT_EQ(ended.value().equityMicrodollars, equityBeforeEnd);
  EXPECT_FALSE(ended.value().hasWorkingOrder);
  EXPECT_FALSE(ended.value().stopLossNanodollars.has_value());
  EXPECT_FALSE(ended.value().takeProfitNanodollars.has_value());
  const auto endedDraft = bte::bindings::openTradingSession(
      root / "Results", root / "Data", ending.resultId());
  ASSERT_TRUE(endedDraft.ok()) << endedDraft.error().message;
  EXPECT_TRUE(endedDraft.value().isDraft);
  std::set<bte::results::TradingOrderRole> canceledRoles;
  for (const auto &record : endedDraft.value().opened.result.tradingRecords) {
    const auto *order = std::get_if<OrderRecord>(&record.payload);
    if (order != nullptr && order->status == OrderStatus::canceled &&
        order->reason == "EndOfRun") {
      canceledRoles.insert(order->role);
    }
  }
  using OrderRole = bte::results::TradingOrderRole;
  EXPECT_EQ(canceledRoles,
            (std::set{OrderRole::discretionaryExit, OrderRole::stopLoss,
                      OrderRole::takeProfit}));

  using bte::results::testing::FailurePoint;
  const auto faultStore = root / "Faults";
  for (const bool exhaust : {false, true}) {
    const auto started = TradingSession::startRecorded(
        bars, 0U, 100'000'000, faultStore, root / "Data",
        selection.value().identity, "SYN", startMode);
    ASSERT_TRUE(started.ok()) << started.error().message;
    auto &trading = *started.value();
    if (exhaust) {
      ASSERT_TRUE(trading.advance().ok());
    }
    bte::results::testing::failNext(FailurePoint::hashFinalization);
    const auto failed = exhaust ? trading.advance() : trading.end();
    bte::results::testing::clearFailure();
    ASSERT_FALSE(failed.ok());
    EXPECT_TRUE(trading.snapshot().isEnded);
    EXPECT_EQ(trading.snapshot().terminalReason,
              exhaust ? "DataExhausted" : "UserEnded");
    EXPECT_FALSE(trading.advance().ok());
    EXPECT_FALSE(trading.end().ok());
    bte::results::testing::failNext(FailurePoint::hashFinalization);
    const auto saveFailed = trading.save();
    bte::results::testing::clearFailure();
    EXPECT_FALSE(saveFailed.ok());
    const auto retried = trading.save();
    ASSERT_TRUE(retried.ok()) << retried.error().message;
    EXPECT_EQ(retried.value().resultId, trading.resultId());
  }
  bte::results::testing::failNext(FailurePoint::recordTransaction);
  const auto failedStart = TradingSession::startRecorded(
      bars, 0U, 100'000'000, faultStore, root / "Data",
      selection.value().identity, "SYN", startMode);
  bte::results::testing::clearFailure();
  ASSERT_FALSE(failedStart.ok());

  std::string interruptedId;
  {
    auto interrupted = TradingSession::startRecorded(
        bars, 0U, 100'000'000, faultStore, root / "Data",
        selection.value().identity, "SYN", startMode);
    ASSERT_TRUE(interrupted.ok()) << interrupted.error().message;
    auto &trading = *interrupted.value();
    interruptedId = trading.resultId();
    EXPECT_FALSE(trading.save().ok());
    EXPECT_FALSE(trading.discard().ok());
    bte::results::testing::failNext(FailurePoint::recordTransaction);
    const auto failed = trading.buy(1);
    bte::results::testing::clearFailure();
    ASSERT_FALSE(failed.ok());
    ASSERT_TRUE(trading.persistenceFailed());
    const auto expectPaused = [](const auto &operation) {
      ASSERT_FALSE(operation.ok());
      EXPECT_EQ(operation.error().code, ErrorCode::internal);
      EXPECT_NE(operation.error().message.find("execution is paused"),
                std::string::npos);
    };
    expectPaused(trading.buy(1));
    expectPaused(trading.buyByCashPercent(5'000));
    expectPaused(trading.closePosition());
    expectPaused(trading.sellShort(1));
    expectPaused(trading.sellShortByCashPercent(5'000));
    expectPaused(trading.cancelWorkingOrder());
    expectPaused(trading.setProtection(8'000'000'000, std::nullopt));
    expectPaused(trading.advance());
    expectPaused(trading.end());
    bte::results::testing::failNext(FailurePoint::recordTransaction);
    const auto saveRetry = trading.save();
    const auto consumed = !bte::results::testing::failurePending();
    bte::results::testing::clearFailure();
    ASSERT_TRUE(consumed);
    EXPECT_FALSE(saveRetry.ok());
    EXPECT_TRUE(trading.persistenceFailed());
    EXPECT_FALSE(trading.snapshot().hasWorkingOrder);
  }
  const auto recovered = bte::bindings::openTradingSession(
      faultStore, root / "Data", interruptedId);
  ASSERT_TRUE(recovered.ok()) << recovered.error().message;
  EXPECT_TRUE(recovered.value().isDraft);
  const auto &committed = recovered.value().opened.result;
  EXPECT_EQ(committed.status, bte::results::RunStatus::interrupted);
  ASSERT_EQ(committed.tradingRecords.size(), 2U);
  EXPECT_TRUE(std::holds_alternative<bte::results::TradingPortfolioRecord>(
      committed.tradingRecords.front().payload));
  EXPECT_TRUE(std::holds_alternative<bte::results::TradingTerminalRecord>(
      committed.tradingRecords.back().payload));
}

TEST(TradingStartTest,
     RejectsYahooRegularSessionSnapshotInLoadAndStartRecorded) {
  TemporaryDirectory temporary;
  const auto root = temporary.path();
  const auto sourceDirectory = root / "YahooSource";
  const auto dataStore = root / "YahooData";
  const auto resultStore = root / "YahooResults";
  std::filesystem::create_directories(sourceDirectory);
  std::ofstream source{sourceDirectory / "SYN.csv"};
  source << "symbol,ts,open,high,low,close,volume,source,schemaName,session,"
            "adjustmentBasis,ingestedAt\n"
            "SYN,2024-01-02 14:30:00+00:00,100,102,99,101,1200,yahoo,ohlcv-1h,"
            "regular,unknown,2024-01-02 16:00:00+00:00\n"
            "SYN,2024-01-02 15:30:00+00:00,101,103,100,102,2300,yahoo,ohlcv-1h,"
            "regular,unknown,2024-01-02 16:00:00+00:00\n";
  source.close();

  const auto built = bte::data::buildReleaseSnapshot({
      .sourceDirectory = sourceDirectory,
      .storeDirectory = dataStore,
      .symbols = {"SYN"},
      .rowsPerSegment = 2,
      .calendarHash = std::string(64, 'a'),
      .splitManifestHash = std::string(64, 'b'),
      .profile = bte::data::SnapshotProfile::yahooRegularSession,
  });
  ASSERT_TRUE(built.ok()) << built.error().message;

  const auto loaded =
      bte::bindings::loadTradingData({.dataStore = dataStore,
                                      .snapshotId = built.value().snapshotId,
                                      .symbol = "SYN"});
  ASSERT_FALSE(loaded.ok());
  EXPECT_EQ(loaded.error().code, bte::core::ErrorCode::invalidArgument);
  EXPECT_NE(loaded.error().message.find("yahooRegularSession"),
            std::string::npos);

  auto reader = bte::data::ReleaseSnapshotReader::open(
      dataStore, built.value().snapshotId);
  ASSERT_TRUE(reader.ok()) << reader.error().message;
  const auto startTime =
      bte::core::time::parseIso8601("2024-01-02 14:30:00+00:00");
  ASSERT_TRUE(startTime.ok());
  const auto selection =
      reader.value()->select({.symbols = {"SYN"},
                              .range = {.start = startTime.value(),
                                        .end = startTime.value() + hours{2}},
                              .timeframe = "ohlcv-1h"});
  ASSERT_TRUE(selection.ok()) << selection.error().message;

  std::vector<bte::core::Bar> bars;
  for (const auto &bar : selection.value().bars) {
    bars.push_back(
        {.ts = bar.timestamp,
         .open = static_cast<double>(bar.openNanodollars) / 1'000'000'000.0,
         .high = static_cast<double>(bar.highNanodollars) / 1'000'000'000.0,
         .low = static_cast<double>(bar.lowNanodollars) / 1'000'000'000.0,
         .close = static_cast<double>(bar.closeNanodollars) / 1'000'000'000.0,
         .volume = static_cast<double>(bar.volumeMicroshares) / 1'000'000.0});
  }

  for (const auto *const name : {"Staging", "Drafts", "Results"}) {
    std::filesystem::create_directories(resultStore / name);
  }
  const auto rejected = bte::bindings::TradingSession::startRecorded(
      bars, 0U, 100'000'000, resultStore, dataStore, selection.value().identity,
      "SYN", bte::results::TradingStartMode::selectedDate);
  ASSERT_FALSE(rejected.ok());
  EXPECT_EQ(rejected.error().code, bte::core::ErrorCode::invalidArgument);
  EXPECT_NE(rejected.error().message.find("yahooRegularSession"),
            std::string::npos);
  for (const auto *const name : {"Staging", "Drafts", "Results"}) {
    EXPECT_TRUE(std::filesystem::is_empty(resultStore / name));
  }
}

} // namespace

TEST(TradingStartTest, MixedSnapshotCanStartRecordedSessionWithWarning) {
  TemporaryDirectory temporary;
  const auto root = temporary.path();
  const auto sourceDirectory = root / "Source";
  const auto dataStore = root / "Data";
  const auto resultStore = root / "Results";
  std::filesystem::create_directories(sourceDirectory);
  std::ofstream source{sourceDirectory / "SYN.csv"};
  source << "symbol,ts,open,high,low,close,volume,source,schemaName,session,"
            "adjustmentBasis\n"
            "SYN,2024-01-02 "
            "14:00:00+00:00,100,102,99,101,1200,databento,ohlcv-1h,all,raw\n"
            "SYN,2024-01-02 "
            "15:00:00+00:00,101,103,100,102,2300,yahoo,ohlcv-1h,all,unknown\n";
  source.close();
  std::ifstream sourceInput{sourceDirectory / "SYN.csv", std::ios::binary};
  const std::string bytes{std::istreambuf_iterator<char>{sourceInput},
                          std::istreambuf_iterator<char>{}};
  std::ofstream manifest{sourceDirectory / "SourceManifest.btesource"};
  manifest << "BTE-SOURCE-MANIFEST-V1\nfile=SYN.csv|ohlcv-1h|"
           << bte::core::sha256(bytes) << "\n";
  manifest.close();
  const auto built = bte::data::buildReleaseSnapshot({
      .sourceDirectory = sourceDirectory,
      .storeDirectory = dataStore,
      .symbols = {"SYN"},
      .rowsPerSegment = 2,
      .calendarHash = std::string(64, 'a'),
      .splitManifestHash = std::string(64, 'b'),
      .profile = bte::data::SnapshotProfile::mixedAlignedHourly,
  });
  ASSERT_TRUE(built.ok()) << built.error().message;
  const auto loaded =
      bte::bindings::loadTradingData({.dataStore = dataStore,
                                      .snapshotId = built.value().snapshotId,
                                      .symbol = "SYN"});
  ASSERT_TRUE(loaded.ok()) << loaded.error().message;
  ASSERT_EQ(loaded.value().bars.size(), 2U);
  EXPECT_FALSE(loaded.value().researchWarning.empty());
  auto session = bte::bindings::TradingSession::startRecorded(
      loaded.value().bars, 0U, 100'000'000, resultStore, dataStore,
      loaded.value().identity, "SYN",
      bte::results::TradingStartMode::selectedDate);
  ASSERT_TRUE(session.ok()) << session.error().message;
}

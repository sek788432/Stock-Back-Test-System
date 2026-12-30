#include "Bte/Bindings/ReplayDataLoader.h"
#include "Bte/Bindings/ReplayPreviewRequests.h"
#include "Bte/Core/Digest.h"
#include "ReplayPreviewRequestsTestHooks.h"
#include "WaitUntil.h"

#include <QDate>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

namespace {

std::filesystem::path writeDeclaredCsv(const std::filesystem::path &root,
                                       const std::string &timeframe,
                                       const std::string &csvBytes) {
  const auto directory = root / "StockData" / "Extracted";
  std::filesystem::create_directories(directory);
  const auto csvPath = directory / "SYN.csv";
  {
    std::ofstream csv{csvPath, std::ios::binary};
    csv << csvBytes;
  }
  {
    std::ofstream manifest{directory / "SourceManifest.btesource",
                           std::ios::binary};
    manifest << "BTE-SOURCE-MANIFEST-V1\nfile=SYN.csv|" << timeframe << '|'
             << bte::core::sha256(csvBytes) << '\n';
  }
  return directory;
}

class ReplayDataLoaderTest final : public QObject {
  Q_OBJECT

private slots:
  void loadReplayBars_loadsHourlyCsvBarsForRequestedRange();
  void loadReplayBars_aggregatesHourlyBarsToDailyBars();
  void loadReplayBars_returnsEmptyBarsForMissingFile();
  void loadBacktestBars_preservesMissingFileError();
  void loadBacktestBars_returnsSuccessfulEmptyRange();
  void loadBacktestBars_validatesDateRangeBoundaries();
  void loadBacktestBars_findsManagedDataFromAnUnrelatedWorkingDirectory();
  void loadBacktestBars_doesNotThrowWhenCurrentDirectoryDisappears();
  void loadBacktestBars_honorsRequestedCancellation();
  void loadBacktestBarsFrom_obeysTheDeclaredSourceTimeframe();
  void loadBacktestBarsFrom_rejectsUnsupportedTimeframes();
  void availableReplaySourcesUsesTheManifestBoundSymbolCatalog();
  void availableReplaySourcesPropagatesCatalogFailures();
  void loadBacktestBars_resolvesVerifiedDottedSymbolThroughPreviewLoader();
  void loadBacktestBars_distinguishesDeclaredDailyAndHourlySources();
  void loadBacktestBars_rejectsUnsupportedAndMismatchedSourceIdentity();
  void loadBacktestSymbolsUsesOnlyDeclaredCatalogSymbols();
  void previewRequestPublishesTypedResultOnOwnerThread();
  void previewRequestSupersedesAndCancelsOlderLoad();
};

class ScopedCsvSource final {
public:
  ScopedCsvSource(const std::string &filename, const std::string &timeframe,
                  const std::string &contents, const std::string &symbols)
      : temporary_{}, originalDirectory_{std::filesystem::current_path()} {
    if (!temporary_.isValid()) {
      throw std::runtime_error{"Unable to create temporary CSV source"};
    }
    const auto dataDirectory =
        std::filesystem::path{temporary_.path().toStdString()} / "StockData";
    csvDirectory_ = dataDirectory / "Extracted";
    std::filesystem::create_directories(csvDirectory_);
    std::ofstream csv{csvDirectory_ / filename, std::ios::binary};
    csv << contents;
    if (!csv) {
      throw std::runtime_error{"Unable to write temporary CSV source"};
    }
    std::ofstream manifest{csvDirectory_ / "SourceManifest.btesource",
                           std::ios::binary};
    manifest << "BTE-SOURCE-MANIFEST-V1\nfile=" << filename << '|' << timeframe
             << '|' << bte::core::sha256(std::string_view{contents}) << '\n';
    std::ofstream symbolList{dataDirectory / "Symbols.txt"};
    symbolList << symbols;
    if (!manifest || !symbolList) {
      throw std::runtime_error{"Unable to write temporary source catalog"};
    }
    std::filesystem::current_path(temporary_.path().toStdString());
  }

  ~ScopedCsvSource() { std::filesystem::current_path(originalDirectory_); }
  ScopedCsvSource(const ScopedCsvSource &) = delete;
  ScopedCsvSource &operator=(const ScopedCsvSource &) = delete;

  [[nodiscard]] const std::filesystem::path &csvDirectory() const noexcept {
    return csvDirectory_;
  }

private:
  QTemporaryDir temporary_;
  std::filesystem::path originalDirectory_;
  std::filesystem::path csvDirectory_;
};

void ReplayDataLoaderTest::
    loadReplayBars_loadsHourlyCsvBarsForRequestedRange() {
  const auto bars = bte::bindings::loadReplayBars(
      QStringLiteral("AAPL"), QStringLiteral("ohlcv-1h"), QDate{2018, 5, 1},
      QDate{2018, 5, 1});

  QVERIFY(!bars.empty());
  QVERIFY(bars.front().open > 0.0);
  QVERIFY(bars.front().high >= bars.front().low);
}

void ReplayDataLoaderTest::loadReplayBars_aggregatesHourlyBarsToDailyBars() {
  const auto bars = bte::bindings::loadReplayBars(
      QStringLiteral("AAPL"), QStringLiteral("ohlcv-1d"), QDate{2018, 5, 1},
      QDate{2018, 5, 2});

  QCOMPARE(bars.size(), 2U);
  QVERIFY(bars.front().volume > 0.0);
  QVERIFY(bars.front().high >= bars.front().low);
}

void ReplayDataLoaderTest::loadReplayBars_returnsEmptyBarsForMissingFile() {
  const auto bars = bte::bindings::loadReplayBars(
      QStringLiteral("NOT_A_TRACKED_SYMBOL"), QStringLiteral("ohlcv-1h"),
      QDate{2018, 5, 1}, QDate{2018, 5, 2});

  QVERIFY(bars.empty());
}

void ReplayDataLoaderTest::loadBacktestBars_preservesMissingFileError() {
  const auto result = bte::bindings::loadBacktestBars(
      "NOT_A_TRACKED_SYMBOL", "ohlcv-1h", QDate{2018, 5, 1}, QDate{2018, 5, 2});

  QVERIFY(!result.ok());
  QCOMPARE(result.error().code, bte::core::ErrorCode::notFound);
  QVERIFY(result.error().message.find("NOT_A_TRACKED_SYMBOL") !=
          std::string::npos);
}

void ReplayDataLoaderTest::loadBacktestBars_returnsSuccessfulEmptyRange() {
  const auto hourly = bte::bindings::loadBacktestBars(
      "AAPL", "ohlcv-1h", QDate{2035, 1, 1}, QDate{2035, 1, 2});
  const auto daily = bte::bindings::loadBacktestBars(
      "AAPL", "ohlcv-1d", QDate{2035, 1, 1}, QDate{2035, 1, 2});

  QVERIFY(hourly.ok());
  QVERIFY(hourly.value().empty());
  QVERIFY(daily.ok());
  QVERIFY(daily.value().empty());
}

void ReplayDataLoaderTest::loadBacktestBars_validatesDateRangeBoundaries() {
  const auto invalid = bte::bindings::loadBacktestBars(
      "AAPL", "ohlcv-1h", QDate{}, QDate{2018, 5, 2});
  const auto reversed = bte::bindings::loadBacktestBars(
      "AAPL", "ohlcv-1h", QDate{2018, 5, 3}, QDate{2018, 5, 2});
  const auto maximum = bte::bindings::loadBacktestBars(
      "AAPL", "ohlcv-1h", QDate{9999, 12, 31}, QDate{9999, 12, 31});

  QVERIFY(!invalid.ok());
  QVERIFY(!reversed.ok());
  QVERIFY(maximum.ok());
  QCOMPARE(invalid.error().code, bte::core::ErrorCode::invalidArgument);
  QCOMPARE(reversed.error().code, bte::core::ErrorCode::invalidArgument);
}

void ReplayDataLoaderTest::
    loadBacktestBars_findsManagedDataFromAnUnrelatedWorkingDirectory() {
  const auto original = std::filesystem::current_path();
  QTemporaryDir temporary;
  QVERIFY(temporary.isValid());
  std::filesystem::current_path(temporary.path().toStdString());

  const auto result = bte::bindings::loadBacktestBars(
      "AAPL", "ohlcv-1h", QDate{2018, 5, 1}, QDate{2018, 5, 1});

  std::filesystem::current_path(original);
  QVERIFY(result.ok());
  QVERIFY(!result.value().empty());
}

void ReplayDataLoaderTest::
    loadBacktestBars_doesNotThrowWhenCurrentDirectoryDisappears() {
  const auto original = std::filesystem::current_path();
  QTemporaryDir temporary;
  QVERIFY(temporary.isValid());
  const std::filesystem::path directory{temporary.path().toStdU16String()};
  std::filesystem::current_path(directory);
  std::error_code removalError;
  const auto removed = std::filesystem::remove(directory, removalError);

  const auto result = bte::bindings::loadBacktestBars(
      "AAPL", "ohlcv-1h", QDate{2018, 5, 1}, QDate{2018, 5, 1});

  std::filesystem::current_path(original);
#if defined(_WIN32)
  // Windows keeps the current directory open until the process leaves it.
  QVERIFY(!removed);
  QVERIFY(removalError);
#else
  QVERIFY(removed);
  QVERIFY(!removalError);
#endif
  QVERIFY(result.ok());
  QVERIFY(!result.value().empty());
}

void ReplayDataLoaderTest::loadBacktestBars_honorsRequestedCancellation() {
  bte::core::CancellationSource cancellation;
  cancellation.requestCancellation();

  const auto result =
      bte::bindings::loadBacktestBars("AAPL", "ohlcv-1h", QDate{2018, 5, 1},
                                      QDate{2018, 5, 1}, cancellation.token());

  QVERIFY(!result.ok());
  QCOMPARE(result.error().code, bte::core::ErrorCode::cancelled);
}

void ReplayDataLoaderTest::
    loadBacktestBarsFrom_obeysTheDeclaredSourceTimeframe() {
  const auto csvBytes = "symbol,ts,open,high,low,close,volume\n"
                        "SYN,2024-01-01T10:00:00Z,100,102,99,101,100\n"
                        "SYN,2024-01-01T11:00:00Z,101,103,100,102,200\n"
                        "SYN,2024-01-02T10:00:00Z,102,104,101,103,300\n";
  QTemporaryDir temporary;
  QVERIFY(temporary.isValid());
  const auto csvDirectory =
      writeDeclaredCsv(temporary.path().toStdString(), "ohlcv-1h", csvBytes);

  const auto hourly = bte::bindings::loadBacktestBarsFrom(
      "SYN", "ohlcv-1h", QDate{2024, 1, 1}, QDate{2024, 1, 2}, csvDirectory);
  const auto dailyFromHourly = bte::bindings::loadBacktestBarsFrom(
      "SYN", "ohlcv-1d", QDate{2024, 1, 1}, QDate{2024, 1, 2}, csvDirectory);
  QVERIFY2(hourly.ok(), hourly.error().message.c_str());
  QVERIFY2(dailyFromHourly.ok(), dailyFromHourly.error().message.c_str());
  QCOMPARE(hourly.value().size(), 3U);
  QCOMPARE(dailyFromHourly.value().size(), 2U);
  const auto &firstDailyBar = dailyFromHourly.value().front();
  QVERIFY(firstDailyBar.ts == bte::core::Timestamp{std::chrono::sys_days{
                                  std::chrono::year{2024} / 1 / 1}});
  QCOMPARE(firstDailyBar.open, 100.0);
  QCOMPARE(firstDailyBar.high, 103.0);
  QCOMPARE(firstDailyBar.low, 99.0);
  QCOMPARE(firstDailyBar.close, 102.0);
  QCOMPARE(firstDailyBar.volume, 300.0);
  const auto &secondDailyBar = dailyFromHourly.value().back();
  QVERIFY(secondDailyBar.ts == bte::core::Timestamp{std::chrono::sys_days{
                                   std::chrono::year{2024} / 1 / 2}});
  QCOMPARE(secondDailyBar.open, 102.0);
  QCOMPARE(secondDailyBar.high, 104.0);
  QCOMPARE(secondDailyBar.low, 101.0);
  QCOMPARE(secondDailyBar.close, 103.0);
  QCOMPARE(secondDailyBar.volume, 300.0);

  const auto dailyCsvBytes = "symbol,ts,open,high,low,close,volume\n"
                             "SYN,2024-01-01T00:00:00Z,200,210,195,207,1000\n"
                             "SYN,2024-01-02T00:00:00Z,207,215,204,212,1250\n"
                             "SYN,2024-01-03T00:00:00Z,212,219,210,218,1400\n";
  writeDeclaredCsv(temporary.path().toStdString(), "ohlcv-1d", dailyCsvBytes);
  const auto dailySource = bte::bindings::loadBacktestBarsFrom(
      "SYN", "ohlcv-1d", QDate{2024, 1, 1}, QDate{2024, 1, 2}, csvDirectory);
  const auto hourlyFromDaily = bte::bindings::loadBacktestBarsFrom(
      "SYN", "ohlcv-1h", QDate{2024, 1, 1}, QDate{2024, 1, 2}, csvDirectory);

  QVERIFY2(dailySource.ok(), dailySource.error().message.c_str());
  QCOMPARE(dailySource.value().size(), 2U);
  const auto &firstSourceDailyBar = dailySource.value().front();
  QVERIFY(firstSourceDailyBar.ts == bte::core::Timestamp{std::chrono::sys_days{
                                        std::chrono::year{2024} / 1 / 1}});
  QCOMPARE(firstSourceDailyBar.open, 200.0);
  QCOMPARE(firstSourceDailyBar.high, 210.0);
  QCOMPARE(firstSourceDailyBar.low, 195.0);
  QCOMPARE(firstSourceDailyBar.close, 207.0);
  QCOMPARE(firstSourceDailyBar.volume, 1000.0);
  const auto &secondSourceDailyBar = dailySource.value().back();
  QVERIFY(secondSourceDailyBar.ts == bte::core::Timestamp{std::chrono::sys_days{
                                         std::chrono::year{2024} / 1 / 2}});
  QCOMPARE(secondSourceDailyBar.open, 207.0);
  QCOMPARE(secondSourceDailyBar.high, 215.0);
  QCOMPARE(secondSourceDailyBar.low, 204.0);
  QCOMPARE(secondSourceDailyBar.close, 212.0);
  QCOMPARE(secondSourceDailyBar.volume, 1250.0);
  QVERIFY(!hourlyFromDaily.ok());
  QCOMPARE(hourlyFromDaily.error().code, bte::core::ErrorCode::schemaMismatch);
}

void ReplayDataLoaderTest::loadBacktestBarsFrom_rejectsUnsupportedTimeframes() {
  QTemporaryDir temporary;
  QVERIFY(temporary.isValid());
  const auto csvDirectory =
      writeDeclaredCsv(temporary.path().toStdString(), "ohlcv-1m",
                       "symbol,ts,open,high,low,close,volume\n"
                       "SYN,2024-01-01T10:00:00Z,100,102,99,101,100\n");

  const auto unsupportedSource = bte::bindings::loadBacktestBarsFrom(
      "SYN", "ohlcv-1d", QDate{2024, 1, 1}, QDate{2024, 1, 1}, csvDirectory);
  const auto unsupportedRequest = bte::bindings::loadBacktestBarsFrom(
      "SYN", "ohlcv-5m", QDate{2024, 1, 1}, QDate{2024, 1, 1}, csvDirectory);

  QVERIFY(!unsupportedSource.ok());
  QVERIFY(!unsupportedRequest.ok());
  QCOMPARE(unsupportedSource.error().code,
           bte::core::ErrorCode::schemaMismatch);
  QCOMPARE(unsupportedRequest.error().code,
           bte::core::ErrorCode::schemaMismatch);
}

void ReplayDataLoaderTest::
    availableReplaySourcesUsesTheManifestBoundSymbolCatalog() {
  QTemporaryDir temporary;
  QVERIFY(temporary.isValid());
  const auto csvDirectory =
      writeDeclaredCsv(temporary.path().toStdString(), "ohlcv-1d",
                       "symbol,ts,open,high,low,close,volume\n"
                       "SYN,2024-01-01T00:00:00Z,100,102,99,101,100\n");
  {
    std::ofstream symbols{csvDirectory.parent_path() / "Symbols.txt"};
    symbols << "SYN\nMISSING\n";
  }

  const auto sources = bte::bindings::availableReplaySources(csvDirectory);

  QVERIFY2(sources.ok(), sources.error().message.c_str());
  QCOMPARE(sources.value().size(), 1U);
  QCOMPARE(sources.value().front().symbol, std::string{"SYN"});
  QCOMPARE(sources.value().front().timeframe, std::string{"ohlcv-1d"});
}

void ReplayDataLoaderTest::availableReplaySourcesPropagatesCatalogFailures() {
  QTemporaryDir temporary;
  QVERIFY(temporary.isValid());
  const auto csvDirectory =
      std::filesystem::path{temporary.path().toStdString()} / "Extracted";
  std::filesystem::create_directories(csvDirectory);
  {
    std::ofstream csv{csvDirectory / "BROKEN.csv", std::ios::binary};
    csv << "invalid,csv,header\n";
  }

  const auto sources = bte::bindings::availableReplaySources(csvDirectory);

  QVERIFY(!sources.ok());
  QCOMPARE(sources.error().code, bte::core::ErrorCode::schemaMismatch);
}

void ReplayDataLoaderTest::
    loadBacktestBars_resolvesVerifiedDottedSymbolThroughPreviewLoader() {
  const std::string contents =
      "symbol,ts,open,high,low,close,volume\n"
      "BRK.B,2024-01-02 14:00:00+00:00,100,105,99,104,1000\n";
  const ScopedCsvSource source{"BRK_B.csv", "ohlcv-1h", contents, "BRK.B\n"};

  const auto result = bte::bindings::loadBacktestBars(
      "BRK.B", "ohlcv-1h", QDate{2024, 1, 2}, QDate{2024, 1, 2});

  QVERIFY(result.ok());
  QCOMPARE(result.value().size(), 1U);
  QCOMPARE(result.value().front().close, 104.0);
}

void ReplayDataLoaderTest::
    loadBacktestBars_distinguishesDeclaredDailyAndHourlySources() {
  const std::string contents =
      "symbol,ts,open,high,low,close,volume\n"
      "AAPL,2024-01-02 14:00:00+00:00,100,105,99,104,1000\n"
      "AAPL,2024-01-02 15:00:00+00:00,104,108,103,107,2000\n";
  const std::string symbols = "AAPL\n";
  std::vector<bte::core::Bar> aggregated;
  {
    const ScopedCsvSource source{"AAPL.csv", "ohlcv-1h", contents, symbols};
    const auto result = bte::bindings::loadBacktestBars(
        "AAPL", "ohlcv-1d", QDate{2024, 1, 2}, QDate{2024, 1, 2});
    QVERIFY(result.ok());
    aggregated = result.value();
  }
  {
    const ScopedCsvSource source{"AAPL.csv", "ohlcv-1d", contents, symbols};
    const auto result = bte::bindings::loadBacktestBars(
        "AAPL", "ohlcv-1d", QDate{2024, 1, 2}, QDate{2024, 1, 2});
    QVERIFY(result.ok());
    QCOMPARE(result.value().size(), 2U);
  }

  QCOMPARE(aggregated.size(), 1U);
  QCOMPARE(aggregated.front().volume, 3000.0);
  QCOMPARE(aggregated.front().high, 108.0);
}

void ReplayDataLoaderTest::
    loadBacktestBars_rejectsUnsupportedAndMismatchedSourceIdentity() {
  const std::string unsupportedContents =
      "symbol,ts,open,high,low,close,volume\n"
      "AAPL,2024-01-02 14:00:00+00:00,100,105,99,104,1000\n";
  {
    const ScopedCsvSource source{"AAPL.csv", "ohlcv-1s", unsupportedContents,
                                 "AAPL\n"};
    const auto result = bte::bindings::loadBacktestBars(
        "AAPL", "ohlcv-1h", QDate{2024, 1, 2}, QDate{2024, 1, 2});
    QVERIFY(!result.ok());
    QCOMPARE(result.error().code, bte::core::ErrorCode::schemaMismatch);
    QVERIFY(result.error().message.find("unsupported") != std::string::npos);
    const auto availableSymbols = bte::bindings::loadBacktestSymbols();
    QVERIFY(availableSymbols.ok());
    QVERIFY(availableSymbols.value().empty());
  }
  {
    const auto unsupportedRequest = bte::bindings::loadBacktestBars(
        "AAPL", "ohlcv-5m", QDate{2024, 1, 2}, QDate{2024, 1, 2});
    QVERIFY(!unsupportedRequest.ok());
    QCOMPARE(unsupportedRequest.error().code,
             bte::core::ErrorCode::schemaMismatch);
    QVERIFY(unsupportedRequest.error().message.find(
                "requested replay timeframe") != std::string::npos);
  }
  {
    const auto dailyContents =
        std::string{"symbol,ts,open,high,low,close,volume\n"} +
        "AAPL,2024-01-02 14:00:00+00:00,100,105,99,104,1000\n";
    const ScopedCsvSource source{"AAPL.csv", "ohlcv-1d", dailyContents,
                                 "AAPL\n"};
    const auto result = bte::bindings::loadBacktestBars(
        "AAPL", "ohlcv-1h", QDate{2024, 1, 2}, QDate{2024, 1, 2});
    QVERIFY(!result.ok());
    QCOMPARE(result.error().code, bte::core::ErrorCode::schemaMismatch);
    QVERIFY(result.error().message.find("Daily CSV source") !=
            std::string::npos);
  }
  {
    const auto mismatchedContents =
        std::string{"symbol,ts,open,high,low,close,volume\n"} +
        "AAPL,2024-01-02 14:00:00+00:00,100,105,99,104,1000\n";
    const ScopedCsvSource source{"BRK_B.csv", "ohlcv-1h", mismatchedContents,
                                 "BRK.B\n"};
    const auto result = bte::bindings::loadBacktestBars(
        "BRK.B", "ohlcv-1h", QDate{2024, 1, 2}, QDate{2024, 1, 2});
    QVERIFY(!result.ok());
    QCOMPARE(result.error().code, bte::core::ErrorCode::invalidArgument);
    QVERIFY(result.error().message.find("requested symbol") !=
            std::string::npos);
  }
}

void ReplayDataLoaderTest::loadBacktestSymbolsUsesOnlyDeclaredCatalogSymbols() {
  const std::string contents =
      "symbol,ts,open,high,low,close,volume\n"
      "BRK.B,2024-01-02 14:00:00+00:00,100,105,99,104,1000\n";
  const ScopedCsvSource source{"BRK_B.csv", "ohlcv-1h", contents,
                               "AAPL\nBRK.B\n"};

  const auto symbols = bte::bindings::loadBacktestSymbols();

  QVERIFY2(symbols.ok(), symbols.ok() ? "" : symbols.error().message.c_str());
  QCOMPARE(symbols.value().size(), 1U);
  QCOMPARE(symbols.value().front(), QStringLiteral("BRK.B"));
}

void ReplayDataLoaderTest::previewRequestPublishesTypedResultOnOwnerThread() {
  bte::bindings::ReplayPreviewRequests requests;
  std::optional<bte::bindings::ReplayPreviewRequests::PreviewResult> result;
  QThread *callbackThread = nullptr;
  requests.request("AAPL", "ohlcv-1h", QDate{2018, 5, 1}, QDate{2018, 5, 1},
                   [&](auto value) {
                     callbackThread = QThread::currentThread();
                     result = std::move(value);
                   });

  QVERIFY(bte::test::waitUntil([&] { return result.has_value(); }));
  QCOMPARE(callbackThread, QThread::currentThread());
  QVERIFY(result->ok());
  QVERIFY(!result->value().empty());

  result.reset();
  requests.request("NOT_A_TRACKED_SYMBOL", "ohlcv-1h", QDate{2018, 5, 1},
                   QDate{2018, 5, 1},
                   [&](auto value) { result = std::move(value); });
  QVERIFY(bte::test::waitUntil([&] { return result.has_value(); }));
  QVERIFY(!result->ok());
  QCOMPARE(result->error().code, bte::core::ErrorCode::notFound);
}

void ReplayDataLoaderTest::previewRequestSupersedesAndCancelsOlderLoad() {
  bte::bindings::testing::clearReplayPreviewRequestHooks();
  bte::bindings::ReplayPreviewRequests requests;
  bte::bindings::testing::blockNextReplayPreviewUntilCancelled();
  bool staleCallbackCalled = false;
  bool latestCallbackCalled = false;
  requests.request("AAPL", "ohlcv-1h", QDate{2018, 5, 1}, QDate{2018, 5, 1},
                   [&](auto) { staleCallbackCalled = true; });
  QVERIFY(bte::test::waitUntil(
      [] { return bte::bindings::testing::replayPreviewWorkerStarted(); }));
  requests.request("AAPL", "ohlcv-1h", QDate{2018, 5, 2}, QDate{2018, 5, 2},
                   [&](auto result) {
                     latestCallbackCalled =
                         result.ok() && !result.value().empty();
                   });

  QVERIFY(bte::test::waitUntil([&] { return latestCallbackCalled; }));
  QTest::qWait(50);
  QVERIFY(!staleCallbackCalled);
  QCOMPARE(bte::bindings::testing::replayPreviewRequestCount(), 2U);
  bte::bindings::testing::clearReplayPreviewRequestHooks();
}

} // namespace

QTEST_MAIN(ReplayDataLoaderTest)

#include "UnitTest_ReplayDataLoader.moc"

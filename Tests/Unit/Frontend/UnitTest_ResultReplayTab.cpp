#include "Bte/Frontend/ReplayTab.h"

#include "Bte/Bindings/BacktestSessionVm.h"
#include "Bte/Bindings/ResultReplayRequests.h"
#include "Bte/Core/Time.h"
#include "Bte/Data/ReleaseSnapshot.h"
#include "Bte/Frontend/QtChartsCandlestickView.h"
#include "Bte/Results/ResultStore.h"
#include "Bte/Strategy/SelectableStrategy.h"

#include "ReplayCursorRestoration.h"
#include "ReplayDataLoaderTestHooks.h"
#include "ReplayPreviewRequestsTestHooks.h"
#include "ResultReplayRequestsTestHooks.h"
#include "WaitUntil.h"

#include <QAccessible>
#include <QByteArray>
#include <QCandlestickSeries>
#include <QChart>
#include <QChartView>
#include <QComboBox>
#include <QDate>
#include <QDateEdit>
#include <QDateTime>
#include <QDebug>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QGraphicsItem>
#include <QGraphicsRectItem>
#include <QGraphicsScene>
#include <QGroupBox>
#include <QLabel>
#include <QLineF>
#include <QMetaObject>
#include <QPointer>
#include <QPushButton>
#include <QScatterSeries>
#include <QSignalSpy>
#include <QSlider>
#include <QStringList>
#include <QSysInfo>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTime>
#include <QTimeZone>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidget>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {

#if defined(NDEBUG)
constexpr std::size_t p03WarmupCount = 2;
constexpr std::size_t p03MeasuredSampleCount = 20;

void logP03Samples(const QString &fixture, const QString &operation,
                   const std::vector<std::int64_t> &samples,
                   const std::size_t measuredSampleCount) {
  auto orderedSamples = samples;
  std::ranges::sort(orderedSamples);
  auto rawSamples = QStringList{};
  for (const auto sample : samples) {
    rawSamples.append(QString::number(sample));
  }
  const auto percentileIndex =
      [size = orderedSamples.size()](const std::size_t percentile) {
        return ((size * percentile + 99U) / 100U) - 1U;
      };
  const auto line =
      QStringLiteral("P03 build=Release os=%1 arch=%2 fixture=%3 operation=%4 "
                     "warmups=%5 samples=%6 unit=us p50=%7 p95=%8 raw_us=%9")
          .arg(QSysInfo::productType(), QSysInfo::currentCpuArchitecture(),
               fixture, operation)
          .arg(static_cast<qulonglong>(p03WarmupCount))
          .arg(static_cast<qulonglong>(measuredSampleCount))
          .arg(orderedSamples.at(percentileIndex(50)))
          .arg(orderedSamples.at(percentileIndex(95)))
          .arg(rawSamples.join(','));
  qInfo().noquote() << line;
}
#endif

class ScopedEnvironmentRestore final {
public:
  explicit ScopedEnvironmentRestore(QByteArray name)
      : name_{std::move(name)},
        previous_{qEnvironmentVariableIsSet(name_.constData())
                      ? std::optional<QByteArray>{qgetenv(name_.constData())}
                      : std::nullopt} {}

  ~ScopedEnvironmentRestore() {
    if (previous_.has_value()) {
      qputenv(name_.constData(), *previous_);
    } else {
      qunsetenv(name_.constData());
    }
  }

  ScopedEnvironmentRestore(const ScopedEnvironmentRestore &) = delete;
  ScopedEnvironmentRestore &
  operator=(const ScopedEnvironmentRestore &) = delete;
  ScopedEnvironmentRestore(ScopedEnvironmentRestore &&) = delete;
  ScopedEnvironmentRestore &operator=(ScopedEnvironmentRestore &&) = delete;

private:
  QByteArray name_;
  std::optional<QByteArray> previous_;
};

class ScopedReplayCsvDataDirectory final {
public:
  explicit ScopedReplayCsvDataDirectory(std::filesystem::path directory) {
    bte::bindings::testing::setReplayCsvDataDirectoryForTests(
        std::move(directory));
  }

  ~ScopedReplayCsvDataDirectory() {
    bte::bindings::testing::clearReplayCsvDataDirectoryForTests();
  }

  ScopedReplayCsvDataDirectory(const ScopedReplayCsvDataDirectory &) = delete;
  ScopedReplayCsvDataDirectory &
  operator=(const ScopedReplayCsvDataDirectory &) = delete;
  ScopedReplayCsvDataDirectory(ScopedReplayCsvDataDirectory &&) = delete;
  ScopedReplayCsvDataDirectory &
  operator=(ScopedReplayCsvDataDirectory &&) = delete;
};

class ResultReplayTabTest final : public QObject {
  Q_OBJECT

private slots:
  void tradeLogIsKeyboardReachableAndChartSummarizesMixedFills();
  void fiftyThousandBarClusteredFillReplayReportsReleaseTimings();
  void initTestCase();
  void previewEditsAndObsoleteLoadPreserveTheOpenedResult();
  void rapidSwitchRejectsStaleCompletionAndPresentsExactFirstFrame();
  void resultControlsAndPersistedFillDetailsAreAccessible();
  void successfulResultStatusRemainsVisibleWhenSetupIsCollapsed();
  void collapsedSetupShowsActiveSourceAndOpenFailure();
  void portfolioDisplaysRealizedAndUnrealizedPnlDuringReplay();
  void dailyMarkersAnchorToTheirCandleAndKeepActualFillTime();
  void externalOpenDefersCatalogRefreshUntilOpenCompletes();
  void resultKeyboardShortcutsRestartAndSpeedMapping();
  void replayStepShortcutsYieldToFocusedControls();
  void selectionWhilePlayingStopsPriorPlayback();
  void timeframeChangeDuringOpenReplacesThePendingRequest();
  void timeframeSwitchKeepsTheProgressivePrefixAndCurrentDate();
  void timeframeSwitchKeepsPartialUtcDayAndReachedPrefix();
  void restoreCursorUsesNearestPriorFrameWhenUtcDateIsMissing();
  void resultControlsCoverEmptyTerminalUnavailableAndNavigationBoundaries();
  void catalogWorkerExceptionCompletesAndCanRetry();
  void catalogEmptyAndFailureStatesArePresented();
  void configuredDefaultStoreUsesEnvironmentOverride();
  void tabOwnsRequestWorkerAndDestroysItWithPendingOpen();
  void maximumPlaybackBatchesFramesWithoutTruncatingReachedCandles();
  void multiDaySelectableFillsAppearOnlyWhenPlaybackReachesTheirBars();
  void resultSeekSliderCoalescesDragAndKeepsKeyboardSeek();
  void longRangeSeekPresentsEveryReachedCandleAndFill();
  void p03ReleaseInteractionSamples_data();
  void p03ReleaseInteractionSamples();
  void replaySeekSliderDefersBackwardDragUpdatesUntilRelease();
  void maximumPlaybackStopsAtAndAfterTheFinalFrame();
  void trashedActiveResultStopsReplayAndClearsSelection();
  void renamedResultRefreshesSelectorWithoutChangingOpenId();
  void thirtyTwoCharacterNamedOptionOpensItsStoredResultId();
  void preservedLegacyArtifactsWarnBesideUsableSavedResults();
  void resultWithoutFramesCannotFallBackToPreview_data();
  void resultWithoutFramesCannotFallBackToPreview();
  void showingReplayRefreshesSavedResultsWithoutResettingPlayback();
  void selectorOpenDefersVisibilityRefresh_data();
  void selectorOpenDefersVisibilityRefresh();

private:
  QTemporaryDir temporaryDirectory_;
  std::filesystem::path root_;
  std::string snapshotId_;
  std::string firstResultId_;
  std::string secondResultId_;
  std::string emptyResultId_;
  std::string terminalResultId_;
  std::string largeResultId_;
  std::string partialDayResultId_;
  std::string multiDayMultiFillResultId_;
  std::string unavailableResultId_ = std::string(32, 'd');
};

void ResultReplayTabTest::selectorOpenDefersVisibilityRefresh_data() {
  QTest::addColumn<QString>("completion");
  QTest::newRow("success") << QString{"success"};
  QTest::newRow("failure") << QString{"failure"};
  QTest::newRow("preview cancellation") << QString{"preview"};
}

void ResultReplayTabTest::selectorOpenDefersVisibilityRefresh() {
  QFETCH(QString, completion);
  const ScopedReplayCsvDataDirectory csvDirectory{root_ / "Source"};
  bte::frontend::ReplayTab tab{root_ / "Store", root_ / "Data"};
  auto *selector = tab.findChild<QComboBox *>("replayResultCombo");
  auto *status = tab.findChild<QLabel *>("replayResultStatusLabel");
  auto *open = tab.findChild<QPushButton *>("replayOpenResultButton");
  auto *load = tab.findChild<QPushButton *>("replayLoadButton");
  QVERIFY(selector && status && open && load);
  tab.show();
  QVERIFY(bte::test::waitUntil([&] { return selector->count() > 0; }));
  selector->setCurrentIndex(
      selector->findData(QString::fromStdString(firstResultId_)));
  bte::bindings::testing::blockNextResultOpenUntilCancelled();
  open->click();
  QVERIFY(bte::test::waitUntil(
      [] { return bte::bindings::testing::resultOpenWorkerStarted(); }));
  const auto requestsBeforeShow =
      bte::bindings::testing::resultCatalogRequestCount();
  tab.hide();
  tab.show();
  QCOMPARE(bte::bindings::testing::resultCatalogRequestCount(),
           requestsBeforeShow);

  auto store = bte::results::ResultStore::open(root_ / "Store", root_ / "Data");
  QVERIFY(store.ok());
  const auto name = QString{"Updated during %1"}.arg(completion);
  QVERIFY(
      store.value()->renameResult(secondResultId_, name.toStdString()).ok());
  if (completion == "preview") {
    auto *symbol = tab.findChild<QComboBox *>("replaySymbolCombo");
    auto *schema = tab.findChild<QComboBox *>("replaySchemaCombo");
    auto *startDate = tab.findChild<QDateEdit *>("replayStartDateEdit");
    auto *endDate = tab.findChild<QDateEdit *>("replayEndDateEdit");
    QVERIFY(symbol && schema && startDate && endDate);
    const auto symbolIndex = symbol->findText("SYN");
    QVERIFY(symbolIndex >= 0);
    symbol->setCurrentIndex(symbolIndex);
    schema->setCurrentText("ohlcv-1h");
    startDate->setDate(QDate{2024, 1, 1});
    endDate->setDate(QDate{2024, 1, 2});
    load->click();
    QVERIFY(bte::test::waitUntil(
        [&] { return status->text().startsWith("Bar-only preview —"); }));
  } else {
    if (completion == "failure") {
      selector->setCurrentText(QString(32, '0'));
    }
    // Replace the blocked open through the selector's normal action.
    open->click();
    QVERIFY(bte::test::waitUntil([&] {
      return status->text().startsWith(
          completion == "success" ? "Result " : "Cannot open result");
    }));
  }
  bte::bindings::testing::clearResultReplayRequestHooks();
  QVERIFY(bte::test::waitUntil([&] {
    const auto index =
        selector->findData(QString::fromStdString(secondResultId_));
    return index >= 0 && selector->itemText(index).startsWith(name);
  }));
}

void ResultReplayTabTest::
    showingReplayRefreshesSavedResultsWithoutResettingPlayback() {
  bte::frontend::ReplayTab tab{root_ / "Store", root_ / "Data"};
  auto *selector = tab.findChild<QComboBox *>("replayResultCombo");
  auto *status = tab.findChild<QLabel *>("replayResultStatusLabel");
  auto *seek = tab.findChild<QSlider *>("replaySeekSlider");
  auto *chart = tab.findChild<bte::frontend::QtChartsCandlestickView *>(
      "replayCandlestickChartView");
  QVERIFY(selector && status && seek && chart);
  tab.show();
  const auto activeId = QString::fromStdString(firstResultId_);
  tab.openResult(activeId);
  QVERIFY(bte::test::waitUntil([&] {
    return status->text().startsWith("Result ") &&
           selector->findData(activeId) >= 0;
  }));
  seek->setValue(1);
  const auto priorCount = selector->count();
  tab.hide();

  const auto run = bte::bindings::runPersistedBacktestConfiguration(
      {.symbol = "SYN",
       .schema = "ohlcv-1h",
       .startDate = QDate{2024, 1, 1},
       .endDate = QDate{2024, 1, 2},
       .initialCapital = 2'000,
       .quantityShares = 1,
       .selectableStrategy = {},
       .snapshotId = {}},
      {.resultStore = root_ / "Store",
       .dataStore = root_ / "Data",
       .snapshotId = snapshotId_,
       .strategyHash = std::string(64, 'c')});
  QVERIFY2(run.ok(), run.error().message.c_str());
  auto store = bte::results::ResultStore::open(root_ / "Store", root_ / "Data");
  QVERIFY(store.ok());
  QVERIFY(store.value()->publishDraft(run.value().resultId).ok());
  QVERIFY(store.value()->renameResult(run.value().resultId, "Just saved").ok());
  const auto savedId = QString::fromStdString(run.value().resultId);
  QCOMPARE(selector->findData(savedId), -1);

  tab.show();
  QVERIFY(
      bte::test::waitUntil([&] { return selector->findData(savedId) >= 0; }));
  QCOMPARE(selector->count(), priorCount + 1);
  QVERIFY(
      selector->itemText(selector->findData(savedId)).startsWith("Just saved"));
  QCOMPARE(selector->currentData().toString(), activeId);
  QCOMPARE(seek->value(), 1);
  QCOMPARE(chart->candleCount(), 2U);

  // A later refresh also removes trashed entries without touching the cursor.
  tab.hide();
  QVERIFY(store.value()->moveToTrash(run.value().resultId).ok());
  tab.show();
  QVERIFY(
      bte::test::waitUntil([&] { return selector->findData(savedId) < 0; }));
  QCOMPARE(selector->count(), priorCount);
  QCOMPARE(selector->currentData().toString(), activeId);
  QCOMPARE(seek->value(), 1);
  QCOMPARE(chart->candleCount(), 2U);
}

void ResultReplayTabTest::resultWithoutFramesCannotFallBackToPreview_data() {
  QTest::addColumn<QString>("scenario");
  QTest::newRow("pending") << QString{"pending"};
  QTest::newRow("missing") << QString{"missing"};
  QTest::newRow("unavailable") << QString{"unavailable"};
  QTest::newRow("empty selection") << QString{"empty"};
  QTest::newRow("closed") << QString{"closed"};
}

void ResultReplayTabTest::resultWithoutFramesCannotFallBackToPreview() {
  QFETCH(QString, scenario);
  const ScopedReplayCsvDataDirectory csvDirectory{root_ / "Source"};
  bte::frontend::ReplayTab tab{root_ / "Store", root_ / "Data"};
  auto *status = tab.findChild<QLabel *>("replayResultStatusLabel");
  auto *chart = tab.findChild<bte::frontend::QtChartsCandlestickView *>(
      "replayCandlestickChartView");
  auto *step = tab.findChild<QToolButton *>("replayStepForwardButton");
  auto *back = tab.findChild<QToolButton *>("replayStepBackButton");
  auto *play = tab.findChild<QToolButton *>("replayPlayPauseButton");
  auto *timer = tab.findChild<QTimer *>("replayPlaybackTimer");
  auto *load = tab.findChild<QPushButton *>("replayLoadButton");
  auto *capital =
      tab.findChild<QDoubleSpinBox *>("replayInitialCapitalSpinBox");
  auto *speed = tab.findChild<QComboBox *>("replaySpeedCombo");
  auto *cash = tab.findChild<QLabel *>("replayCashLabel");
  auto *selector = tab.findChild<QComboBox *>("replayResultCombo");
  QVERIFY(status && chart && step && back && play && timer && load && capital &&
          cash && selector && speed);
  QVERIFY(bte::test::waitUntil([&] { return selector->count() > 0; }));

  auto *symbol = tab.findChild<QComboBox *>("replaySymbolCombo");
  auto *schema = tab.findChild<QComboBox *>("replaySchemaCombo");
  auto *startDate = tab.findChild<QDateEdit *>("replayStartDateEdit");
  auto *endDate = tab.findChild<QDateEdit *>("replayEndDateEdit");
  QVERIFY(symbol && schema && startDate && endDate);
  QVERIFY(symbol->count() > 0);
  const auto symbolIndex = symbol->findText("SYN");
  QVERIFY(symbolIndex >= 0);
  symbol->setCurrentIndex(symbolIndex);
  schema->setCurrentText("ohlcv-1h");
  startDate->setDate(QDate{2024, 1, 1});
  endDate->setDate(QDate{2024, 1, 2});
  QVERIFY(load->isEnabled());
  load->click();
  QVERIFY(bte::test::waitUntil(
      [&] { return status->text().startsWith("Bar-only preview —"); }));

  // Leave a real, explicitly loaded preview cursor behind before opening a
  // saved Result. Pending or failed Result opens must not fall back to it.
  step->click();
  QCOMPARE(chart->candleCount(), 1U);
  const auto validId = QString::fromStdString(firstResultId_);
  if (scenario == "pending") {
    bte::bindings::testing::blockNextResultOpenUntilCancelled();
    tab.openResult(validId);
    QVERIFY(status->text().startsWith("Loading result"));
  } else if (scenario == "missing") {
    tab.openResult(QString(32, '0'));
    QVERIFY(bte::test::waitUntil(
        [&] { return status->text().startsWith("Cannot open result"); }));
  } else if (scenario == "unavailable") {
    tab.openResult(QString::fromStdString(unavailableResultId_));
    QVERIFY(status->text().startsWith("Result unavailable"));
  } else if (scenario == "empty") {
    tab.openResult("   ");
    QCOMPARE(status->text(), QString{"Select a saved result"});
  } else {
    tab.openResult(validId);
    QVERIFY(bte::test::waitUntil(
        [&] { return status->text().startsWith("Result "); }));
    tab.closeResultIfId(validId);
    QCOMPARE(status->text(), QString{"Select a saved result"});
  }
  const auto resultStatus = status->text();
  QCOMPARE(chart->candleCount(), 0U);
  back->click();
  step->click();
  play->click();
  QVERIFY(QMetaObject::invokeMethod(timer, "timeout", Qt::DirectConnection));
  capital->setValue(12345.0);
  speed->setCurrentText("max");
  QVERIFY(QMetaObject::invokeMethod(timer, "timeout", Qt::DirectConnection));
  QCOMPARE(chart->candleCount(), 0U);
  QCOMPARE(cash->text(), QString{"Cash: --"});
  QCOMPARE(status->text(), resultStatus);
  QVERIFY(!timer->isActive());

  // An explicit preview load is the way back; valid results remain usable.
  bte::bindings::testing::clearResultReplayRequestHooks();
  QVERIFY(load->isEnabled());
  load->click();
  QVERIFY2(bte::test::waitUntil(
               [&] { return status->text().startsWith("Bar-only preview —"); },
               std::chrono::seconds{15}),
           qPrintable(status->text()));
  if (scenario == "missing") {
    auto store =
        bte::results::ResultStore::open(root_ / "Store", root_ / "Data");
    QVERIFY(store.ok());
    const auto renamed = QString{"Renamed during preview"};
    QVERIFY(store.value()
                ->renameResult(secondResultId_, renamed.toStdString())
                .ok());
    tab.show();
    QVERIFY(bte::test::waitUntil([&] {
      const auto index =
          selector->findData(QString::fromStdString(secondResultId_));
      return index >= 0 && selector->itemText(index).startsWith(renamed);
    }));
    QVERIFY(status->text().startsWith("Bar-only preview —"));
  }
  QVERIFY(load->isEnabled());
  step->click();
  QCOMPARE(chart->candleCount(), 1U);
  tab.openResult(validId);
  QVERIFY(bte::test::waitUntil(
      [&] { return status->text().startsWith("Result "); }));
  step->click();
  QCOMPARE(chart->candleCount(), 2U);
}

void ResultReplayTabTest::
    preservedLegacyArtifactsWarnBesideUsableSavedResults() {
  const auto legacyId = std::string(32, 'b');
  const auto legacyPath =
      root_ / "Store" / "Staging" / (legacyId + ".bteresult");
  const std::string legacyBytes =
      "legacy staging must not be removed by Replay";
  {
    std::ofstream legacy{legacyPath};
    legacy << legacyBytes;
  }
  bte::frontend::ReplayTab tab{root_ / "Store", root_ / "Data"};
  auto *notices = tab.findChild<QLabel *>("replayRecoveryNoticesLabel");
  auto *selector = tab.findChild<QComboBox *>("replayResultCombo");
  auto *status = tab.findChild<QLabel *>("replayResultStatusLabel");
  auto *toggle = tab.findChild<QToolButton *>("replaySetupToggleButton");
  QVERIFY(notices != nullptr);
  QVERIFY(selector != nullptr);
  QVERIFY(status != nullptr);
  QVERIFY(toggle != nullptr);
  QVERIFY(!toggle->isChecked());
  QVERIFY(bte::test::waitUntil([&] {
    return notices->text().contains(QString::fromStdString(legacyId)) &&
           selector->findData(QString::fromStdString(firstResultId_)) >= 0;
  }));
  QVERIFY(!notices->isHidden());
  QVERIFY(notices->text().contains("preserved", Qt::CaseInsensitive));
  tab.openResult(QString::fromStdString(firstResultId_));
  QVERIFY(bte::test::waitUntil(
      [&] { return status->text().startsWith("Result "); }));
  QVERIFY(!notices->isHidden());
  QVERIFY(std::filesystem::is_regular_file(legacyPath));
  std::ifstream preserved{legacyPath};
  const std::string preservedBytes{std::istreambuf_iterator<char>{preserved},
                                   std::istreambuf_iterator<char>{}};
  QCOMPARE(preservedBytes, legacyBytes);
}

void ResultReplayTabTest::initTestCase() {
  QVERIFY(temporaryDirectory_.isValid());
  root_ = temporaryDirectory_.path().toStdString();
  std::filesystem::create_directories(root_ / "Source");
  std::ofstream source{root_ / "Source" / "SYN.csv"};
  source << "symbol,ts,open,high,low,close,volume,schemaName\n"
            "SYN,2024-01-01 23:00:00+00:00,100,102,99,101,1200,ohlcv-1h\n"
            "SYN,2024-01-02 00:00:00+00:00,101,104,100,103,2300,ohlcv-1h\n"
            "SYN,2024-01-02 01:00:00+00:00,103,105,102,104,3400,ohlcv-1h\n";
  source.close();
  std::ofstream largeSource{root_ / "Source" / "BIG.csv"};
  largeSource << "symbol,ts,open,high,low,close,volume,schemaName\n";
  auto timestamp = QDateTime{QDate{2024, 1, 1}, QTime{0, 0}, QTimeZone::UTC};
  for (auto index = 0; index < 520; ++index) {
    const auto open = 100 + (index % 7);
    const auto barTimestamp = index == 48 ? timestamp.addSecs(1800) : timestamp;
    largeSource
        << "BIG,"
        << barTimestamp.toString("yyyy-MM-dd HH:mm:ss+00:00").toStdString()
        << ',' << open << ',' << open + 2 << ',' << open - 1 << ',' << open + 1
        << ',' << 1'000 + index << ",ohlcv-1h\n";
    timestamp = timestamp.addSecs(3'600);
  }
  largeSource.close();
  std::ofstream partialDaySource{root_ / "Source" / "GAP.csv"};
  partialDaySource
      << "symbol,ts,open,high,low,close,volume,schemaName\n"
         "GAP,2024-01-01 23:00:00+00:00,100,102,99,101,1200,ohlcv-1h\n"
         "GAP,2024-01-02 01:00:00+00:00,101,104,100,103,2300,ohlcv-1h\n"
         "GAP,2024-01-02 03:00:00+00:00,103,105,102,104,3400,ohlcv-1h\n"
         "GAP,2024-01-03 02:00:00+00:00,104,106,103,105,4500,ohlcv-1h\n";
  partialDaySource.close();
  auto built = bte::data::buildReleaseSnapshot({
      .sourceDirectory = root_ / "Source",
      .storeDirectory = root_ / "Data",
      .symbols = {"BIG", "GAP", "SYN"},
      .rowsPerSegment = 100,
      .calendarHash = std::string(64, 'a'),
      .splitManifestHash = std::string(64, 'b'),
  });
  QVERIFY2(built.ok(), built.error().message.c_str());
  snapshotId_ = built.value().snapshotId;
  const auto run = [this, &built](const std::int64_t quantity) {
    return bte::bindings::runPersistedBacktestConfiguration(
        {.symbol = "SYN",
         .schema = "ohlcv-1h",
         .startDate = QDate{2024, 1, 1},
         .endDate = QDate{2024, 1, 2},
         .initialCapital = 2'000,
         .quantityShares = quantity,
         .selectableStrategy = {},
         .snapshotId = {}},
        {.resultStore = root_ / "Store",
         .dataStore = root_ / "Data",
         .snapshotId = built.value().snapshotId,
         .strategyHash = std::string(64, 'c')});
  };
  auto first = run(10);
  QVERIFY2(first.ok(), first.error().message.c_str());
  auto second = run(5);
  QVERIFY2(second.ok(), second.error().message.c_str());
  firstResultId_ = first.value().resultId;
  secondResultId_ = second.value().resultId;
  auto large = bte::bindings::runPersistedBacktestConfiguration(
      {.symbol = "BIG",
       .schema = "ohlcv-1h",
       .startDate = QDate{2024, 1, 1},
       .endDate = QDate{2024, 1, 22},
       .initialCapital = 1'000'000,
       .quantityShares = 1,
       .selectableStrategy = {},
       .snapshotId = {}},
      {.resultStore = root_ / "Store",
       .dataStore = root_ / "Data",
       .snapshotId = built.value().snapshotId,
       .strategyHash = std::string(64, 'c')});
  QVERIFY2(large.ok(), large.error().message.c_str());
  largeResultId_ = large.value().resultId;
  const auto partialDayPlan = bte::strategy::SelectableStrategyPlan{
      .buy = {.logic = bte::strategy::ConditionLogic::all,
              .conditions = {{.source =
                                  bte::strategy::ConditionSource::barField,
                              .comparison = bte::strategy::Comparison::lessThan,
                              .threshold = 102.0}}},
      .sell = {
          .logic = bte::strategy::ConditionLogic::all,
          .conditions = {{.source = bte::strategy::ConditionSource::barField,
                          .comparison = bte::strategy::Comparison::greaterThan,
                          .threshold = 103.0}}}};
  auto partialDay = bte::bindings::runPersistedBacktestConfiguration(
      {.symbol = "GAP",
       .schema = "ohlcv-1h",
       .startDate = QDate{2024, 1, 1},
       .endDate = QDate{2024, 1, 3},
       .initialCapital = 1'000'000,
       .quantityShares = 1,
       .selectableStrategy = partialDayPlan,
       .snapshotId = {}},
      {.resultStore = root_ / "Store",
       .dataStore = root_ / "Data",
       .snapshotId = built.value().snapshotId,
       .strategyHash = std::string(64, 'c')});
  QVERIFY2(partialDay.ok(), partialDay.error().message.c_str());
  partialDayResultId_ = partialDay.value().resultId;
  const auto multiFillPlan = bte::strategy::SelectableStrategyPlan{
      .buy = {.logic = bte::strategy::ConditionLogic::all,
              .conditions = {{.source =
                                  bte::strategy::ConditionSource::barField,
                              .comparison = bte::strategy::Comparison::lessThan,
                              .threshold = 103.0}}},
      .sell = {
          .logic = bte::strategy::ConditionLogic::all,
          .conditions = {{.source = bte::strategy::ConditionSource::barField,
                          .comparison = bte::strategy::Comparison::greaterThan,
                          .threshold = 104.0}}}};
  auto multiDayMultiFill = bte::bindings::runPersistedBacktestConfiguration(
      {.symbol = "BIG",
       .schema = "ohlcv-1h",
       .startDate = QDate{2024, 1, 1},
       .endDate = QDate{2024, 1, 22},
       .initialCapital = 1'000'000,
       .quantityShares = 1,
       .selectableStrategy = multiFillPlan,
       .snapshotId = {}},
      {.resultStore = root_ / "Store",
       .dataStore = root_ / "Data",
       .snapshotId = built.value().snapshotId,
       .strategyHash = std::string(64, 'c')});
  QVERIFY2(multiDayMultiFill.ok(), multiDayMultiFill.error().message.c_str());
  multiDayMultiFillResultId_ = multiDayMultiFill.value().resultId;

  auto reader = bte::data::ReleaseSnapshotReader::open(
      root_ / "Data", built.value().snapshotId);
  QVERIFY2(reader.ok(), reader.error().message.c_str());
  auto selected = reader.value()->select({
      .symbols = {"SYN"},
      .range = {.start =
                    bte::core::time::parseIso8601("2024-01-01 23:00:00+00:00")
                        .value(),
                .end =
                    bte::core::time::parseIso8601("2024-01-02 02:00:00+00:00")
                        .value()},
      .timeframe = "ohlcv-1h",
  });
  QVERIFY2(selected.ok(), selected.error().message.c_str());
  auto store = bte::results::ResultStore::open(root_ / "Store", root_ / "Data");
  QVERIFY2(store.ok(), store.error().message.c_str());
  for (const auto &resultId :
       {firstResultId_, secondResultId_, largeResultId_, partialDayResultId_,
        multiDayMultiFillResultId_}) {
    const auto published = store.value()->publishDraft(resultId);
    QVERIFY2(published.ok(), published.error().message.c_str());
  }
  const auto descriptor = bte::results::RunDescriptor{
      .universe = {"SYN"},
      .range = {.start =
                    bte::core::time::parseIso8601("2024-01-01 23:00:00+00:00")
                        .value(),
                .end =
                    bte::core::time::parseIso8601("2024-01-02 02:00:00+00:00")
                        .value()},
      .initialCapitalMicrodollars = 2'000'000'000,
      .strategyId = "ui-state-fixture",
      .strategyHash = std::string(64, 'c'),
      .dataSelection = selected.value().identity,
  };
  auto emptyWriter = store.value()->begin(descriptor);
  QVERIFY2(emptyWriter.ok(), emptyWriter.error().message.c_str());
  auto empty = emptyWriter.value()->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 2'000'000'000, .pnlMicrodollars = 0});
  QVERIFY2(empty.ok(), empty.error().message.c_str());
  emptyResultId_ = empty.value().resultId;

  auto terminalWriter = store.value()->begin(descriptor);
  QVERIFY2(terminalWriter.ok(), terminalWriter.error().message.c_str());
  QVERIFY(terminalWriter.value()
              ->append({{.sequence = 0,
                         .timestamp = descriptor.range.start,
                         .symbol = "SYN",
                         .family = bte::results::RecordFamily::portfolio,
                         .cashMicrodollars = 2'000'000'000,
                         .marketValueMicrodollars = 0,
                         .equityMicrodollars = 2'000'000'000,
                         .pnlMicrodollars = 0,
                         .positionShares = 0}})
              .ok());
  auto terminal = terminalWriter.value()->finalizeAndPromote(
      bte::results::RunStatus::failed, {}, "intentional UI fixture stop");
  QVERIFY2(terminal.ok(), terminal.error().message.c_str());
  terminalResultId_ = terminal.value().resultId;

  std::ofstream unavailable{root_ / "Store" / "Results" /
                            (unavailableResultId_ + ".bteresult")};
  unavailable << "corrupt";
}

void ResultReplayTabTest::externalOpenDefersCatalogRefreshUntilOpenCompletes() {
  const auto resultRoot = root_ / "DeferredStore";
  bte::frontend::ReplayTab tab{resultRoot, root_ / "Data"};
  auto *selector = tab.findChild<QComboBox *>("replayResultCombo");
  auto *status = tab.findChild<QLabel *>("replayResultStatusLabel");
  QVERIFY(selector != nullptr);
  QVERIFY(status != nullptr);
  tab.openResult(QString{});
  QVERIFY(bte::test::waitUntil(
      [&] { return status->text() == "No saved Backtest results"; }));

  const auto run = bte::bindings::runPersistedBacktestConfiguration(
      {.symbol = "SYN",
       .schema = "ohlcv-1h",
       .startDate = QDate{2024, 1, 1},
       .endDate = QDate{2024, 1, 2},
       .initialCapital = 2'000,
       .quantityShares = 1,
       .selectableStrategy = {},
       .snapshotId = {}},
      {.resultStore = resultRoot,
       .dataStore = root_ / "Data",
       .snapshotId = snapshotId_,
       .strategyHash = std::string(64, 'c')});
  QVERIFY2(run.ok(), run.error().message.c_str());
  auto store = bte::results::ResultStore::open(resultRoot, root_ / "Data");
  QVERIFY2(store.ok(), store.error().message.c_str());
  const auto published = store.value()->publishDraft(run.value().resultId);
  QVERIFY2(published.ok(), published.error().message.c_str());

  const auto catalogRequestsBeforeOpen =
      bte::bindings::testing::resultCatalogRequestCount();
  bte::bindings::testing::blockNextResultOpenUntilCancelled();
  tab.openResult(QString::fromStdString(run.value().resultId));
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds{5};
  while (!bte::bindings::testing::resultOpenWorkerStarted() &&
         std::chrono::steady_clock::now() < deadline) {
    std::this_thread::yield();
  }
  QVERIFY(bte::bindings::testing::resultOpenWorkerStarted());
  tab.show();
  QCOMPARE(bte::bindings::testing::resultCatalogRequestCount(),
           catalogRequestsBeforeOpen);
  QCOMPARE(selector->findData(QString::fromStdString(run.value().resultId)),
           -1);

  bte::bindings::testing::clearResultReplayRequestHooks();
  tab.openResult(QString::fromStdString(run.value().resultId));
  QVERIFY(bte::test::waitUntil([&] {
    return status->text().startsWith("Result ") &&
           selector->findData(QString::fromStdString(run.value().resultId)) >=
               0;
  }));
}

void ResultReplayTabTest::trashedActiveResultStopsReplayAndClearsSelection() {
  bte::frontend::ReplayTab tab{root_ / "Store", root_ / "Data"};
  auto *selector = tab.findChild<QComboBox *>("replayResultCombo");
  auto *status = tab.findChild<QLabel *>("replayResultStatusLabel");
  QVERIFY(selector != nullptr);
  QVERIFY(status != nullptr);
  const auto resultId = QString::fromStdString(firstResultId_);
  QVERIFY(bte::test::waitUntil(
      [&] { return (selector->findText(resultId) >= 0); }));
  tab.openResult(resultId);
  QVERIFY(bte::test::waitUntil(
      [&] { return (status->text().startsWith("Result ")); }));
  tab.closeResultIfId("other-result");
  QCOMPARE(selector->currentText(), resultId);
  tab.closeResultIfId(resultId);
  QCOMPARE(status->text(), QString{"Select a saved result"});
  QCOMPARE(selector->currentIndex(), -1);
  QVERIFY(selector->findText(resultId) < 0);
}

void ResultReplayTabTest::
    rapidSwitchRejectsStaleCompletionAndPresentsExactFirstFrame() {
  bte::frontend::ReplayTab tab{root_ / "Store", root_ / "Data"};
  auto *selector = tab.findChild<QComboBox *>("replayResultCombo");
  auto *status = tab.findChild<QLabel *>("replayResultStatusLabel");
  auto *chart = tab.findChild<bte::frontend::QtChartsCandlestickView *>(
      "replayCandlestickChartView");
  auto *cash = tab.findChild<QLabel *>("replayCashLabel");
  auto *position = tab.findChild<QLabel *>("replayPositionLabel");
  auto *seek = tab.findChild<QSlider *>("replaySeekSlider");
  auto *step = tab.findChild<QToolButton *>("replayStepForwardButton");
  auto *trades = tab.findChild<QTableWidget *>("replayTradeLogTable");
  QVERIFY(selector != nullptr);
  QVERIFY(status != nullptr);
  QVERIFY(chart != nullptr);
  QVERIFY(cash != nullptr);
  QVERIFY(position != nullptr);
  QVERIFY(seek != nullptr);
  QVERIFY(step != nullptr);
  QVERIFY(trades != nullptr);

  tab.openResult(QString::fromStdString(firstResultId_));
  tab.openResult(QString::fromStdString(secondResultId_));

  QVERIFY(bte::test::waitUntil([&] {
    return status->text().startsWith(
        QString{"Result %1"}.arg(QString::fromStdString(secondResultId_)));
  }));
  QCOMPARE(selector->currentText(), QString::fromStdString(secondResultId_));
  QCOMPARE(chart->candleCount(), 1U);
  QCOMPARE(chart->volumePointCount(), 1U);
  QCOMPARE(chart->markerCount(), 0U);
  QVERIFY(!cash->text().contains("--"));
  QCOMPARE(position->text(), QString{"Position: 0"});
  QCOMPARE(seek->minimum(), 0);
  QCOMPARE(seek->maximum(), 2);

  QTest::mouseClick(step, Qt::LeftButton);
  QCOMPARE(chart->candleCount(), 2U);
  QCOMPARE(chart->volumePointCount(), 2U);
  QCOMPARE(chart->markerCount(), 1U);
  QCOMPARE(trades->rowCount(), 1);
  QCOMPARE(position->text(), QString{"Position: 5"});
}

void ResultReplayTabTest::selectionWhilePlayingStopsPriorPlayback() {
  bte::frontend::ReplayTab tab{root_ / "Store", root_ / "Data"};
  auto *status = tab.findChild<QLabel *>("replayResultStatusLabel");
  auto *play = tab.findChild<QToolButton *>("replayPlayPauseButton");
  auto *timer = tab.findChild<QTimer *>("replayPlaybackTimer");
  auto *chart = tab.findChild<bte::frontend::QtChartsCandlestickView *>(
      "replayCandlestickChartView");
  auto *cash = tab.findChild<QLabel *>("replayCashLabel");
  auto *trades = tab.findChild<QTableWidget *>("replayTradeLogTable");
  QVERIFY(status != nullptr);
  QVERIFY(play != nullptr);
  QVERIFY(timer != nullptr);
  QVERIFY(chart != nullptr);
  QVERIFY(cash != nullptr);
  QVERIFY(trades != nullptr);
  tab.openResult(QString::fromStdString(firstResultId_));
  QVERIFY(bte::test::waitUntil(
      [&] { return status->text().startsWith("Result "); }));

  QTest::mouseClick(play, Qt::LeftButton);
  QVERIFY(timer->isActive());
  QVERIFY(bte::test::waitUntil([&] {
    return tab.findChild<QComboBox *>("replayResultCombo")
               ->findText(QString::fromStdString(unavailableResultId_)) >= 0;
  }));
  tab.openResult(QString::fromStdString(unavailableResultId_));

  QVERIFY(!timer->isActive());
  QCOMPARE(play->text(), QString{"Play"});
  QCOMPARE(chart->candleCount(), 0U);
  QCOMPARE(trades->rowCount(), 0);
  QCOMPARE(cash->text(), QString{"Cash: --"});

  tab.openResult(QString::fromStdString(secondResultId_));

  QCOMPARE(chart->candleCount(), 0U);
  QCOMPARE(trades->rowCount(), 0);
  QCOMPARE(cash->text(), QString{"Cash: --"});
  QVERIFY(bte::test::waitUntil([&] {
    return status->text().startsWith(
        QString{"Result %1"}.arg(QString::fromStdString(secondResultId_)));
  }));
}

void ResultReplayTabTest::timeframeChangeDuringOpenReplacesThePendingRequest() {
  bte::frontend::ReplayTab tab{root_ / "Store", root_ / "Data"};
  auto *status = tab.findChild<QLabel *>("replayResultStatusLabel");
  auto *timeframe = tab.findChild<QComboBox *>("replayResultTimeframeCombo");
  auto *seek = tab.findChild<QSlider *>("replaySeekSlider");
  QVERIFY(status != nullptr);
  QVERIFY(timeframe != nullptr);
  QVERIFY(seek != nullptr);

  bte::bindings::testing::blockNextResultOpenUntilCancelled();
  tab.openResult(QString::fromStdString(firstResultId_));
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds{5};
  while (!bte::bindings::testing::resultOpenWorkerStarted() &&
         std::chrono::steady_clock::now() < deadline) {
    std::this_thread::yield();
  }
  QVERIFY(bte::bindings::testing::resultOpenWorkerStarted());

  timeframe->setCurrentIndex(1);
  QVERIFY(bte::test::waitUntil([&] {
    return status->text().startsWith("Result ") && seek->maximum() == 1;
  }));
  bte::bindings::testing::clearResultReplayRequestHooks();
}

void ResultReplayTabTest::
    timeframeSwitchKeepsTheProgressivePrefixAndCurrentDate() {
  bte::frontend::ReplayTab tab{root_ / "Store", root_ / "Data"};
  auto *status = tab.findChild<QLabel *>("replayResultStatusLabel");
  auto *timeframe = tab.findChild<QComboBox *>("replayResultTimeframeCombo");
  auto *seek = tab.findChild<QSlider *>("replaySeekSlider");
  auto *chart = tab.findChild<bte::frontend::QtChartsCandlestickView *>(
      "replayCandlestickChartView");
  QVERIFY(status != nullptr);
  QVERIFY(timeframe != nullptr);
  QVERIFY(seek != nullptr);
  QVERIFY(chart != nullptr);

  tab.openResult(QString::fromStdString(largeResultId_));
  QVERIFY(bte::test::waitUntil([&] {
    return status->text().startsWith("Result ") && seek->maximum() == 519;
  }));
  seek->setValue(48);
  QCOMPARE(chart->candleCount(), 49U);
  QCOMPARE(chart->markerCount(), 1U);

  timeframe->setCurrentIndex(1);
  QVERIFY(bte::test::waitUntil([&] {
    return status->text().startsWith("Result ") && seek->maximum() == 21;
  }));
  QCOMPARE(seek->value(), 2);
  QCOMPARE(chart->candleCount(), 3U);
  QCOMPARE(chart->markerCount(), 1U);

  timeframe->setCurrentIndex(0);
  QVERIFY(bte::test::waitUntil([&] {
    return status->text().startsWith("Result ") && seek->maximum() == 519;
  }));
  QCOMPARE(seek->value(), 48);
  QCOMPARE(chart->candleCount(), 49U);
  QCOMPARE(chart->markerCount(), 1U);

  timeframe->setCurrentIndex(1);
  QVERIFY(bte::test::waitUntil([&] { return seek->maximum() == 21; }));
  QCOMPARE(seek->value(), 2);
  timeframe->setCurrentIndex(0);
  QVERIFY(bte::test::waitUntil([&] { return seek->maximum() == 519; }));
  QCOMPARE(seek->value(), 48);
  QCOMPARE(chart->candleCount(), 49U);

  seek->setValue(0);
  timeframe->setCurrentIndex(1);
  QVERIFY(bte::test::waitUntil([&] { return seek->maximum() == 21; }));
  QCOMPARE(seek->value(), 0);
  timeframe->setCurrentIndex(0);
  QVERIFY(bte::test::waitUntil([&] { return seek->maximum() == 519; }));
  QCOMPARE(seek->value(), 0);

  seek->setValue(519);
  timeframe->setCurrentIndex(1);
  QVERIFY(bte::test::waitUntil([&] { return seek->maximum() == 21; }));
  QCOMPARE(seek->value(), 21);
  timeframe->setCurrentIndex(0);
  QVERIFY(bte::test::waitUntil([&] { return seek->maximum() == 519; }));
  QCOMPARE(seek->value(), 504);
  QCOMPARE(chart->candleCount(), 505U);
}

void ResultReplayTabTest::collapsedSetupShowsActiveSourceAndOpenFailure() {
  bte::frontend::ReplayTab tab{root_ / "Store", root_ / "Data"};
  auto *setup = tab.findChild<QGroupBox *>("replaySetupBox");
  auto *active = tab.findChild<QLabel *>("replayActiveSourceLabel");
  auto *status = tab.findChild<QLabel *>("replayResultStatusLabel");
  auto *symbol = tab.findChild<QComboBox *>("replaySymbolCombo");
  QVERIFY(setup && active && status && symbol);
  QVERIFY(setup->isHidden());
  QVERIFY(active->text().contains("saved result"));
  QVERIFY(!symbol->isVisible());
  tab.openResult(QString::fromStdString(firstResultId_));
  QVERIFY(bte::test::waitUntil([&] {
    return active->text().contains(QString::fromStdString(firstResultId_)) &&
           active->text().contains("Hourly") &&
           status->text().startsWith("Result ");
  }));
  tab.openResult(QString(32, '0'));
  QVERIFY(bte::test::waitUntil(
      [&] { return active->text().contains("Cannot open result"); }));
  QVERIFY(setup->isHidden());
}

void ResultReplayTabTest::catalogWorkerExceptionCompletesAndCanRetry() {
  bte::bindings::ResultReplayRequests requests{root_ / "Store", root_ / "Data"};
  bte::bindings::testing::throwNextReplayCatalogRequest();
  std::optional<bte::bindings::ResultReplayRequests::CatalogResult> result;
  requests.requestCatalog(
      [&result](auto value) { result.emplace(std::move(value)); });
  QVERIFY(bte::test::waitUntil([&] { return result.has_value(); }));
  QVERIFY(!result->ok());
  QCOMPARE(result->error().code, bte::core::ErrorCode::internal);
  result.reset();
  requests.requestCatalog(
      [&result](auto value) { result.emplace(std::move(value)); });
  QVERIFY(bte::test::waitUntil([&] { return result.has_value(); }));
  QVERIFY(result->ok());
}

void ResultReplayTabTest::timeframeSwitchKeepsPartialUtcDayAndReachedPrefix() {
  bte::frontend::ReplayTab tab{root_ / "Store", root_ / "Data"};
  auto *status = tab.findChild<QLabel *>("replayResultStatusLabel");
  auto *timeframe = tab.findChild<QComboBox *>("replayResultTimeframeCombo");
  auto *seek = tab.findChild<QSlider *>("replaySeekSlider");
  auto *chart = tab.findChild<bte::frontend::QtChartsCandlestickView *>(
      "replayCandlestickChartView");
  auto *tradeLog = tab.findChild<QTableWidget *>("replayTradeLogTable");
  auto *barIndex = tab.findChild<QLabel *>("replayBarIndexLabel");
  QVERIFY(status != nullptr);
  QVERIFY(timeframe != nullptr);
  QVERIFY(seek != nullptr);
  QVERIFY(chart != nullptr);
  QVERIFY(tradeLog != nullptr);
  QVERIFY(barIndex != nullptr);

  tab.openResult(QString::fromStdString(partialDayResultId_));
  QVERIFY2(bte::test::waitUntil([&] {
             return status->text().startsWith("Result ") &&
                    seek->maximum() == 3;
           }),
           qPrintable(status->text()));

  seek->setValue(0);
  timeframe->setCurrentIndex(1);
  QVERIFY(bte::test::waitUntil([&] {
    return status->text().startsWith("Result ") && seek->maximum() == 2;
  }));
  QCOMPARE(seek->value(), 0);
  QCOMPARE(barIndex->text(), QString{"Bar: 1/3"});
  QCOMPARE(chart->candleCount(), 1U);
  QCOMPARE(chart->markerCount(), 0U);
  QCOMPARE(tradeLog->rowCount(), 0);
  timeframe->setCurrentIndex(0);
  QVERIFY(bte::test::waitUntil([&] {
    return status->text().startsWith("Result ") && seek->maximum() == 3;
  }));
  QCOMPARE(seek->value(), 0);
  QCOMPARE(chart->candleCount(), 1U);
  QCOMPARE(chart->markerCount(), 0U);

  seek->setValue(1);
  QCOMPARE(chart->candleCount(), 2U);
  timeframe->setCurrentIndex(1);
  QVERIFY(bte::test::waitUntil([&] {
    return status->text().startsWith("Result ") && seek->maximum() == 2;
  }));
  QCOMPARE(seek->value(), 1);
  QCOMPARE(barIndex->text(), QString{"Bar: 2/3"});
  QCOMPARE(chart->candleCount(), 2U);
  QCOMPARE(chart->markerCount(), 1U);
  QCOMPARE(tradeLog->rowCount(), 1);
  QVERIFY(tradeLog->item(0, 0) != nullptr);
  QVERIFY(tradeLog->item(0, 0)->text().startsWith("2024-01-02T01:00:00"));

  for (auto switchCount = 0; switchCount < 2; ++switchCount) {
    timeframe->setCurrentIndex(0);
    QVERIFY(bte::test::waitUntil([&] {
      return status->text().startsWith("Result ") && seek->maximum() == 3;
    }));
    QCOMPARE(seek->value(), 1);
    QCOMPARE(chart->candleCount(), 2U);
    QCOMPARE(chart->markerCount(), 1U);
    QCOMPARE(tradeLog->rowCount(), 1);

    timeframe->setCurrentIndex(1);
    QVERIFY(bte::test::waitUntil([&] {
      return status->text().startsWith("Result ") && seek->maximum() == 2;
    }));
    QCOMPARE(seek->value(), 1);
    QCOMPARE(chart->candleCount(), 2U);
    QCOMPARE(chart->markerCount(), 1U);
  }

  timeframe->setCurrentIndex(0);
  QVERIFY(bte::test::waitUntil([&] {
    return status->text().startsWith("Result ") && seek->maximum() == 3;
  }));
  seek->setValue(3);
  QCOMPARE(chart->candleCount(), 4U);
  timeframe->setCurrentIndex(1);
  QVERIFY(bte::test::waitUntil([&] {
    return status->text().startsWith("Result ") && seek->maximum() == 2;
  }));
  QCOMPARE(seek->value(), 2);
  QCOMPARE(barIndex->text(), QString{"Bar: 3/3"});
  QCOMPARE(chart->candleCount(), 3U);
  timeframe->setCurrentIndex(0);
  QVERIFY(bte::test::waitUntil([&] {
    return status->text().startsWith("Result ") && seek->maximum() == 3;
  }));
  QCOMPARE(seek->value(), 3);
  QCOMPARE(chart->candleCount(), 4U);
  QCOMPARE(chart->markerCount(), 2U);
  QCOMPARE(tradeLog->rowCount(), 2);
  QVERIFY(tradeLog->item(1, 0) != nullptr);
  QVERIFY(tradeLog->item(1, 0)->text().startsWith("2024-01-03T02:00:00"));
}

void ResultReplayTabTest::
    restoreCursorUsesNearestPriorFrameWhenUtcDateIsMissing() {
  const auto firstTimestamp =
      bte::core::time::parseIso8601("2024-01-01 00:00:00+00:00");
  const auto laterTimestamp =
      bte::core::time::parseIso8601("2024-01-03 00:00:00+00:00");
  const auto missingDateAnchor =
      bte::core::time::parseIso8601("2024-01-02 12:00:00+00:00");
  const auto beforeTimelineAnchor =
      bte::core::time::parseIso8601("2023-12-31 12:00:00+00:00");
  const auto afterTimelineAnchor =
      bte::core::time::parseIso8601("2024-01-04 12:00:00+00:00");
  QVERIFY(firstTimestamp.ok());
  QVERIFY(laterTimestamp.ok());
  QVERIFY(missingDateAnchor.ok());
  QVERIFY(beforeTimelineAnchor.ok());
  QVERIFY(afterTimelineAnchor.ok());

  const auto makeFrame = [](const bte::core::Timestamp timestamp) {
    auto frame = bte::bindings::ResultReplayFrame{};
    frame.candle.ts = timestamp;
    return frame;
  };
  const std::array timeline{makeFrame(firstTimestamp.value()),
                            makeFrame(laterTimestamp.value())};
  const auto prior = bte::frontend::detail::replayCursorPosition(
      timeline, missingDateAnchor.value());
  QVERIFY(prior.has_value());
  QCOMPARE(*prior, 0U);

  const auto noPrior = bte::frontend::detail::replayCursorPosition(
      timeline, beforeTimelineAnchor.value());
  QVERIFY(!noPrior.has_value());

  const auto lastPrior = bte::frontend::detail::replayCursorPosition(
      timeline, afterTimelineAnchor.value());
  QVERIFY(lastPrior.has_value());
  QCOMPARE(*lastPrior, 1U);
}

void ResultReplayTabTest::resultControlsAndPersistedFillDetailsAreAccessible() {
  bte::frontend::ReplayTab tab{root_ / "Store", root_ / "Data"};
  const auto widgets = tab.findChildren<QWidget *>();
  for (const auto *widget : widgets) {
    if (widget->objectName().startsWith("replay")) {
      QVERIFY2(!widget->accessibleName().isEmpty(),
               qPrintable(widget->objectName()));
    }
  }

  const auto verifyAccessibleLabels = [&tab]() {
    for (const auto *name :
         {"replayResultStatusLabel", "replayCashLabel", "replayPositionLabel",
          "replayMarketValueLabel", "replayEquityLabel", "replayPnlLabel",
          "replayLastPriceLabel", "replayBarIndexLabel"}) {
      auto *label = tab.findChild<QLabel *>(name);
      QVERIFY(label != nullptr);
      auto *accessible = QAccessible::queryAccessibleInterface(label);
      QVERIFY(accessible != nullptr);
      QCOMPARE(accessible->text(QAccessible::Name), label->text());
      QCOMPARE(label->accessibleName(), label->text());
    }
  };
  verifyAccessibleLabels();

  auto *status = tab.findChild<QLabel *>("replayResultStatusLabel");
  auto *step = tab.findChild<QToolButton *>("replayStepForwardButton");
  auto *seek = tab.findChild<QSlider *>("replaySeekSlider");
  auto *trades = tab.findChild<QTableWidget *>("replayTradeLogTable");
  QVERIFY(status != nullptr);
  QVERIFY(step != nullptr);
  QVERIFY(trades != nullptr);
  QVERIFY(seek != nullptr);
  const auto resultId = QString::fromStdString(secondResultId_);
  tab.openResult(resultId);
  verifyAccessibleLabels();
  QVERIFY(bte::test::waitUntil(
      [&] { return status->text().startsWith("Result "); }));
  verifyAccessibleLabels();
  QTest::mouseClick(step, Qt::LeftButton);
  verifyAccessibleLabels();
  QCOMPARE(trades->rowCount(), 1);
  const auto fillDescription =
      trades->item(0, 0)->data(Qt::AccessibleDescriptionRole).toString();
  QVERIFY(fillDescription.contains("Buy fill"));
  QVERIFY(fillDescription.contains("5 shares"));
  QVERIFY(fillDescription.contains(trades->item(0, 2)->text()));
  seek->setValue(seek->maximum());
  verifyAccessibleLabels();
  seek->setValue(seek->minimum());
  verifyAccessibleLabels();
  auto *rangeStart = tab.findChild<QDateEdit *>("replayRangeStart");
  auto *rangeEnd = tab.findChild<QDateEdit *>("replayRangeEnd");
  QVERIFY(rangeStart != nullptr);
  QVERIFY(rangeEnd != nullptr);
  QCOMPARE(rangeStart->date(), QDate(2024, 1, 1));
  QCOMPARE(rangeEnd->date(), QDate(2024, 1, 2));
  rangeStart->setDate(QDate(2024, 1, 2));
  QCOMPARE(seek->minimum(), 1);
  QCOMPARE(seek->maximum(), 2);
  QCOMPARE(seek->value(), 1);
  QTest::mouseClick(step, Qt::LeftButton);
  QCOMPARE(seek->value(), 2);
  QVERIFY(!step->isEnabled());
  tab.closeResultIfId(resultId);
  rangeStart->dateChanged(rangeStart->date());
  QCOMPARE(status->text(), QString{"Select a saved result"});
  QCOMPARE(tab.findChild<QLabel *>("replayCashLabel")->text(),
           QString{"Cash: --"});
  verifyAccessibleLabels();
  tab.openResult("missing-accessibility-result");
  verifyAccessibleLabels();
  QVERIFY(bte::test::waitUntil(
      [&] { return status->text().startsWith("Cannot open result"); }));
  verifyAccessibleLabels();
}

void ResultReplayTabTest::
    successfulResultStatusRemainsVisibleWhenSetupIsCollapsed() {
  bte::frontend::ReplayTab tab{root_ / "Store", root_ / "Data"};
  tab.resize(1024, 768);
  auto *setup = tab.findChild<QWidget *>("replaySetupBox");
  auto *context = tab.findChild<QLabel *>("replayModeSourceLabel");
  auto *status = tab.findChild<QLabel *>("replayResultStatusLabel");
  QVERIFY(setup != nullptr);
  QVERIFY(context != nullptr);
  QVERIFY(status != nullptr);
  tab.show();
  QVERIFY(QTest::qWaitForWindowExposed(&tab));
  QVERIFY(setup->isHidden());

  const auto resultId = QString::fromStdString(firstResultId_);
  tab.openResult(resultId);
  QVERIFY(bte::test::waitUntil(
      [&] { return status->text().startsWith("Result "); }));
  QVERIFY(setup->isHidden());
  QVERIFY(context->isVisible());
  QVERIFY(status->isVisible());
  QVERIFY(context->text().contains("Result replay"));
  QVERIFY(context->text().contains(resultId));
}

void ResultReplayTabTest::
    dailyMarkersAnchorToTheirCandleAndKeepActualFillTime() {
  bte::frontend::ReplayTab tab{root_ / "Store", root_ / "Data"};
  tab.resize(1440, 900);
  tab.show();
  QVERIFY(QTest::qWaitForWindowExposed(&tab));
  auto *timeframe = tab.findChild<QComboBox *>("replayResultTimeframeCombo");
  auto *status = tab.findChild<QLabel *>("replayResultStatusLabel");
  auto *chart = tab.findChild<bte::frontend::QtChartsCandlestickView *>(
      "replayCandlestickChartView");
  auto *trades = tab.findChild<QTableWidget *>("replayTradeLogTable");
  QVERIFY(timeframe != nullptr);
  QVERIFY(status != nullptr);
  QVERIFY(chart != nullptr);
  QVERIFY(trades != nullptr);
  timeframe->setCurrentIndex(1);
  tab.openResult(QString::fromStdString(largeResultId_));
  QVERIFY(bte::test::waitUntil(
      [&] { return status->text().startsWith("Result "); }));
  QCOMPARE(chart->candleCount(), 1U);
  QCOMPARE(chart->markerCount(), 1U);
  QCOMPARE(trades->rowCount(), 1);
  QCOMPARE(trades->item(0, 0)->text(), QString("2024-01-01T01:00:00Z"));
  const auto *viewport = chart->findChild<QChartView *>("replayChartView");
  QVERIFY(viewport != nullptr);
  auto *buy =
      viewport->chart()->findChild<QScatterSeries *>("replayBuyMarkers");
  QVERIFY(buy != nullptr);
  QCOMPARE(buy->points().front().x(), 0.0);
  auto glyphCount = 0;
  auto leaderCount = 0;
  const auto anchor = viewport->chart()->mapToScene(
      viewport->chart()->mapToPosition(QPointF(0.0, 99.0), buy));
  QPointF glyphCenter;
  for (const auto *item : viewport->scene()->items()) {
    if (item->data(0).toString() == "replayTradeGlyph") {
      ++glyphCount;
      QVERIFY(item->toolTip().contains("2024-01-01T01:00:00Z"));
      QVERIFY(item->isVisible());
      glyphCenter = item->sceneBoundingRect().center();
    } else if (item->data(0).toString() == "replayTradeLeader") {
      const auto *leader = qgraphicsitem_cast<const QGraphicsLineItem *>(item);
      QVERIFY(leader != nullptr);
      ++leaderCount;
      const auto leaderAnchor =
          viewport->chart()->mapToScene(leader->line().p1());
      const QLineF anchorDelta{leaderAnchor, anchor};
      QVERIFY(anchorDelta.length() < 0.01);
    }
  }
  QCOMPARE(glyphCount, 1);
  QCOMPARE(leaderCount, 1);
  QVERIFY(std::abs(glyphCenter.x() - anchor.x()) <= 1.0);
  QVERIFY(glyphCenter.y() >= anchor.y() + 8.0);
}

void ResultReplayTabTest::resultKeyboardShortcutsRestartAndSpeedMapping() {
  QWidget host;
  QVBoxLayout layout{&host};
  QPushButton before{"Before", &host};
  QPushButton after{"After", &host};
  bte::frontend::ReplayTab tab{root_ / "Store", root_ / "Data", &host};
  layout.addWidget(&before);
  layout.addWidget(&tab);
  layout.addWidget(&after);
  QWidget::setTabOrder(&before, &tab);
  QWidget::setTabOrder(&tab, &after);
  auto *status = tab.findChild<QLabel *>("replayResultStatusLabel");
  auto *seek = tab.findChild<QSlider *>("replaySeekSlider");
  auto *speed = tab.findChild<QComboBox *>("replaySpeedCombo");
  auto *timer = tab.findChild<QTimer *>("replayPlaybackTimer");
  auto *play = tab.findChild<QToolButton *>("replayPlayPauseButton");
  QVERIFY(status != nullptr);
  QVERIFY(seek != nullptr);
  QVERIFY(speed != nullptr);
  QVERIFY(timer != nullptr);
  QVERIFY(play != nullptr);
  host.resize(1440, 900);
  host.show();
  host.activateWindow();
  QVERIFY(QTest::qWaitForWindowExposed(&host));
  before.setFocus();
  QTest::keyClick(&before, Qt::Key_Tab);
  QCOMPARE(QApplication::focusWidget(), static_cast<QWidget *>(&tab));
  QVERIFY(tab.hasFocus());
  tab.openResult(QString::fromStdString(firstResultId_));
  QVERIFY(bte::test::waitUntil([&] {
    return status->text().startsWith("Result ") && seek->maximum() == 2;
  }));

  QTest::keyClick(QApplication::focusWidget(), Qt::Key_Right);
  QCOMPARE(seek->value(), 1);
  QTest::keyClick(QApplication::focusWidget(), Qt::Key_Left);
  QCOMPARE(seek->value(), 0);

  speed->setCurrentText("5x");
  QCOMPARE(timer->interval(), 200);
  speed->setCurrentText("10x");
  QCOMPARE(timer->interval(), 100);
  speed->setCurrentText("max");
  QCOMPARE(timer->interval(), 0);
  speed->setCurrentText("1x");
  QCOMPARE(timer->interval(), 1000);

  QTest::keyClick(QApplication::focusWidget(), Qt::Key_Space);
  QCOMPARE(seek->value(), 1);
  QVERIFY(timer->isActive());
  QTest::keyClick(QApplication::focusWidget(), Qt::Key_Space);
  QVERIFY(!timer->isActive());
  seek->setValue(2);
  QTest::keyClick(QApplication::focusWidget(), Qt::Key_Space);
  QCOMPARE(seek->value(), 1);
  QVERIFY(timer->isActive());
  QTest::keyClick(QApplication::focusWidget(), Qt::Key_Space);
  QCOMPARE(play->text(), QString{"Play"});
  QVERIFY(!timer->isActive());
}

void ResultReplayTabTest::replayStepShortcutsYieldToFocusedControls() {
  bte::frontend::ReplayTab tab{root_ / "Store", root_ / "Data"};
  auto *status = tab.findChild<QLabel *>("replayResultStatusLabel");
  auto *seek = tab.findChild<QSlider *>("replaySeekSlider");
  auto *trades = tab.findChild<QTableWidget *>("replayTradeLogTable");
  QVERIFY(status && seek && trades);
  tab.resize(1440, 900);
  tab.show();
  QVERIFY(QTest::qWaitForWindowExposed(&tab));
  tab.openResult(QString::fromStdString(multiDayMultiFillResultId_));
  QVERIFY(bte::test::waitUntil([&] {
    return status->text().startsWith("Result ") && seek->maximum() == 519;
  }));

  seek->setValue(12);
  trades->setFocus();
  QTest::keyClick(trades, Qt::Key_Left);
  QCOMPARE(seek->value(), 12);

  seek->setValue(12);
  trades->setFocus();
  QTest::keyClick(trades, Qt::Key_Right);
  QCOMPARE(seek->value(), 12);

  trades->setCurrentCell(0, 0);
  QTest::keyClick(trades, Qt::Key_Down);
  QCOMPARE(trades->currentRow(), 1);
}

void ResultReplayTabTest::
    resultControlsCoverEmptyTerminalUnavailableAndNavigationBoundaries() {
  bte::frontend::ReplayTab tab{root_ / "Store", root_ / "Data"};
  auto *selector = tab.findChild<QComboBox *>("replayResultCombo");
  auto *timeframe = tab.findChild<QComboBox *>("replayResultTimeframeCombo");
  auto *open = tab.findChild<QPushButton *>("replayOpenResultButton");
  auto *status = tab.findChild<QLabel *>("replayResultStatusLabel");
  auto *partial = tab.findChild<QLabel *>("replayPartialLabel");
  auto *seek = tab.findChild<QSlider *>("replaySeekSlider");
  auto *back = tab.findChild<QToolButton *>("replayStepBackButton");
  auto *step = tab.findChild<QToolButton *>("replayStepForwardButton");
  auto *play = tab.findChild<QToolButton *>("replayPlayPauseButton");
  QVERIFY(selector != nullptr);
  QVERIFY(timeframe != nullptr);
  QVERIFY(open != nullptr);
  QVERIFY(status != nullptr);
  QVERIFY(partial != nullptr);
  QVERIFY(seek != nullptr);
  QVERIFY(back != nullptr);
  QVERIFY(step != nullptr);
  QVERIFY(play != nullptr);
  QVERIFY(bte::test::waitUntil([&] {
    return selector->findText(QString::fromStdString(unavailableResultId_)) >=
           0;
  }));

  tab.openResult("   ");
  QCOMPARE(status->text(), QString{"Select a saved result"});
  selector->setCurrentText(QString::fromStdString(unavailableResultId_));
  QTest::mouseClick(open, Qt::LeftButton);
  QVERIFY(status->text().startsWith("Result unavailable"));

  tab.openResult(QString::fromStdString(emptyResultId_));
  QVERIFY(bte::test::waitUntil(
      [&] { return status->text() == QString{"Result is valid but empty"}; }));
  QCOMPARE(seek->maximum(), 0);
  auto *rangeStart = tab.findChild<QDateEdit *>("replayRangeStart");
  QVERIFY(rangeStart != nullptr);
  rangeStart->dateChanged(rangeStart->date());
  QCOMPARE(status->text(), QString{"Result is valid but empty"});
  QTest::mouseClick(play, Qt::LeftButton);
  QCOMPARE(play->text(), QString{"Play"});

  tab.openResult(QString::fromStdString(terminalResultId_));
  QVERIFY(bte::test::waitUntil(
      [&] { return status->text().contains("intentional UI fixture stop"); }));

  tab.openResult(QString::fromStdString(firstResultId_));
  QVERIFY(bte::test::waitUntil([&] {
    return status->text().startsWith("Result ") && seek->maximum() == 2;
  }));
  QTest::mouseClick(step, Qt::LeftButton);
  QTest::mouseClick(step, Qt::LeftButton);
  QTest::mouseClick(step, Qt::LeftButton);
  QTest::mouseClick(step, Qt::LeftButton);
  QTest::mouseClick(back, Qt::LeftButton);
  QCOMPARE(seek->value(), 1);
  QTest::mouseClick(back, Qt::LeftButton);
  QCOMPARE(seek->value(), 0);
  QVERIFY(!back->isEnabled());
  back->clicked();
  QCOMPARE(seek->value(), 0);
  seek->setValue(2);
  QCOMPARE(seek->value(), 2);
  QTest::mouseClick(play, Qt::LeftButton);
  QVERIFY(seek->value() >= 1);

  timeframe->setCurrentIndex(1);
  QVERIFY(bte::test::waitUntil([&] {
    return status->text().startsWith("Result ") && seek->maximum() == 1;
  }));
  QTest::mouseClick(play, Qt::LeftButton);
  QCOMPARE(seek->value(), 1);
  QCOMPARE(play->text(), QString{"Play"});
  QCOMPARE(partial->text(), QString{"Partial UTC day"});
  QVERIFY(partial->isHidden());
  const auto secondIndex =
      selector->findData(QString::fromStdString(secondResultId_));
  QVERIFY(secondIndex >= 0);
  selector->setCurrentIndex(secondIndex);
  QVERIFY(QMetaObject::invokeMethod(selector, "activated",
                                    Q_ARG(int, selector->currentIndex())));
  QVERIFY(bte::test::waitUntil([&] {
    return status->text().startsWith(
        QString{"Result %1"}.arg(QString::fromStdString(secondResultId_)));
  }));
}

void ResultReplayTabTest::catalogEmptyAndFailureStatesArePresented() {
  const auto emptyRoot = root_ / "EmptyCatalog";
  bte::frontend::ReplayTab empty{emptyRoot / "Store", root_ / "Data"};
  auto *emptyStatus = empty.findChild<QLabel *>("replayResultStatusLabel");
  QVERIFY(emptyStatus != nullptr);
  empty.openResult(QString{});
  QVERIFY(bte::test::waitUntil(
      [&] { return emptyStatus->text() == "No saved Backtest results"; }));

  const auto blocked = root_ / "BlockedCatalog";
  std::ofstream file{blocked};
  file << "not a directory";
  file.close();
  bte::frontend::ReplayTab failed{blocked, root_ / "Data"};
  auto *failedStatus = failed.findChild<QLabel *>("replayResultStatusLabel");
  QVERIFY(failedStatus != nullptr);
  failed.openResult(QString{});
  QVERIFY(bte::test::waitUntil([&] {
    return failedStatus->text().startsWith("Cannot load saved results");
  }));
}

void ResultReplayTabTest::configuredDefaultStoreUsesEnvironmentOverride() {
  const auto configured = root_ / "ConfiguredStore";
  const ScopedEnvironmentRestore restore{"BTE_RESULT_STORE"};
  QVERIFY(qputenv("BTE_RESULT_STORE", configured.string().c_str()));
  {
    bte::frontend::ReplayTab tab;
    auto *status = tab.findChild<QLabel *>("replayResultStatusLabel");
    QVERIFY(status != nullptr);
    tab.openResult(QString{});
    QVERIFY(bte::test::waitUntil(
        [&] { return status->text() == "No saved Backtest results"; }));
  }
}

void ResultReplayTabTest::tabOwnsRequestWorkerAndDestroysItWithPendingOpen() {
  auto tab = std::make_unique<bte::frontend::ReplayTab>(root_ / "Store",
                                                        root_ / "Data");
  auto *requestWorker = tab->findChild<QObject *>("resultReplayOpenRequests");
  QVERIFY(requestWorker != nullptr);
  const QPointer<QObject> requestWorkerGuard{requestWorker};

  tab->openResult(QString::fromStdString(firstResultId_));
  tab->openResult(QString::fromStdString(secondResultId_));
  tab.reset();

  QVERIFY(requestWorkerGuard.isNull());
}

void ResultReplayTabTest::
    maximumPlaybackBatchesFramesWithoutTruncatingReachedCandles() {
  bte::frontend::ReplayTab tab{root_ / "Store", root_ / "Data"};
  auto *status = tab.findChild<QLabel *>("replayResultStatusLabel");
  auto *seek = tab.findChild<QSlider *>("replaySeekSlider");
  auto *speed = tab.findChild<QComboBox *>("replaySpeedCombo");
  auto *play = tab.findChild<QToolButton *>("replayPlayPauseButton");
  auto *timer = tab.findChild<QTimer *>("replayPlaybackTimer");
  auto *chart = tab.findChild<bte::frontend::QtChartsCandlestickView *>(
      "replayCandlestickChartView");
  QVERIFY(status != nullptr);
  QVERIFY(seek != nullptr);
  QVERIFY(speed != nullptr);
  QVERIFY(play != nullptr);
  QVERIFY(timer != nullptr);
  QVERIFY(chart != nullptr);

  tab.openResult(QString::fromStdString(largeResultId_));
  QVERIFY(bte::test::waitUntil([&] {
    return status->text().startsWith("Result ") && seek->maximum() == 519;
  }));

  QCOMPARE(chart->candleCount(), 1U);
  QCOMPARE(chart->volumePointCount(), 1U);
  QCOMPARE(chart->markerCount(), 0U);
  seek->setValue(1);
  QCOMPARE(chart->candleCount(), 2U);
  QCOMPARE(chart->markerCount(), 1U);
  seek->setValue(0);
  QCOMPARE(chart->candleCount(), 1U);
  QCOMPARE(chart->markerCount(), 0U);

  seek->setValue(499);
  QCOMPARE(chart->candleCount(), 500U);
  QCOMPARE(chart->volumePointCount(), 500U);
  seek->setValue(500);
  QCOMPARE(chart->candleCount(), 501U);
  QCOMPARE(chart->volumePointCount(), 501U);
  seek->setValue(519);
  QCOMPARE(chart->candleCount(), 520U);
  QCOMPARE(chart->volumePointCount(), 520U);

  seek->setValue(0);
  speed->setCurrentText("max");
  QTest::mouseClick(play, Qt::LeftButton);
  timer->stop();
  const auto beforeBatch = seek->value();
  QVERIFY(QMetaObject::invokeMethod(timer, "timeout", Qt::DirectConnection));

  QCOMPARE(seek->value(), beforeBatch + 32);
  QCOMPARE(chart->candleCount(), 34U);
  QCOMPARE(chart->candleCount(), chart->volumePointCount());
  bool eventLoopResponsive = false;
  QTimer::singleShot(0, &tab, [&] { eventLoopResponsive = true; });
  QCoreApplication::processEvents();
  QVERIFY(eventLoopResponsive);
}

void ResultReplayTabTest::
    multiDaySelectableFillsAppearOnlyWhenPlaybackReachesTheirBars() {
  bte::frontend::ReplayTab tab{root_ / "Store", root_ / "Data"};
  tab.resize(1440, 900);
  tab.show();
  QVERIFY(QTest::qWaitForWindowExposed(&tab));
  auto *status = tab.findChild<QLabel *>("replayResultStatusLabel");
  auto *seek = tab.findChild<QSlider *>("replaySeekSlider");
  auto *speed = tab.findChild<QComboBox *>("replaySpeedCombo");
  auto *play = tab.findChild<QToolButton *>("replayPlayPauseButton");
  auto *timer = tab.findChild<QTimer *>("replayPlaybackTimer");
  auto *chart = tab.findChild<bte::frontend::QtChartsCandlestickView *>(
      "replayCandlestickChartView");
  auto *trades = tab.findChild<QTableWidget *>("replayTradeLogTable");
  QVERIFY(status != nullptr);
  QVERIFY(seek != nullptr);
  QVERIFY(speed != nullptr);
  QVERIFY(play != nullptr);
  QVERIFY(timer != nullptr);
  QVERIFY(chart != nullptr);
  QVERIFY(trades != nullptr);

  tab.openResult(QString::fromStdString(multiDayMultiFillResultId_));
  QVERIFY(bte::test::waitUntil([&] {
    return status->text().startsWith("Result ") && seek->maximum() == 519;
  }));
  QCOMPARE(chart->candleCount(), 1U);
  QCOMPARE(chart->markerCount(), 0U);
  QCOMPARE(trades->rowCount(), 0);

  seek->setValue(1);
  QCOMPARE(chart->candleCount(), 2U);
  QCOMPARE(chart->markerCount(), 1U);
  QCOMPARE(trades->rowCount(), 1);
  QCOMPARE(trades->item(0, 0)->text(), QString{"2024-01-01T01:00:00Z"});

  QSignalSpy insertedRows{trades->model(), &QAbstractItemModel::rowsInserted};
  QSignalSpy changedCells{trades->model(), &QAbstractItemModel::dataChanged};
  seek->setValue(12);
  QCOMPARE(insertedRows.size(), 1);
  QCOMPARE(changedCells.size(), 1);
  QCOMPARE(insertedRows.front().at(1).toInt(), 1);
  QCOMPARE(insertedRows.front().at(2).toInt(), 3);
  const auto changedFirst =
      qvariant_cast<QModelIndex>(changedCells.front().at(0));
  const auto changedLast =
      qvariant_cast<QModelIndex>(changedCells.front().at(1));
  QCOMPARE(changedFirst, trades->model()->index(1, 0));
  QCOMPARE(changedLast, trades->model()->index(3, 5));
  QCOMPARE(chart->candleCount(), 13U);
  QCOMPARE(chart->markerCount(), 4U);
  QCOMPARE(trades->rowCount(), 4);
  QCOMPARE(trades->item(3, 0)->text(), QString{"2024-01-01T12:00:00Z"});
  QVERIFY(!trades->item(3, 0)
               ->data(Qt::AccessibleDescriptionRole)
               .toString()
               .isEmpty());
  const auto *viewport = chart->findChild<QChartView *>("replayChartView");
  QVERIFY(viewport != nullptr);
  const auto *buy =
      viewport->chart()->findChild<QScatterSeries *>("replayBuyMarkers");
  const auto *sell =
      viewport->chart()->findChild<QScatterSeries *>("replaySellMarkers");
  QVERIFY(buy != nullptr);
  QVERIFY(sell != nullptr);
  QCOMPARE(buy->points().size(), 2);
  QCOMPARE(sell->points().size(), 2);
  QCOMPARE(buy->points().front().x(), 3'600'000.0);
  QCOMPARE(sell->points().front().x(), 18'000'000.0);

  seek->setValue(0);
  QCOMPARE(chart->candleCount(), 1U);
  QCOMPARE(chart->markerCount(), 0U);
  QCOMPARE(trades->rowCount(), 0);

  speed->setCurrentText("max");
  QTest::mouseClick(play, Qt::LeftButton);
  timer->stop();
  QVERIFY(QMetaObject::invokeMethod(timer, "timeout", Qt::DirectConnection));
  QCOMPARE(seek->value(), 33);
  QCOMPARE(chart->candleCount(), 34U);
  QCOMPARE(chart->markerCount(), 10U);
  QCOMPARE(trades->rowCount(), 10);

  auto *timeframe = tab.findChild<QComboBox *>("replayResultTimeframeCombo");
  QVERIFY(timeframe != nullptr);
  timeframe->setCurrentIndex(1);
  QVERIFY(bte::test::waitUntil([&] {
    return status->text().startsWith("Result ") && seek->maximum() == 21;
  }));
  seek->setValue(0);
  QCOMPARE(chart->candleCount(), 1U);
  QCOMPARE(chart->markerCount(), 7U);
  QCOMPARE(trades->rowCount(), 7);
  const std::array expectedTimes{
      QString{"2024-01-01T01:00:00Z"}, QString{"2024-01-01T05:00:00Z"},
      QString{"2024-01-01T08:00:00Z"}, QString{"2024-01-01T12:00:00Z"},
      QString{"2024-01-01T15:00:00Z"}, QString{"2024-01-01T19:00:00Z"},
      QString{"2024-01-01T22:00:00Z"}};
  for (auto row = 0; row < 7; ++row) {
    QCOMPARE(trades->item(row, 0)->text(),
             expectedTimes.at(static_cast<std::size_t>(row)));
    QCOMPARE(trades->item(row, 1)->text(),
             row % 2 == 0 ? QString{"Buy"} : QString{"Sell"});
    QCOMPARE(trades->item(row, 3)->text(), QString{"1"});
  }
  const auto *dailyViewport = chart->findChild<QChartView *>("replayChartView");
  QVERIFY(dailyViewport != nullptr);
  const auto *dailyBuy =
      dailyViewport->chart()->findChild<QScatterSeries *>("replayBuyMarkers");
  const auto *dailySell =
      dailyViewport->chart()->findChild<QScatterSeries *>("replaySellMarkers");
  QVERIFY(dailyBuy != nullptr);
  QVERIFY(dailySell != nullptr);
  QCOMPARE(dailyBuy->count(), 4);
  QCOMPARE(dailySell->count(), 3);
  for (const auto &point : dailyBuy->points()) {
    QCOMPARE(point, QPointF(0.0, 101.0101));
  }
  auto visibleBuyGlyphs = 0;
  auto cachedFutureBuyGlyphs = 0;
  for (const auto *item : dailyViewport->scene()->items()) {
    if (item->data(0).toString() == "replayTradeGlyph" &&
        item->toolTip().startsWith("Buy")) {
      if (!item->isVisible()) {
        ++cachedFutureBuyGlyphs;
        QVERIFY(item->toolTip().contains("2024-01-02T05:00:00Z"));
        QVERIFY(item->toolTip().contains("3 reached Buy fills"));
        continue;
      }
      ++visibleBuyGlyphs;
      QVERIFY2(item->toolTip().contains("4 reached Buy fills"),
               qPrintable(item->toolTip()));
      QVERIFY(item->toolTip().contains("2024-01-01T01:00:00Z"));
    }
  }
  QCOMPARE(visibleBuyGlyphs, 1);
  QCOMPARE(cachedFutureBuyGlyphs, 1);
}

void ResultReplayTabTest::
    portfolioDisplaysRealizedAndUnrealizedPnlDuringReplay() {
  bte::frontend::ReplayTab tab{root_ / "Store", root_ / "Data"};
  auto *status = tab.findChild<QLabel *>("replayResultStatusLabel");
  auto *seek = tab.findChild<QSlider *>("replaySeekSlider");
  auto *realized = tab.findChild<QLabel *>("replayRealizedPnlLabel");
  auto *unrealized = tab.findChild<QLabel *>("replayUnrealizedPnlLabel");
  QVERIFY(status != nullptr);
  QVERIFY(seek != nullptr);
  QVERIFY(realized != nullptr);
  QVERIFY(unrealized != nullptr);

  tab.openResult(QString::fromStdString(multiDayMultiFillResultId_));
  QVERIFY(bte::test::waitUntil([&] {
    return status->text().startsWith("Result ") && seek->maximum() == 519;
  }));
  QCOMPARE(realized->text(), QString{"Realized P/L: $0.00"});

  seek->setValue(12);
  QVERIFY(realized->text() != QString{"Realized P/L: $0.00"});
  QCOMPARE(unrealized->text(), QString{"Unrealized P/L: $0.00"});
}

void ResultReplayTabTest::longRangeSeekPresentsEveryReachedCandleAndFill() {
  const auto sourceRoot = root_ / "LongSource";
  const auto dataRoot = root_ / "LongData";
  const auto resultRoot = root_ / "LongResults";
  std::filesystem::create_directories(sourceRoot);
  std::ofstream source{sourceRoot / "LONG.csv"};
  source << "symbol,ts,open,high,low,close,volume,schemaName\n";
  const auto start = QDateTime{QDate{2024, 1, 1}, QTime{0, 0}, QTimeZone::UTC};
  constexpr auto barCount = 23'777;
  for (auto index = 0; index < barCount; ++index) {
    const auto open = 100 + index % 7;
    source << "LONG,"
           << start.addSecs(index * 3'600)
                  .toString("yyyy-MM-dd HH:mm:ss+00:00")
                  .toStdString()
           << ',' << open << ',' << open + 2 << ',' << open - 1 << ','
           << open + 1 << ',' << 1'000 + index << ",ohlcv-1h\n";
  }
  source.close();
  const auto snapshot = bte::data::buildReleaseSnapshot({
      .sourceDirectory = sourceRoot,
      .storeDirectory = dataRoot,
      .symbols = {"LONG"},
      .rowsPerSegment = 1'000,
      .calendarHash = std::string(64, 'a'),
      .splitManifestHash = std::string(64, 'b'),
  });
  QVERIFY2(snapshot.ok(), snapshot.error().message.c_str());
  const auto result = bte::bindings::runPersistedBacktestConfiguration(
      {.symbol = "LONG",
       .schema = "ohlcv-1h",
       .startDate = start.date(),
       .endDate = start.addSecs((barCount - 1) * 3'600).date(),
       .initialCapital = 1'000'000,
       .quantityShares = 1,
       .selectableStrategy =
           bte::strategy::SelectableStrategyPlan{
               .buy = {.conditions = {{.comparison =
                                           bte::strategy::Comparison::lessThan,
                                       .threshold = 103.0}}},
               .sell =
                   {.conditions = {{.comparison =
                                        bte::strategy::Comparison::greaterThan,
                                    .threshold = 104.0}}}},
       .snapshotId = {}},
      {.resultStore = resultRoot,
       .dataStore = dataRoot,
       .snapshotId = snapshot.value().snapshotId,
       .strategyHash = std::string(64, 'c')});
  QVERIFY2(result.ok(), result.error().message.c_str());
  auto store = bte::results::ResultStore::open(resultRoot, dataRoot);
  QVERIFY2(store.ok(), store.error().message.c_str());
  const auto published = store.value()->publishDraft(result.value().resultId);
  QVERIFY2(published.ok(), published.error().message.c_str());
  bte::frontend::ReplayTab tab{resultRoot, dataRoot};
  tab.resize(1200, 800);
  tab.show();
  QVERIFY(QTest::qWaitForWindowExposed(&tab));
  auto *seek = tab.findChild<QSlider *>("replaySeekSlider");
  auto *trades = tab.findChild<QTableWidget *>("replayTradeLogTable");
  auto *zoomIn = tab.findChild<QToolButton *>("replayZoomInButton");
  auto *follow = tab.findChild<QToolButton *>("replayFollowLatestButton");
  auto *status = tab.findChild<QLabel *>("replayResultStatusLabel");
  auto *selector = tab.findChild<QComboBox *>("replayResultCombo");
  auto *chart = tab.findChild<bte::frontend::QtChartsCandlestickView *>(
      "replayCandlestickChartView");
  auto *chartViewport = chart == nullptr
                            ? nullptr
                            : chart->findChild<QChartView *>("replayChartView");
  QVERIFY(seek != nullptr);
  QVERIFY(trades != nullptr);
  QVERIFY(zoomIn != nullptr);
  QVERIFY(follow != nullptr);
  QVERIFY(status != nullptr);
  QVERIFY(selector != nullptr);
  QVERIFY(chart != nullptr);
  QVERIFY(chartViewport != nullptr);
  const auto resultId = QString::fromStdString(result.value().resultId);
  std::vector<qint64> openMicroseconds;
  std::vector<qint64> seekMicroseconds;
  openMicroseconds.reserve(20);
  seekMicroseconds.reserve(20);
  for (auto sample = 0; sample < 22; ++sample) {
    tab.closeResultIfId(resultId);
    QElapsedTimer openTimer;
    openTimer.start();
    tab.openResult(resultId);
    const auto opened = bte::test::waitUntil([&] {
      return status->text().startsWith("Result ") &&
             seek->maximum() == barCount - 1 && chart->candleCount() == 1U;
    });
    QVERIFY2(opened, qPrintable(status->text()));
    if (sample >= 2) {
      openMicroseconds.push_back(openTimer.nsecsElapsed() / 1'000);
    }
  }
  QCOMPARE(chart->candleCount(), 1U);
  for (auto sample = 0; sample < 22; ++sample) {
    seek->setValue(0);
    QElapsedTimer seekTimer;
    seekTimer.start();
    seek->setValue(barCount - 1);
    QCoreApplication::processEvents();
    QVERIFY(bte::test::waitUntil([&] {
      return seek->value() == barCount - 1 &&
             chart->candleCount() == static_cast<std::size_t>(barCount);
    }));
    if (sample >= 2) {
      seekMicroseconds.push_back(seekTimer.nsecsElapsed() / 1'000);
    }
  }
  QCOMPARE(chart->candleCount(), static_cast<std::size_t>(barCount));
  QCOMPARE(chart->volumePointCount(), chart->candleCount());
  QCOMPARE(chart->markerCount(), 6'793U);
  QCOMPARE(trades->rowCount(), 6'793);
  QCOMPARE(trades->item(0, 0)->text(), QString{"2024-01-01T01:00:00Z"});
  QCOMPARE(trades->item(6'792, 0)->text(),
           start.addSecs(23'773 * 3'600).toString(Qt::ISODate));

  std::vector<qint64> dragHandlingMicroseconds;
  std::vector<qint64> releasePresentationMicroseconds;
  dragHandlingMicroseconds.reserve(20);
  releasePresentationMicroseconds.reserve(20);
  for (auto sample = 0; sample < 22; ++sample) {
    const auto target = barCount / 2;
    seek->setValue(barCount - 1);
    const auto startPosition = barCount - 1;
    QElapsedTimer dragTimer;
    dragTimer.start();
    seek->setSliderDown(true);
    for (auto stepIndex = 1; stepIndex <= 8; ++stepIndex) {
      seek->setSliderPosition(startPosition +
                              ((target - startPosition) * stepIndex) / 8);
      QCoreApplication::processEvents();
    }
    const auto dragHandling = dragTimer.nsecsElapsed() / 1'000;
    QCOMPARE(seek->value(), startPosition);
    QCOMPARE(chart->candleCount(), static_cast<std::size_t>(startPosition + 1));

    QElapsedTimer releaseTimer;
    releaseTimer.start();
    seek->setSliderDown(false);
    QCoreApplication::processEvents();
    QVERIFY(bte::test::waitUntil([&] {
      return seek->value() == target &&
             chart->candleCount() == static_cast<std::size_t>(target + 1);
    }));
    const auto releasePresentation = releaseTimer.nsecsElapsed() / 1'000;
    if (sample >= 2) {
      dragHandlingMicroseconds.push_back(dragHandling);
      releasePresentationMicroseconds.push_back(releasePresentation);
    }
  }
  const auto nearestRank = [](std::vector<qint64> samples,
                              const std::size_t rank) {
    std::ranges::sort(samples);
    return samples.at(rank - 1);
  };
  const auto rawSamples = [](const std::vector<qint64> &samples) {
    auto raw = QString{};
    for (const auto sample : samples) {
      if (!raw.isEmpty()) {
        raw.append(',');
      }
      raw.append(QString::number(sample));
    }
    return raw;
  };
  const auto report = [&nearestRank, &rawSamples](const char *name,
                                                  const auto &samples) {
    qInfo().noquote() << "23,777-bar Release" << name
                      << "p50/p95 us=" << nearestRank(samples, 10) << "/"
                      << nearestRank(samples, 19)
                      << "raw_us=" << rawSamples(samples);
  };
  report("Replay open", openMicroseconds);
  report("forward seek to end", seekMicroseconds);
  report("backward drag handling", dragHandlingMicroseconds);
  report("release-to-presentation", releasePresentationMicroseconds);

  std::vector<qint64> panMicroseconds;
  std::vector<qint64> zoomMicroseconds;
  panMicroseconds.reserve(20);
  zoomMicroseconds.reserve(20);
  for (auto sample = 0; sample < 22; ++sample) {
    chart->resetZoom();
    const auto position = chartViewport->mapFromScene(
        chartViewport->chart()->plotArea().center());
    QElapsedTimer panTimer;
    panTimer.start();
    QTest::mousePress(chartViewport->viewport(), Qt::LeftButton, {}, position);
    QTest::mouseMove(chartViewport->viewport(), position + QPoint{24, 0});
    QTest::mouseRelease(chartViewport->viewport(), Qt::LeftButton, {},
                        position + QPoint{24, 0});
    QCoreApplication::processEvents();
    if (sample >= 2) {
      panMicroseconds.push_back(panTimer.nsecsElapsed() / 1'000);
    }

    chart->resetZoom();
    QElapsedTimer zoomTimer;
    zoomTimer.start();
    QTest::mouseClick(zoomIn, Qt::LeftButton);
    QCoreApplication::processEvents();
    if (sample >= 2) {
      zoomMicroseconds.push_back(zoomTimer.nsecsElapsed() / 1'000);
    }
  }
  report("pan", panMicroseconds);
  report("zoom", zoomMicroseconds);

  seek->setValue(barCount - 1);
  QCOMPARE(chart->candleCount(), static_cast<std::size_t>(barCount));
  QCOMPARE(trades->rowCount(), 6'793);
  const auto cursorBeforeFollow = seek->value();
  const auto resultBeforeFollow = status->text();
  QVERIFY(resultBeforeFollow.contains(
      QString::fromStdString(result.value().resultId)));
  QTest::mouseClick(zoomIn, Qt::LeftButton);
  const auto zoomedSlots = chart->visibleSlots();
  QVERIFY(zoomedSlots.end < static_cast<std::size_t>(barCount));
  QVERIFY(follow->isEnabled());
  QTest::mouseClick(follow, Qt::LeftButton);
  const auto followedSlots = chart->visibleSlots();
  QCOMPARE(followedSlots.end, static_cast<std::size_t>(barCount));
  // Fractional slots can round differently when the viewport follows the tail.
  const auto followedCount = followedSlots.end - followedSlots.first;
  const auto zoomedCount = zoomedSlots.end - zoomedSlots.first;
  QVERIFY(followedCount == zoomedCount || followedCount + 1 == zoomedCount ||
          zoomedCount + 1 == followedCount);
  QCOMPARE(seek->value(), cursorBeforeFollow);
  QCOMPARE(status->text(), resultBeforeFollow);
  QVERIFY(!follow->isEnabled());
  seek->setValue(0);
  QCOMPARE(chart->candleCount(), 1U);
  QCOMPARE(chart->markerCount(), 0U);
  QCOMPARE(trades->rowCount(), 0);
}

void ResultReplayTabTest::p03ReleaseInteractionSamples_data() {
  QTest::addColumn<QString>("fixtureName");
  QTest::addColumn<int>("barCount");
  QTest::addColumn<int>("clusterStart");
  QTest::addColumn<int>("clusterBarCount");
  QTest::addColumn<int>("expectedFillCount");
  QTest::newRow("baseline-23777-bars-6793-fills")
      << QString{"baseline-23777-bars-6793-fills"} << 23'777 << -1 << 0
      << 6'793;
  QTest::newRow("clustered-50000-bars-1000-fills")
      << QString{"clustered-50000-bars-1000-fills"} << 50'000 << 20'000 << 1'000
      << 1'000;
}

void ResultReplayTabTest::p03ReleaseInteractionSamples() {
#if !defined(NDEBUG)
  QSKIP("P03 timing measurements require an optimized Release build.");
#else
  if (qEnvironmentVariableIsEmpty("BTE_RUN_P03_BENCHMARK")) {
    QSKIP("Set BTE_RUN_P03_BENCHMARK=1 to run P03 timing measurements.");
  }
  QFETCH(QString, fixtureName);
  QFETCH(int, barCount);
  QFETCH(int, clusterStart);
  QFETCH(int, clusterBarCount);
  QFETCH(int, expectedFillCount);
  const auto measuredSampleCount = static_cast<std::size_t>(
      qEnvironmentVariableIsSet("BTE_P03_SAMPLE_COUNT")
          ? std::max(1, qEnvironmentVariableIntValue("BTE_P03_SAMPLE_COUNT"))
          : static_cast<int>(p03MeasuredSampleCount));

  const auto fixtureRoot = root_ / ("P03-" + fixtureName.toStdString());
  const auto sourceRoot = fixtureRoot / "Source";
  const auto dataRoot = fixtureRoot / "Data";
  const auto resultRoot = fixtureRoot / "Results";
  QVERIFY(std::filesystem::create_directories(sourceRoot));
  qInfo().noquote() << "P03 stage=write-fixture fixture=" << fixtureName;
  std::ofstream source{sourceRoot / "LONG.csv"};
  QVERIFY(source.is_open());
  source << "symbol,ts,open,high,low,close,volume,schemaName\n";
  const auto start = QDateTime{QDate{2024, 1, 1}, QTime{0, 0}, QTimeZone::UTC};
  for (auto index = 0; index < barCount; ++index) {
    const auto inFillCluster = clusterBarCount > 0 && index >= clusterStart &&
                               index < clusterStart + clusterBarCount;
    const auto open = clusterBarCount == 0 ? 100 + index % 7
                      : inFillCluster
                          ? ((index - clusterStart) % 2 == 0 ? 100 : 104)
                          : 103;
    source << "LONG,"
           << start.addSecs(static_cast<qint64>(index) * 3'600)
                  .toString("yyyy-MM-dd HH:mm:ss+00:00")
                  .toStdString()
           << ',' << open << ',' << open + 2 << ',' << open - 1 << ','
           << open + 1 << ',' << 1'000 + index << ",ohlcv-1h\n";
  }
  source.close();
  QVERIFY(source.good());

  const auto snapshot = bte::data::buildReleaseSnapshot({
      .sourceDirectory = sourceRoot,
      .storeDirectory = dataRoot,
      .symbols = {"LONG"},
      .rowsPerSegment = 1'000,
      .calendarHash = std::string(64, 'a'),
      .splitManifestHash = std::string(64, 'b'),
  });
  QVERIFY2(snapshot.ok(), snapshot.error().message.c_str());
  qInfo().noquote() << "P03 stage=snapshot-ready fixture=" << fixtureName;
  const auto strategy = bte::strategy::SelectableStrategyPlan{
      .buy = {.conditions = {{.comparison = bte::strategy::Comparison::lessThan,
                              .threshold = 103.0}}},
      .sell = {
          .conditions = {{.comparison = bte::strategy::Comparison::greaterThan,
                          .threshold = 104.0}}}};
  const auto run = bte::bindings::runPersistedBacktestConfiguration(
      {.symbol = "LONG",
       .schema = "ohlcv-1h",
       .startDate = start.date(),
       .endDate =
           start.addSecs(static_cast<qint64>(barCount - 1) * 3'600).date(),
       .initialCapital = 1'000'000,
       .quantityShares = 1,
       .selectableStrategy = strategy,
       .snapshotId = {}},
      {.resultStore = resultRoot,
       .dataStore = dataRoot,
       .snapshotId = snapshot.value().snapshotId,
       .strategyHash = std::string(64, 'c')});
  QVERIFY2(run.ok(), run.error().message.c_str());
  qInfo().noquote() << "P03 stage=result-persisted fixture=" << fixtureName;
  auto resultStore = bte::results::ResultStore::open(resultRoot, dataRoot);
  QVERIFY2(resultStore.ok(), resultStore.error().message.c_str());
  const auto published =
      resultStore.value()->publishDraft(run.value().resultId);
  QVERIFY2(published.ok(), published.error().message.c_str());

  auto openSamples = std::vector<std::int64_t>{};
  openSamples.reserve(measuredSampleCount);
  bte::frontend::ReplayTab tab{resultRoot, dataRoot};
  tab.resize(1200, 800);
  tab.show();
  auto *status = tab.findChild<QLabel *>("replayResultStatusLabel");
  auto *seek = tab.findChild<QSlider *>("replaySeekSlider");
  auto *chart = tab.findChild<bte::frontend::QtChartsCandlestickView *>(
      "replayCandlestickChartView");
  auto *resultCombo = tab.findChild<QComboBox *>("replayResultCombo");
  auto *speed = tab.findChild<QComboBox *>("replaySpeedCombo");
  auto *play = tab.findChild<QToolButton *>("replayPlayPauseButton");
  auto *replayTimer = tab.findChild<QTimer *>("replayPlaybackTimer");
  auto *openResultButton =
      tab.findChild<QPushButton *>("replayOpenResultButton");
  QVERIFY(status != nullptr);
  QVERIFY(seek != nullptr);
  QVERIFY(chart != nullptr);
  QVERIFY(resultCombo != nullptr);
  QVERIFY(speed != nullptr);
  QVERIFY(play != nullptr);
  QVERIFY(replayTimer != nullptr);
  QVERIFY(openResultButton != nullptr);
  QVERIFY(bte::test::waitUntil([status] {
    return !status->text().startsWith("Saved results are loading");
  }));
  for (std::size_t sample = 0; sample < p03WarmupCount + measuredSampleCount;
       ++sample) {
    resultCombo->setEditText(QString::fromStdString(run.value().resultId));
    QElapsedTimer timer;
    timer.start();
    openResultButton->click();
    const auto opened = bte::test::waitUntil([&] {
      return status->text().startsWith("Result ") &&
             seek->maximum() == barCount - 1;
    });
    const auto elapsedMicroseconds = timer.nsecsElapsed() / 1'000;
    QVERIFY2(opened, qPrintable(status->text()));
    QCOMPARE(chart->candleCount(), std::size_t{1});
    if (sample >= p03WarmupCount) {
      openSamples.push_back(elapsedMicroseconds);
    }
    if (sample == 0 || sample % 5 == 4) {
      qInfo().noquote() << "P03 stage=open-sample fixture=" << fixtureName
                        << "completed=" << sample + 1;
    }
  }

  auto *trades = tab.findChild<QTableWidget *>("replayTradeLogTable");
  auto *zoomIn = tab.findChild<QToolButton *>("replayZoomInButton");
  QVERIFY(status != nullptr);
  QVERIFY(seek != nullptr);
  QVERIFY(chart != nullptr);
  QVERIFY(trades != nullptr);
  QVERIFY(zoomIn != nullptr);
  tab.openResult(QString::fromStdString(run.value().resultId));
  QVERIFY(bte::test::waitUntil([&] {
    return status->text().startsWith("Result ") &&
           seek->maximum() == barCount - 1;
  }));
  seek->setValue(seek->maximum());
  QVERIFY(bte::test::waitUntil([&] {
    return chart->candleCount() == static_cast<std::size_t>(barCount) &&
           trades->rowCount() == expectedFillCount;
  }));
  QCOMPARE(chart->markerCount(), static_cast<std::size_t>(expectedFillCount));

  auto forwardPlaybackSamples = std::vector<std::int64_t>{};
  forwardPlaybackSamples.reserve(measuredSampleCount);
  const auto playbackStartIndex =
      clusterBarCount > 0 ? clusterStart : barCount / 2;
  speed->setCurrentText("max");
  for (std::size_t sample = 0; sample < p03WarmupCount + measuredSampleCount;
       ++sample) {
    seek->setValue(playbackStartIndex - 1);
    QCOMPARE(seek->value(), playbackStartIndex - 1);
    QTest::mouseClick(play, Qt::LeftButton);
    replayTimer->stop();
    QCOMPARE(seek->value(), playbackStartIndex);
    QElapsedTimer forwardTimer;
    forwardTimer.start();
    QVERIFY(QMetaObject::invokeMethod(replayTimer, "timeout",
                                      Qt::DirectConnection));
    const auto elapsedMicroseconds = forwardTimer.nsecsElapsed() / 1'000;
    QCOMPARE(seek->value(), playbackStartIndex + 32);
    QCOMPARE(chart->candleCount(),
             static_cast<std::size_t>(playbackStartIndex + 33));
    if (sample >= p03WarmupCount) {
      forwardPlaybackSamples.push_back(elapsedMicroseconds);
    }
  }

  auto backwardDragSamples = std::vector<std::int64_t>{};
  auto releasePresentationSamples = std::vector<std::int64_t>{};
  backwardDragSamples.reserve(measuredSampleCount);
  releasePresentationSamples.reserve(measuredSampleCount);
  const auto target = barCount / 2;
  constexpr auto dragSteps = 3;
  for (std::size_t sample = 0; sample < p03WarmupCount + measuredSampleCount;
       ++sample) {
    if (seek->value() != seek->maximum()) {
      seek->setValue(seek->maximum());
      QVERIFY(bte::test::waitUntil([&] {
        return chart->candleCount() == static_cast<std::size_t>(barCount);
      }));
    }
    const auto finalPosition = seek->maximum();
    seek->setSliderDown(true);
    QElapsedTimer dragTimer;
    dragTimer.start();
    for (auto step = 1; step <= dragSteps; ++step) {
      const auto position =
          finalPosition - ((finalPosition - target) * step / dragSteps);
      seek->setSliderPosition(position);
    }
    QCoreApplication::processEvents();
    const auto dragMicroseconds = dragTimer.nsecsElapsed() / 1'000;

    QElapsedTimer releaseTimer;
    releaseTimer.start();
    seek->setSliderDown(false);
    const auto presented = bte::test::waitUntil([&] {
      return seek->value() == target &&
             chart->candleCount() == static_cast<std::size_t>(target + 1);
    });
    const auto releaseMicroseconds = releaseTimer.nsecsElapsed() / 1'000;
    QVERIFY(presented);
    if (sample >= p03WarmupCount) {
      backwardDragSamples.push_back(dragMicroseconds);
      releasePresentationSamples.push_back(releaseMicroseconds);
    }
    if (sample == p03WarmupCount ||
        (sample >= p03WarmupCount && (sample - p03WarmupCount + 1) % 5 == 0)) {
      qInfo().noquote() << "P03 stage=backward-drag-sample fixture="
                        << fixtureName
                        << "measured=" << backwardDragSamples.size();
    }
  }

  seek->setValue(seek->maximum());
  QVERIFY(bte::test::waitUntil([&] {
    return chart->candleCount() == static_cast<std::size_t>(barCount);
  }));
  auto *priceView = chart->findChild<QChartView *>("replayChartView");
  QVERIFY(priceView != nullptr);
  auto panSamples = std::vector<std::int64_t>{};
  auto zoomSamples = std::vector<std::int64_t>{};
  panSamples.reserve(measuredSampleCount);
  zoomSamples.reserve(measuredSampleCount);
  for (std::size_t sample = 0; sample < p03WarmupCount + measuredSampleCount;
       ++sample) {
    chart->resetZoom();
    QCoreApplication::processEvents();
    const auto beforePan = chart->visibleSlots();
    const auto inside =
        priceView->mapFromScene(priceView->chart()->plotArea().center());
    QElapsedTimer panTimer;
    panTimer.start();
    QTest::mousePress(priceView->viewport(), Qt::LeftButton, {}, inside);
    QTest::mouseMove(priceView->viewport(), inside + QPoint{140, 0});
    QTest::mouseRelease(priceView->viewport(), Qt::LeftButton, {},
                        inside + QPoint{140, 0});
    QCoreApplication::processEvents();
    const auto panMicroseconds = panTimer.nsecsElapsed() / 1'000;
    const auto afterPan = chart->visibleSlots();
    QVERIFY(!chart->isFollowingLatest());
    QVERIFY(afterPan.first != beforePan.first);
    if (sample >= p03WarmupCount) {
      panSamples.push_back(panMicroseconds);
    }

    chart->resetZoom();
    QCoreApplication::processEvents();
    const auto beforeZoom = chart->visibleSlots();
    QElapsedTimer zoomTimer;
    zoomTimer.start();
    QTest::mouseClick(zoomIn, Qt::LeftButton);
    QCoreApplication::processEvents();
    const auto zoomMicroseconds = zoomTimer.nsecsElapsed() / 1'000;
    const auto afterZoom = chart->visibleSlots();
    QVERIFY(afterZoom.end - afterZoom.first <
            beforeZoom.end - beforeZoom.first);
    if (sample >= p03WarmupCount) {
      zoomSamples.push_back(zoomMicroseconds);
    }
  }

  logP03Samples(fixtureName, "open", openSamples, measuredSampleCount);
  logP03Samples(fixtureName, "forwardPlaybackBatch", forwardPlaybackSamples,
                measuredSampleCount);
  logP03Samples(fixtureName, "backwardDrag", backwardDragSamples,
                measuredSampleCount);
  logP03Samples(fixtureName, "releaseToPresentation",
                releasePresentationSamples, measuredSampleCount);
  logP03Samples(fixtureName, "pan", panSamples, measuredSampleCount);
  logP03Samples(fixtureName, "zoom", zoomSamples, measuredSampleCount);
#endif
}

void ResultReplayTabTest::
    replaySeekSliderDefersBackwardDragUpdatesUntilRelease() {
  bte::frontend::ReplayTab tab{root_ / "Store", root_ / "Data"};
  auto *status = tab.findChild<QLabel *>("replayResultStatusLabel");
  auto *seek = tab.findChild<QSlider *>("replaySeekSlider");
  auto *chart = tab.findChild<bte::frontend::QtChartsCandlestickView *>(
      "replayCandlestickChartView");
  auto *trades = tab.findChild<QTableWidget *>("replayTradeLogTable");
  QVERIFY(status != nullptr);
  QVERIFY(seek != nullptr);
  QVERIFY(chart != nullptr);
  QVERIFY(trades != nullptr);
  tab.resize(1200, 800);
  tab.show();
  QCoreApplication::processEvents();

  tab.openResult(QString::fromStdString(multiDayMultiFillResultId_));
  QVERIFY(bte::test::waitUntil([&] {
    return status->text().startsWith("Result ") && seek->maximum() == 519;
  }));
  seek->setValue(seek->maximum());
  QCOMPARE(chart->candleCount(), std::size_t{520});
  QVERIFY(chart->markerCount() > 2U);
  QVERIFY(trades->rowCount() > 2);

  auto *priceView = chart->findChild<QChartView *>("replayChartView");
  QVERIFY(priceView != nullptr);
  auto *candles =
      qobject_cast<QCandlestickSeries *>(priceView->chart()->series().front());
  QVERIFY(candles != nullptr);
  QSignalSpy removedSets{candles, &QCandlestickSeries::candlestickSetsRemoved};
  QSignalSpy addedSets{candles, &QCandlestickSeries::candlestickSetsAdded};

  seek->setSliderDown(true);
  seek->setSliderPosition(12);
  QCOMPARE(seek->sliderPosition(), 12);
  QCOMPARE(chart->candleCount(), std::size_t{520});
  seek->setSliderPosition(5);
  QCOMPARE(chart->candleCount(), std::size_t{520});

  seek->setSliderDown(false);
  QCOMPARE(seek->value(), 5);
  QCOMPARE(chart->candleCount(), std::size_t{6});
  QCOMPARE(chart->volumePointCount(), std::size_t{6});
  QCOMPARE(chart->markerCount(), std::size_t{2});
  QCOMPARE(trades->rowCount(), 2);
  QCOMPARE(candles->count(),
           static_cast<qsizetype>(chart->visibleSlots().end -
                                  chart->visibleSlots().first));
  QVERIFY(candles->count() < 520);
  QVERIFY(!removedSets.isEmpty());
  QVERIFY(!addedSets.isEmpty());

  const auto findFutureMask = [](QChart *maskedChart) {
    for (auto *item : maskedChart->scene()->items()) {
      if (item->data(0).toString() == "replayFutureDataMask" &&
          item->isVisible()) {
        return item;
      }
    }
    return static_cast<QGraphicsItem *>(nullptr);
  };
  const auto *priceMask = findFutureMask(priceView->chart());
  auto *volumeView = chart->findChild<QChartView *>("replayVolumeChartView");
  QVERIFY(volumeView != nullptr);
  const auto *volumeMask = findFutureMask(volumeView->chart());
  QVERIFY(priceMask != nullptr);
  QVERIFY(volumeMask != nullptr);
  const auto *priceMaskRect = static_cast<const QGraphicsRectItem *>(priceMask);
  const auto plot = priceView->chart()->plotArea();
  const auto firstUnreached =
      priceView->chart()
          ->mapToPosition({6.0 * 60.0 * 60.0 * 1000.0, 0.0}, candles)
          .x();
  QVERIFY(std::abs(priceMaskRect->rect().left() - firstUnreached) < 1.0);
  QVERIFY(std::abs(priceMaskRect->rect().right() - plot.right()) < 1.0);

  for (auto *item : priceView->chart()->scene()->items()) {
    if (item->data(0).toString() == "replayTradeGlyph" && item->isVisible()) {
      QVERIFY(item->data(1).toDouble() < 6.0 * 60.0 * 60.0 * 1000.0);
    }
  }
  for (auto *item : volumeView->chart()->scene()->items()) {
    if (item->data(0).toString() == "replayVolumeBar" && item->isVisible()) {
      QVERIFY(item->data(1).isValid());
      QVERIFY(item->data(1).toDouble() < 6.0 * 60.0 * 60.0 * 1000.0);
    }
  }

  auto *buyMarkers =
      priceView->chart()->findChild<QScatterSeries *>("replayBuyMarkers");
  auto *sellMarkers =
      priceView->chart()->findChild<QScatterSeries *>("replaySellMarkers");
  QVERIFY(buyMarkers != nullptr);
  QVERIFY(sellMarkers != nullptr);
  QCOMPARE(buyMarkers->points().size() + sellMarkers->points().size(), 2);

  seek->setFocus();
  QTest::keyClick(seek, Qt::Key_Left);
  QCOMPARE(seek->value(), 4);
  QCOMPARE(chart->candleCount(), std::size_t{5});
}

void ResultReplayTabTest::maximumPlaybackStopsAtAndAfterTheFinalFrame() {
  bte::frontend::ReplayTab tab{root_ / "Store", root_ / "Data"};
  auto *status = tab.findChild<QLabel *>("replayResultStatusLabel");
  auto *seek = tab.findChild<QSlider *>("replaySeekSlider");
  auto *speed = tab.findChild<QComboBox *>("replaySpeedCombo");
  auto *play = tab.findChild<QToolButton *>("replayPlayPauseButton");
  auto *timer = tab.findChild<QTimer *>("replayPlaybackTimer");
  QVERIFY(status != nullptr);
  QVERIFY(seek != nullptr);
  QVERIFY(speed != nullptr);
  QVERIFY(play != nullptr);
  QVERIFY(timer != nullptr);
  tab.openResult(QString::fromStdString(firstResultId_));
  QVERIFY(bte::test::waitUntil([&] {
    return status->text().startsWith("Result ") && seek->maximum() == 2;
  }));
  speed->setCurrentText("max");
  seek->setValue(1);

  QVERIFY(QMetaObject::invokeMethod(timer, "timeout", Qt::DirectConnection));

  QCOMPARE(seek->value(), 2);
  QCOMPARE(play->text(), QString{"Play"});
  QVERIFY(!timer->isActive());

  play->setText("Pause");
  QVERIFY(QMetaObject::invokeMethod(timer, "timeout", Qt::DirectConnection));

  QCOMPARE(seek->value(), 2);
  QCOMPARE(play->text(), QString{"Play"});
  QVERIFY(!timer->isActive());
}

void ResultReplayTabTest::
    renamedResultRefreshesSelectorWithoutChangingOpenId() {
  bte::frontend::ReplayTab tab{root_ / "Store", root_ / "Data"};
  auto *selector = tab.findChild<QComboBox *>("replayResultCombo");
  auto *status = tab.findChild<QLabel *>("replayResultStatusLabel");
  QVERIFY(selector != nullptr);
  QVERIFY(status != nullptr);
  auto store = bte::results::ResultStore::open(root_ / "Store", root_ / "Data");
  QVERIFY(store.ok());
  QVERIFY(store.value()->renameResult(secondResultId_, "Renamed fixture").ok());

  tab.openResult(QString::fromStdString(secondResultId_));
  QVERIFY(bte::test::waitUntil([&] {
    return (selector->currentText().startsWith("Renamed fixture — "));
  }));
  QCOMPARE(selector->currentData().toString(),
           QString::fromStdString(secondResultId_));
  QVERIFY(bte::test::waitUntil([&] {
    return (status->text().startsWith(
        QString{"Result %1"}.arg(QString::fromStdString(secondResultId_))));
  }));
}

void ResultReplayTabTest::
    thirtyTwoCharacterNamedOptionOpensItsStoredResultId() {
  const auto name = std::string(21, 'N');
  auto store = bte::results::ResultStore::open(root_ / "Store", root_ / "Data");
  QVERIFY(store.ok());
  QVERIFY(store.value()->renameResult(secondResultId_, name).ok());

  bte::frontend::ReplayTab tab{root_ / "Store", root_ / "Data"};
  auto *selector = tab.findChild<QComboBox *>("replayResultCombo");
  auto *open = tab.findChild<QPushButton *>("replayOpenResultButton");
  auto *status = tab.findChild<QLabel *>("replayResultStatusLabel");
  QVERIFY(selector != nullptr);
  QVERIFY(open != nullptr);
  QVERIFY(status != nullptr);
  QVERIFY(bte::test::waitUntil([&] {
    return (selector->findData(QString::fromStdString(secondResultId_)) >= 0);
  }));
  selector->setCurrentIndex(
      selector->findData(QString::fromStdString(secondResultId_)));
  QCOMPARE(selector->currentText().size(), 32);
  QTest::mouseClick(open, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil([&] {
    return (status->text().startsWith(
        QString{"Result %1"}.arg(QString::fromStdString(secondResultId_))));
  }));
}

void ResultReplayTabTest::
    tradeLogIsKeyboardReachableAndChartSummarizesMixedFills() {
  bte::frontend::ReplayTab tab{root_ / "Store", root_ / "Data"};
  tab.resize(1440, 900);
  tab.show();
  QVERIFY(QTest::qWaitForWindowExposed(&tab));

  auto *status = tab.findChild<QLabel *>("replayResultStatusLabel");
  auto *seek = tab.findChild<QSlider *>("replaySeekSlider");
  auto *chart = tab.findChild<bte::frontend::QtChartsCandlestickView *>(
      "replayCandlestickChartView");
  auto *trades = tab.findChild<QTableWidget *>("replayTradeLogTable");
  QVERIFY(status && seek && chart && trades);
  QCOMPARE(trades->accessibleName(), QString{"Trade log"});

  tab.openResult(QString::fromStdString(multiDayMultiFillResultId_));
  QVERIFY(bte::test::waitUntil([&] {
    return status->text().startsWith("Result ") && seek->maximum() == 519;
  }));
  QVERIFY(chart->accessibleDescription().contains(
      "Reached bars contain no buy or sell fills"));

  seek->setValue(12);
  QCOMPARE(chart->markerCount(), 4U);
  QCOMPARE(trades->rowCount(), 4);
  const auto chartDescription = chart->accessibleDescription();
  QVERIFY(chartDescription.contains("Latest reached bar:"));
  QVERIFY(chartDescription.contains("The chart contains 13 reached bars."));
  QVERIFY(chartDescription.contains(
      "Reached bars contain 2 buy fills and 2 sell fills."));
  auto *chartViewport = chart->findChild<QChartView *>("replayChartView");
  QVERIFY(chartViewport != nullptr);
  QCOMPARE(chartViewport->accessibleDescription(), chartDescription);

  seek->setFocus();
  QWidget *focus = seek;
  auto reachedTradeLog = false;
  for (auto attempt = 0; attempt < 40 && !reachedTradeLog; ++attempt) {
    QTest::keyClick(focus, Qt::Key_Tab);
    focus = qobject_cast<QWidget *>(QApplication::focusWidget());
    QVERIFY(focus != nullptr);
    QVERIFY(focus->isEnabled());
    QVERIFY(focus->isVisible());
    reachedTradeLog = focus == trades;
  }
  QVERIFY(reachedTradeLog);

  trades->setCurrentCell(0, 0);
  QTest::keyClick(trades, Qt::Key_Down);
  QCOMPARE(trades->currentRow(), 1);
  QCOMPARE(trades->item(1, 1)->text(), QString{"Sell"});
}

void ResultReplayTabTest::
    fiftyThousandBarClusteredFillReplayReportsReleaseTimings() {
#if !defined(NDEBUG)
  QSKIP("P03 performance sampling runs in the Release profile");
#else
  const auto sourceRoot = root_ / "FiftyThousandSource";
  const auto dataRoot = root_ / "FiftyThousandData";
  const auto resultRoot = root_ / "FiftyThousandResults";
  std::filesystem::create_directories(sourceRoot);
  std::ofstream source{sourceRoot / "CLUSTER.csv"};
  source << "symbol,ts,open,high,low,close,volume,schemaName\n";
  const auto start = QDateTime{QDate{2024, 1, 1}, QTime{0, 0}, QTimeZone::UTC};
  constexpr auto barCount = 50'000;
  constexpr auto clusterFirstBar = 10'000;
  constexpr auto clusterBarCount = 1'000;
  for (auto index = 0; index < barCount; ++index) {
    const auto inCluster =
        index >= clusterFirstBar && index < clusterFirstBar + clusterBarCount;
    const auto open =
        inCluster ? (index % 2 == 0 ? 100 : 106) : 103 + index % 2;
    source << "CLUSTER,"
           << start.addSecs(index * 3'600)
                  .toString("yyyy-MM-dd HH:mm:ss+00:00")
                  .toStdString()
           << ',' << open << ',' << open + 2 << ',' << open - 1 << ','
           << open + 1 << ',' << 1'000 + index << ",ohlcv-1h\n";
  }
  source.close();
  const auto snapshot = bte::data::buildReleaseSnapshot({
      .sourceDirectory = sourceRoot,
      .storeDirectory = dataRoot,
      .symbols = {"CLUSTER"},
      .rowsPerSegment = 1'000,
      .calendarHash = std::string(64, 'a'),
      .splitManifestHash = std::string(64, 'b'),
  });
  QVERIFY2(snapshot.ok(), snapshot.error().message.c_str());
  const auto result = bte::bindings::runPersistedBacktestConfiguration(
      {.symbol = "CLUSTER",
       .schema = "ohlcv-1h",
       .startDate = start.date(),
       .endDate = start.addSecs((barCount - 1) * 3'600).date(),
       .initialCapital = 1'000'000,
       .quantityShares = 1,
       .selectableStrategy =
           bte::strategy::SelectableStrategyPlan{
               .buy = {.conditions = {{.comparison =
                                           bte::strategy::Comparison::lessThan,
                                       .threshold = 103.0}}},
               .sell =
                   {.conditions = {{.comparison =
                                        bte::strategy::Comparison::greaterThan,
                                    .threshold = 104.0}}}},
       .snapshotId = {}},
      {.resultStore = resultRoot,
       .dataStore = dataRoot,
       .snapshotId = snapshot.value().snapshotId,
       .strategyHash = std::string(64, 'c')});
  QVERIFY2(result.ok(), result.error().message.c_str());
  auto store = bte::results::ResultStore::open(resultRoot, dataRoot);
  QVERIFY2(store.ok(), store.error().message.c_str());
  const auto published = store.value()->publishDraft(result.value().resultId);
  QVERIFY2(published.ok(), published.error().message.c_str());

  bte::frontend::ReplayTab tab{resultRoot, dataRoot};
  tab.resize(1200, 800);
  tab.show();
  QVERIFY(QTest::qWaitForWindowExposed(&tab));
  auto *seek = tab.findChild<QSlider *>("replaySeekSlider");
  auto *trades = tab.findChild<QTableWidget *>("replayTradeLogTable");
  auto *zoomIn = tab.findChild<QToolButton *>("replayZoomInButton");
  auto *status = tab.findChild<QLabel *>("replayResultStatusLabel");
  auto *chart = tab.findChild<bte::frontend::QtChartsCandlestickView *>(
      "replayCandlestickChartView");
  auto *chartViewport = chart == nullptr
                            ? nullptr
                            : chart->findChild<QChartView *>("replayChartView");
  QVERIFY(seek && trades && zoomIn && status && chart && chartViewport);

  const auto resultId = QString::fromStdString(result.value().resultId);
  std::vector<qint64> openMicroseconds;
  openMicroseconds.reserve(20);
  for (auto sample = 0; sample < 22; ++sample) {
    tab.closeResultIfId(resultId);
    QElapsedTimer timer;
    timer.start();
    tab.openResult(resultId);
    const auto opened = bte::test::waitUntil([&] {
      return status->text().startsWith("Result ") &&
             seek->maximum() == barCount - 1 && chart->candleCount() == 1U;
    });
    QVERIFY2(opened, qPrintable(status->text()));
    if (sample >= 2) {
      openMicroseconds.push_back(timer.nsecsElapsed() / 1'000);
    }
  }
  QCOMPARE(seek->maximum(), barCount - 1);
  seek->setValue(barCount - 1);
  QCOMPARE(chart->candleCount(), static_cast<std::size_t>(barCount));
  QCOMPARE(chart->markerCount(), clusterBarCount);
  QCOMPARE(trades->rowCount(), clusterBarCount);
  QCOMPARE(trades->item(0, 0)->text(),
           start.addSecs((clusterFirstBar + 1) * 3'600).toString(Qt::ISODate));
  QCOMPARE(trades->item(clusterBarCount - 1, 0)->text(),
           start.addSecs((clusterFirstBar + clusterBarCount) * 3'600)
               .toString(Qt::ISODate));

  std::vector<qint64> dragMicroseconds;
  std::vector<qint64> releaseMicroseconds;
  dragMicroseconds.reserve(20);
  releaseMicroseconds.reserve(20);
  for (auto sample = 0; sample < 22; ++sample) {
    seek->setValue(barCount - 1);
    const auto target = barCount / 2;
    QElapsedTimer dragTimer;
    dragTimer.start();
    seek->setSliderDown(true);
    for (auto stepIndex = 1; stepIndex <= 8; ++stepIndex) {
      seek->setSliderPosition((barCount - 1) +
                              ((target - (barCount - 1)) * stepIndex) / 8);
      QCoreApplication::processEvents();
    }
    const auto dragTime = dragTimer.nsecsElapsed() / 1'000;
    QCOMPARE(seek->value(), barCount - 1);
    QCOMPARE(chart->candleCount(), static_cast<std::size_t>(barCount));

    QElapsedTimer releaseTimer;
    releaseTimer.start();
    seek->setSliderDown(false);
    QCoreApplication::processEvents();
    const auto released = bte::test::waitUntil([&] {
      return seek->value() == target &&
             chart->candleCount() == static_cast<std::size_t>(target + 1);
    });
    QVERIFY(released);
    if (sample >= 2) {
      dragMicroseconds.push_back(dragTime);
      releaseMicroseconds.push_back(releaseTimer.nsecsElapsed() / 1'000);
    }
  }

  std::vector<qint64> panMicroseconds;
  std::vector<qint64> zoomMicroseconds;
  panMicroseconds.reserve(20);
  zoomMicroseconds.reserve(20);
  const auto plotCenter = [&chartViewport] {
    return chartViewport->mapFromScene(
        chartViewport->chart()->plotArea().center());
  };
  for (auto sample = 0; sample < 22; ++sample) {
    chart->resetZoom();
    const auto position = plotCenter();
    QElapsedTimer panTimer;
    panTimer.start();
    QTest::mousePress(chartViewport->viewport(), Qt::LeftButton, {}, position);
    QTest::mouseMove(chartViewport->viewport(), position + QPoint{24, 0});
    QTest::mouseRelease(chartViewport->viewport(), Qt::LeftButton, {},
                        position + QPoint{24, 0});
    QCoreApplication::processEvents();
    if (sample >= 2) {
      panMicroseconds.push_back(panTimer.nsecsElapsed() / 1'000);
    }

    chart->resetZoom();
    QElapsedTimer zoomTimer;
    zoomTimer.start();
    QTest::mouseClick(zoomIn, Qt::LeftButton);
    QCoreApplication::processEvents();
    if (sample >= 2) {
      zoomMicroseconds.push_back(zoomTimer.nsecsElapsed() / 1'000);
    }
  }

  const auto nearestRank = [](std::vector<qint64> samples,
                              const std::size_t rank) {
    std::ranges::sort(samples);
    return samples.at(rank - 1);
  };
  const auto rawSamples = [](const std::vector<qint64> &samples) {
    auto raw = QString{};
    for (const auto sample : samples) {
      if (!raw.isEmpty()) {
        raw.append(',');
      }
      raw.append(QString::number(sample));
    }
    return raw;
  };
  const auto report = [&nearestRank, &rawSamples](const char *name,
                                                  const auto &samples) {
    qInfo().noquote() << "50,000-bar Release" << name
                      << "p50/p95 us=" << nearestRank(samples, 10) << "/"
                      << nearestRank(samples, 19)
                      << "raw_us=" << rawSamples(samples);
  };
  report("Replay open", openMicroseconds);
  report("backward drag handling", dragMicroseconds);
  report("release-to-presentation", releaseMicroseconds);
  report("pan", panMicroseconds);
  report("zoom", zoomMicroseconds);
#endif
}

void ResultReplayTabTest::resultSeekSliderCoalescesDragAndKeepsKeyboardSeek() {
  bte::frontend::ReplayTab tab{root_ / "Store", root_ / "Data"};
  tab.resize(1200, 800);
  tab.show();
  QVERIFY(QTest::qWaitForWindowExposed(&tab));
  auto *const seek = tab.findChild<QSlider *>("replaySeekSlider");
  auto *const status = tab.findChild<QLabel *>("replayResultStatusLabel");
  auto *const play = tab.findChild<QToolButton *>("replayPlayPauseButton");
  auto *const timer = tab.findChild<QTimer *>("replayPlaybackTimer");
  auto *const chart = tab.findChild<bte::frontend::QtChartsCandlestickView *>(
      "replayCandlestickChartView");
  QVERIFY(seek != nullptr);
  QVERIFY(status != nullptr);
  QVERIFY(play != nullptr);
  QVERIFY(timer != nullptr);
  QVERIFY(chart != nullptr);
  tab.openResult(QString::fromStdString(largeResultId_));
  QVERIFY(bte::test::waitUntil([&] {
    return status->text().startsWith("Result ") && seek->maximum() == 519;
  }));

  QCOMPARE(seek->hasTracking(), false);
  QCOMPARE(chart->candleCount(), 1U);
  seek->setSliderDown(true);
  seek->setSliderPosition(420);
  QCOMPARE(chart->candleCount(), 1U);
  seek->setSliderPosition(seek->maximum());
  QCOMPARE(chart->candleCount(), 1U);
  seek->setSliderDown(false);
  QCOMPARE(seek->value(), seek->maximum());
  QCOMPARE(chart->candleCount(), 520U);

  seek->setValue(400);
  timer->setInterval(60'000);
  QTest::mouseClick(play, Qt::LeftButton);
  QVERIFY(timer->isActive());
  QCOMPARE(seek->value(), 401);
  seek->setSliderDown(true);
  seek->setSliderPosition(12);
  QCOMPARE(seek->value(), 401);
  QCOMPARE(chart->candleCount(), 402U);
  seek->setSliderDown(false);
  QCOMPARE(seek->value(), 12);
  QCOMPARE(chart->candleCount(), 13U);
  QVERIFY(!timer->isActive());
  QCOMPARE(play->text(), QString{"Play"});

  QTest::keyClick(seek, Qt::Key_Right);
  QCOMPARE(seek->value(), 13);
  QCOMPARE(chart->candleCount(), 14U);
  QTest::keyClick(seek, Qt::Key_Home);
  QCOMPARE(seek->value(), 0);
  QCOMPARE(chart->candleCount(), 1U);
}

void ResultReplayTabTest::previewEditsAndObsoleteLoadPreserveTheOpenedResult() {
  const ScopedReplayCsvDataDirectory csvDirectory{root_ / "Source"};
  bte::bindings::testing::clearReplayPreviewRequestHooks();
  bte::frontend::ReplayTab tab{root_ / "Store", root_ / "Data"};
  auto *load = tab.findChild<QPushButton *>("replayLoadButton");
  auto *status = tab.findChild<QLabel *>("replayResultStatusLabel");
  auto *title = tab.findChild<QLabel *>("replayTitleLabel");
  auto *seek = tab.findChild<QSlider *>("replaySeekSlider");
  auto *startDate = tab.findChild<QDateEdit *>("replayStartDateEdit");
  auto *endDate = tab.findChild<QDateEdit *>("replayEndDateEdit");
  auto *capital =
      tab.findChild<QDoubleSpinBox *>("replayInitialCapitalSpinBox");
  auto *symbol = tab.findChild<QComboBox *>("replaySymbolCombo");
  auto *schema = tab.findChild<QComboBox *>("replaySchemaCombo");
  auto *trades = tab.findChild<QTableWidget *>("replayTradeLogTable");
  auto *cash = tab.findChild<QLabel *>("replayCashLabel");
  auto *chart = tab.findChild<bte::frontend::QtChartsCandlestickView *>(
      "replayCandlestickChartView");
  QVERIFY(load && status && title && seek && startDate && endDate && capital &&
          symbol && schema && trades && cash && chart);
  QVERIFY(bte::test::waitUntil([load] { return load->isEnabled(); }));
  bte::bindings::testing::blockNextReplayPreviewUntilCancelled();
  load->click();
  QVERIFY(bte::test::waitUntil(
      [] { return bte::bindings::testing::replayPreviewWorkerStarted(); }));

  tab.openResult(QString::fromStdString(multiDayMultiFillResultId_));
  QVERIFY(bte::test::waitUntil([&] {
    return status->text().startsWith("Result ") && seek->maximum() == 519;
  }));
  seek->setValue(12);
  QCOMPARE(trades->rowCount(), 4);
  const auto openedTitle = title->text();
  const auto openedStatus = status->text();
  const auto openedCash = cash->text();
  const auto openedDescription = chart->accessibleDescription();
  QCOMPARE(bte::bindings::testing::replayPreviewRequestCount(), 1U);

  startDate->setDate(startDate->date().addDays(1));
  endDate->setDate(endDate->date().addDays(2));
  capital->setValue(capital->value() + 1);
  if (symbol->count() > 1) {
    symbol->setCurrentIndex((symbol->currentIndex() + 1) % symbol->count());
  }
  schema->setCurrentIndex((schema->currentIndex() + 1) % schema->count());
  QCoreApplication::processEvents();
  QCOMPARE(title->text(), openedTitle);
  QCOMPARE(status->text(), openedStatus);
  QCOMPARE(cash->text(), openedCash);
  QCOMPARE(seek->maximum(), 519);
  QCOMPARE(seek->value(), 12);
  QCOMPARE(trades->rowCount(), 4);
  QCOMPARE(chart->candleCount(), 13U);
  QCOMPARE(chart->markerCount(), 4U);
  QCOMPARE(chart->accessibleDescription(), openedDescription);
  QCOMPARE(bte::bindings::testing::replayPreviewRequestCount(), 1U);
  bte::bindings::testing::clearReplayPreviewRequestHooks();
}

} // namespace

QTEST_MAIN(ResultReplayTabTest)

#include "UnitTest_ResultReplayTab.moc"

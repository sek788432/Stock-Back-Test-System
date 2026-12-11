#include "Bte/Frontend/ReplayTab.h"
#include "ReplayPreviewRequestsTestHooks.h"

#include "Bte/Bindings/ReplayDataLoader.h"
#include "Bte/Core/Digest.h"
#include "Bte/Frontend/QtChartsCandlestickView.h"

#include "ColorContrastTest.h"
#include "ReplayDataLoaderTestHooks.h"
#include "WaitUntil.h"

#include <QAccessible>
#include <QApplication>
#include <QChart>
#include <QChartView>
#include <QComboBox>
#include <QDateEdit>
#include <QDateTimeAxis>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QGroupBox>
#include <QImage>
#include <QLabel>
#include <QMouseEvent>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QShowEvent>
#include <QSlider>
#include <QSplitter>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QToolButton>
#include <QtGlobal>

#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

namespace {

bool loadPreview(bte::frontend::ReplayTab &tab) {
  auto *button = tab.findChild<QPushButton *>("replayLoadButton");
  if (button == nullptr) {
    return false;
  }
  QTest::mouseClick(button, Qt::LeftButton);
  QElapsedTimer timer;
  timer.start();
  while (!button->isEnabled() && timer.elapsed() < 5000) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    QTest::qWait(10);
  }
  return button->isEnabled();
}

class ScopedReplayCsvDirectoryOverride final {
public:
  explicit ScopedReplayCsvDirectoryOverride(std::filesystem::path directory) {
    bte::bindings::testing::setReplayCsvDataDirectoryForTests(
        std::move(directory));
  }

  ~ScopedReplayCsvDirectoryOverride() {
    bte::bindings::testing::clearReplayCsvDataDirectoryForTests();
  }

  ScopedReplayCsvDirectoryOverride(const ScopedReplayCsvDirectoryOverride &) =
      delete;
  ScopedReplayCsvDirectoryOverride &
  operator=(const ScopedReplayCsvDirectoryOverride &) = delete;
};

class ScopedCurrentDirectory final {
public:
  explicit ScopedCurrentDirectory(const std::filesystem::path &path)
      : previous_{std::filesystem::current_path()} {
    std::filesystem::current_path(path);
  }

  ~ScopedCurrentDirectory() {
    std::error_code ignored;
    std::filesystem::current_path(previous_, ignored);
  }

  ScopedCurrentDirectory(const ScopedCurrentDirectory &) = delete;
  ScopedCurrentDirectory &operator=(const ScopedCurrentDirectory &) = delete;
  ScopedCurrentDirectory(ScopedCurrentDirectory &&) = delete;
  ScopedCurrentDirectory &operator=(ScopedCurrentDirectory &&) = delete;

private:
  std::filesystem::path previous_;
};

[[nodiscard]] bool writeHourlyReplaySource(const std::filesystem::path &root) {
  const auto sourceDirectory = root / "StockData" / "Extracted";
  std::filesystem::create_directories(sourceDirectory);
  const std::string csv = "symbol,ts,open,high,low,close,volume\n"
                          "AAPL,2024-01-01T10:00:00Z,100,102,99,101,100\n";
  std::ofstream source{sourceDirectory / "AAPL.csv", std::ios::binary};
  source << csv;
  std::ofstream symbols{sourceDirectory.parent_path() / "Symbols.txt",
                        std::ios::binary};
  symbols << "AAPL\n";
  std::ofstream manifest{sourceDirectory / "SourceManifest.btesource",
                         std::ios::binary};
  manifest << "BTE-SOURCE-MANIFEST-V1\n"
           << "file=AAPL.csv|ohlcv-1h|" << bte::core::sha256(csv) << '\n';
  return source.good() && symbols.good() && manifest.good();
}

class ReplayTabTest final : public QObject {
  Q_OBJECT

private slots:
  void setupToggleShowsAContrastingKeyboardFocusIndicator();
  void replayPageShowsAContrastingKeyboardFocusIndicator();
  void replayPageFocusIndicatorTracksKeyboardFocusLoss();
  void replayPageShowEventPreservesFocusIndicator();
  void replayPageFocusIndicatorDoesNotMaskAccessibleChildHitTesting();
  void replayTransportButtonBorderMeetsTheControlContrastTarget();
  void replayProgressIndicatorMeetsTheControlContrastTarget();
  void splitterHandleMeetsTheControlContrastTarget();
  void expandedSetupKeepsControlsReachableAtWindowSizes();
  void previewLoadsOnlyOnExplicitRequestAndReportsFailure();
  void cancelingPreviewForSettingsChangeRestoresLoadButton();
  void cancelingPreviewForResultOpenRestoresLoadButton();
  void unavailableCatalogKeepsLoadDisabledAfterSettingsChange();
  void reportsAnUnavailableSymbolCatalog();
  void selectsAaplWhenTheSourceCatalogContainsIt();
  void exposesReplaySetupControls();
  void unsupportedSourcesDisableReplaySetup();
  void unavailableSourceCatalogDisablesReplaySetup();
  void exactResultIdStartsOwnedAsynchronousOpen();
  void exposesPlaybackControls();
  void zoomAwayFromNewestEnablesFollowLatestButton();
  void exposesChartAndPortfolioPlaceholders();
  void stepForwardAppendsOneCandle();
  void stepForwardUpdatesPortfolioSnapshot();
  void stepBackRewindsChartAndPortfolioSnapshot();
  void loadReplayResetsPlaybackAndPortfolioSnapshot();
  void initialCapitalChangeUpdatesPortfolioSnapshot();
  void playAdvancesReplay();
  void pauseStopsReplayAdvance();
  void speedSelectionsUpdatePlaybackInterval();
  void keyboardControlsStepAndTogglePlayback();
  void emptyAndCompletedPlaybackBoundariesRemainStable();
  void playbackControlsReflectLoadedAndReachedReplayState();
  void chartFirstLayoutIsCollapsibleAdjustableAndUsesMostOfTheViewport();
  void expandedSetupFitsAndCanBeReachedAtSupportedWindowSizes();
  void collapsedSetupKeepsModeSourceAndResultStatusVisible();
  void chartAndDetailsCanBeResizedByDraggingSplitterHandle();
  void rendersNonBlankReplaySnapshot();
  void compactViewportCanScrollToTradeLog();
};

void ReplayTabTest::exposesReplaySetupControls() {
  QTemporaryDir temporary;
  QVERIFY(temporary.isValid());
  const auto sourceDirectory =
      std::filesystem::path{temporary.path().toStdString()} / "StockData" /
      "Extracted";
  std::filesystem::create_directories(sourceDirectory);
  const std::string hourlyCsv =
      "symbol,ts,open,high,low,close,volume\n"
      "AAPL,2024-01-01T10:00:00Z,100,102,99,101,100\n";
  const std::string dailyCsv =
      "symbol,ts,open,high,low,close,volume\n"
      "MSFT,2024-01-01T00:00:00Z,200,203,199,202,500\n";
  const std::string unsupportedCsv =
      "symbol,ts,open,high,low,close,volume\n"
      "SPY,2024-01-01T10:00:00Z,300,303,299,302,1000\n";
  {
    std::ofstream output{sourceDirectory / "AAPL.csv", std::ios::binary};
    output << hourlyCsv;
  }
  {
    std::ofstream output{sourceDirectory / "MSFT.csv", std::ios::binary};
    output << dailyCsv;
  }
  {
    std::ofstream output{sourceDirectory / "SPY.csv", std::ios::binary};
    output << unsupportedCsv;
  }
  {
    std::ofstream symbols{sourceDirectory.parent_path() / "Symbols.txt",
                          std::ios::binary};
    symbols << "AAPL\nMSFT\nSPY\n";
  }
  {
    std::ofstream manifest{sourceDirectory / "SourceManifest.btesource",
                           std::ios::binary};
    manifest << "BTE-SOURCE-MANIFEST-V1\n"
             << "file=AAPL.csv|ohlcv-1h|" << bte::core::sha256(hourlyCsv)
             << '\n'
             << "file=MSFT.csv|ohlcv-1d|" << bte::core::sha256(dailyCsv) << '\n'
             << "file=SPY.csv|ohlcv-1m|" << bte::core::sha256(unsupportedCsv)
             << '\n';
  }
  const ScopedCurrentDirectory currentDirectory{temporary.path().toStdString()};
  const bte::frontend::ReplayTab tab;

  QVERIFY(tab.findChild<QComboBox *>("replaySymbolCombo") != nullptr);
  auto *symbolCombo = tab.findChild<QComboBox *>("replaySymbolCombo");
  QVERIFY(symbolCombo != nullptr);
  QCOMPARE(symbolCombo->count(), 2);
  QCOMPARE(symbolCombo->itemText(0), QString{"AAPL"});
  QCOMPARE(symbolCombo->itemText(1), QString{"MSFT"});
  const auto *schemaCombo = tab.findChild<QComboBox *>("replaySchemaCombo");
  QVERIFY(schemaCombo != nullptr);
  QCOMPARE(symbolCombo->currentData(Qt::UserRole).toString(),
           QString{"ohlcv-1h"});
  QCOMPARE(schemaCombo->count(), 2);
  QCOMPARE(schemaCombo->itemText(0), QString{"ohlcv-1d"});
  QCOMPARE(schemaCombo->itemText(1), QString{"ohlcv-1h"});
  symbolCombo->setCurrentIndex(1);
  QCOMPARE(symbolCombo->currentData(Qt::UserRole).toString(),
           QString{"ohlcv-1d"});
  QCOMPARE(schemaCombo->count(), 1);
  QCOMPARE(schemaCombo->itemText(0), QString{"ohlcv-1d"});
  symbolCombo->setCurrentIndex(0);
  QCOMPARE(schemaCombo->count(), 2);
  QCOMPARE(schemaCombo->itemText(1), QString{"ohlcv-1h"});
  QVERIFY(tab.findChild<QDateEdit *>("replayStartDateEdit") != nullptr);
  QVERIFY(tab.findChild<QDateEdit *>("replayEndDateEdit") != nullptr);
  QVERIFY(tab.findChild<QDoubleSpinBox *>("replayInitialCapitalSpinBox") !=
          nullptr);
  QVERIFY(tab.findChild<QPushButton *>("replayLoadButton") != nullptr);
  QVERIFY(tab.findChild<QComboBox *>("replayResultCombo") != nullptr);
  QVERIFY(tab.findChild<QComboBox *>("replayResultTimeframeCombo") != nullptr);
  QVERIFY(tab.findChild<QPushButton *>("replayOpenResultButton") != nullptr);
  QVERIFY(tab.findChild<QLabel *>("replayResultStatusLabel") != nullptr);
  const auto *previewLabel =
      tab.findChild<QLabel *>("replayBarOnlyPreviewLabel");
  QVERIFY(previewLabel != nullptr);
  QVERIFY(previewLabel->text().contains("no fills or portfolio accounting"));
}

void ReplayTabTest::unsupportedSourcesDisableReplaySetup() {
  QTemporaryDir temporary;
  QVERIFY(temporary.isValid());
  const auto sourceDirectory =
      std::filesystem::path{temporary.path().toStdString()} / "StockData" /
      "Extracted";
  std::filesystem::create_directories(sourceDirectory);
  {
    std::ofstream csv{sourceDirectory / "SPY.csv", std::ios::binary};
    csv << "symbol,ts,open,high,low,close,volume,schemaName\n"
           "SPY,2024-01-01T10:00:00Z,300,303,299,302,1000,ohlcv-1m\n";
  }
  {
    std::ofstream symbols{sourceDirectory.parent_path() / "Symbols.txt",
                          std::ios::binary};
    symbols << "SPY\n";
  }
  const ScopedCurrentDirectory currentDirectory{temporary.path().toStdString()};
  const bte::frontend::ReplayTab tab;
  const auto *symbolCombo = tab.findChild<QComboBox *>("replaySymbolCombo");
  const auto *schemaCombo = tab.findChild<QComboBox *>("replaySchemaCombo");
  const auto *loadButton = tab.findChild<QPushButton *>("replayLoadButton");

  QVERIFY(symbolCombo != nullptr);
  QVERIFY(schemaCombo != nullptr);
  QVERIFY(loadButton != nullptr);
  QCOMPARE(symbolCombo->currentText(), QString{"No supported CSV sources"});
  QVERIFY(!symbolCombo->isEnabled());
  QVERIFY(!schemaCombo->isEnabled());
  QVERIFY(!loadButton->isEnabled());
}

void ReplayTabTest::unavailableSourceCatalogDisablesReplaySetup() {
  QTemporaryDir temporary;
  QVERIFY(temporary.isValid());
  const auto sourceDirectory =
      std::filesystem::path{temporary.path().toStdString()} / "StockData" /
      "Extracted";
  std::filesystem::create_directories(sourceDirectory);
  {
    std::ofstream csv{sourceDirectory / "BROKEN.csv", std::ios::binary};
    csv << "invalid,csv,header\n";
  }
  {
    std::ofstream symbols{sourceDirectory.parent_path() / "Symbols.txt",
                          std::ios::binary};
    symbols << "BROKEN\n";
  }
  const ScopedCurrentDirectory currentDirectory{temporary.path().toStdString()};
  const bte::frontend::ReplayTab tab;
  const auto *symbolCombo = tab.findChild<QComboBox *>("replaySymbolCombo");
  const auto *schemaCombo = tab.findChild<QComboBox *>("replaySchemaCombo");
  const auto *loadButton = tab.findChild<QPushButton *>("replayLoadButton");

  QVERIFY(symbolCombo != nullptr);
  QVERIFY(schemaCombo != nullptr);
  QVERIFY(loadButton != nullptr);
  QCOMPARE(symbolCombo->currentText(), QString{"Source catalog unavailable"});
  QVERIFY(!symbolCombo->isEnabled());
  QVERIFY(!schemaCombo->isEnabled());
  QVERIFY(!loadButton->isEnabled());
}

void ReplayTabTest::exactResultIdStartsOwnedAsynchronousOpen() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto root = std::filesystem::path{directory.path().toStdString()};
  bte::frontend::ReplayTab tab{root / "Results", root / "Data"};
  auto *selector = tab.findChild<QComboBox *>("replayResultCombo");
  auto *status = tab.findChild<QLabel *>("replayResultStatusLabel");
  QVERIFY(selector != nullptr);
  QVERIFY(status != nullptr);

  const QString resultId{"0123456789abcdef0123456789abcdef"};
  tab.openResult(resultId);
  QCOMPARE(selector->currentText(), resultId);
  QVERIFY(bte::test::waitUntil(
      [status] { return status->text().contains("Cannot open result"); }));
}

void ReplayTabTest::exposesPlaybackControls() {
  const bte::frontend::ReplayTab tab;

  QVERIFY(tab.findChild<QToolButton *>("replayStepBackButton") != nullptr);
  const auto *stepBack = tab.findChild<QToolButton *>("replayStepBackButton");
  const auto *playPause = tab.findChild<QToolButton *>("replayPlayPauseButton");
  const auto *stepForward =
      tab.findChild<QToolButton *>("replayStepForwardButton");
  QVERIFY(stepBack != nullptr);
  QVERIFY(playPause != nullptr);
  QVERIFY(stepForward != nullptr);
  QCOMPARE(stepBack->accessibleName(), QString{"Step back"});
  QCOMPARE(playPause->accessibleName(), QString{"Play"});
  QCOMPARE(stepForward->accessibleName(), QString{"Step forward"});

  const auto *speedCombo = tab.findChild<QComboBox *>("replaySpeedCombo");
  QVERIFY(speedCombo != nullptr);
  QCOMPARE(speedCombo->count(), 4);
  QCOMPARE(speedCombo->itemText(0), QString{"1x"});
  QCOMPARE(speedCombo->itemText(1), QString{"5x"});
  QCOMPARE(speedCombo->itemText(2), QString{"10x"});
  QCOMPARE(speedCombo->itemText(3), QString{"max"});

  QVERIFY(tab.findChild<QProgressBar *>("replayProgressBar") != nullptr);
  QVERIFY(tab.findChild<QSlider *>("replaySeekSlider") != nullptr);
  const auto *zoomOutButton =
      tab.findChild<QToolButton *>("replayZoomOutButton");
  const auto *zoomInButton = tab.findChild<QToolButton *>("replayZoomInButton");
  const auto *zoomResetButton =
      tab.findChild<QToolButton *>("replayZoomResetButton");
  QVERIFY(zoomOutButton != nullptr);
  QVERIFY(zoomInButton != nullptr);
  QVERIFY(zoomResetButton != nullptr);
  QCOMPARE(zoomOutButton->text(), QString{"Zoom out"});
  QCOMPARE(zoomInButton->text(), QString{"Zoom in"});
  QCOMPARE(zoomResetButton->text(), QString{"Reset zoom"});
  const auto *follow = tab.findChild<QToolButton *>("replayFollowLatestButton");
  const auto *fit = tab.findChild<QToolButton *>("replayFitReachedBarsButton");
  QVERIFY(follow != nullptr);
  QVERIFY(fit != nullptr);
  QCOMPARE(follow->text(), QString{"Follow latest"});
  QCOMPARE(fit->text(), QString{"Fit reached"});
  QVERIFY(!follow->accessibleName().isEmpty());
  QVERIFY(!fit->accessibleName().isEmpty());
}

void ReplayTabTest::zoomAwayFromNewestEnablesFollowLatestButton() {
  bte::frontend::ReplayTab tab;
  auto *chartView = tab.findChild<bte::frontend::QtChartsCandlestickView *>(
      "replayCandlestickChartView");
  auto *zoomIn = tab.findChild<QToolButton *>("replayZoomInButton");
  auto *follow = tab.findChild<QToolButton *>("replayFollowLatestButton");
  QVERIFY(chartView != nullptr);
  QVERIFY(zoomIn != nullptr);
  QVERIFY(follow != nullptr);
  QVERIFY(!follow->isEnabled());

  std::vector<bte::core::Bar> bars;
  bars.reserve(200);
  const auto start = bte::core::Timestamp{
      std::chrono::sys_days{std::chrono::year{2024} / 1 / 1}};
  for (auto index = 0; index < 200; ++index) {
    bars.push_back({.ts = start + std::chrono::hours{index},
                    .open = 100.0,
                    .high = 104.0,
                    .low = 98.0,
                    .close = 102.0,
                    .volume = 1'000.0});
  }
  chartView->setBarWindow(bars);
  tab.resize(1200, 800);
  tab.show();
  QVERIFY(QTest::qWaitForWindowExposed(&tab));
  for (auto pass = 0; pass < 20; ++pass) {
    QCoreApplication::processEvents();
  }
  QVERIFY(!follow->isEnabled());

  QTest::mouseClick(zoomIn, Qt::LeftButton);
  const auto zoomedSlots = chartView->visibleSlots();
  QVERIFY(zoomedSlots.end < bars.size());
  QVERIFY2(follow->isEnabled(),
           "Follow latest must be clickable when zoom hides the newest bar");
  auto *priceView = chartView->findChild<QChartView *>("replayChartView");
  QVERIFY(priceView != nullptr);
  auto *priceChart = priceView->chart();
  auto *timeAxis =
      qobject_cast<QDateTimeAxis *>(priceChart->axes(Qt::Horizontal).first());
  QVERIFY(timeAxis != nullptr);
  const auto zoomedSlotWidth =
      priceChart->plotArea().width() * 3'600'000.0 /
      static_cast<double>(timeAxis->min().msecsTo(timeAxis->max()));
  QTest::mouseClick(follow, Qt::LeftButton);
  for (auto pass = 0; pass < 20; ++pass) {
    QCoreApplication::processEvents();
  }
  const auto followedSlots = chartView->visibleSlots();
  QCOMPARE(followedSlots.end, bars.size());
  const auto followedSlotWidth =
      priceChart->plotArea().width() * 3'600'000.0 /
      static_cast<double>(timeAxis->min().msecsTo(timeAxis->max()));
  QVERIFY2(std::abs(followedSlotWidth - zoomedSlotWidth) < 0.05,
           "Follow latest must preserve the zoomed candle density");
  QVERIFY(!follow->isEnabled());
}

void ReplayTabTest::exposesChartAndPortfolioPlaceholders() {
  const bte::frontend::ReplayTab tab;

  QVERIFY(tab.findChild<QWidget *>("replayChartPanel") != nullptr);
  QVERIFY(tab.findChild<QScrollArea *>("replayScrollArea") != nullptr);
  const auto *chartView =
      tab.findChild<bte::frontend::QtChartsCandlestickView *>(
          "replayCandlestickChartView");
  QVERIFY(chartView != nullptr);
  QCOMPARE(chartView->candleCount(), 0U);
  QVERIFY(tab.findChild<QLabel *>("replayVolumePlaceholder") == nullptr);
  QVERIFY(tab.findChild<QLabel *>("replayCashLabel") != nullptr);
  QVERIFY(tab.findChild<QLabel *>("replayPositionLabel") != nullptr);
  QVERIFY(tab.findChild<QLabel *>("replayMarketValueLabel") != nullptr);
  QVERIFY(tab.findChild<QLabel *>("replayEquityLabel") != nullptr);
  QVERIFY(tab.findChild<QLabel *>("replayPnlLabel") != nullptr);
  QVERIFY(tab.findChild<QLabel *>("replayRealizedPnlLabel") != nullptr);
  QVERIFY(tab.findChild<QLabel *>("replayUnrealizedPnlLabel") != nullptr);
  QVERIFY(tab.findChild<QLabel *>("replayLastPriceLabel") != nullptr);
  QVERIFY(tab.findChild<QLabel *>("replayBarIndexLabel") != nullptr);
  QVERIFY(tab.findChild<QLabel *>("replayTradeLogTitle") != nullptr);
  QVERIFY(tab.findChild<QTableWidget *>("replayTradeLogTable") != nullptr);
}

void ReplayTabTest::playbackControlsReflectLoadedAndReachedReplayState() {
  bte::frontend::ReplayTab tab;
  auto *chartView = tab.findChild<bte::frontend::QtChartsCandlestickView *>(
      "replayCandlestickChartView");
  auto *emptyState = tab.findChild<QLabel *>("replayChartEmptyStateLabel");
  auto *stepBack = tab.findChild<QToolButton *>("replayStepBackButton");
  auto *playPause = tab.findChild<QToolButton *>("replayPlayPauseButton");
  auto *stepForward = tab.findChild<QToolButton *>("replayStepForwardButton");
  auto *seekSlider = tab.findChild<QSlider *>("replaySeekSlider");
  auto *zoomOut = tab.findChild<QToolButton *>("replayZoomOutButton");
  auto *zoomIn = tab.findChild<QToolButton *>("replayZoomInButton");
  auto *zoomReset = tab.findChild<QToolButton *>("replayZoomResetButton");
  QVERIFY(chartView && emptyState && stepBack && playPause && stepForward &&
          seekSlider && zoomOut && zoomIn && zoomReset);
  QVERIFY(!stepBack->isEnabled());
  QVERIFY(!playPause->isEnabled());
  QVERIFY(!stepForward->isEnabled());
  QVERIFY(!seekSlider->isEnabled());
  QVERIFY(!zoomOut->isEnabled());
  QVERIFY(!zoomIn->isEnabled());
  QVERIFY(!zoomReset->isEnabled());

  QVERIFY(loadPreview(tab));
  QCOMPARE(chartView->candleCount(), 0U);
  QVERIFY(emptyState->text().contains("Press Play or Step forward"));
  QVERIFY(!stepBack->isEnabled());
  QVERIFY(playPause->isEnabled());
  QVERIFY(stepForward->isEnabled());
  QVERIFY(!seekSlider->isEnabled());
  QVERIFY(!zoomOut->isEnabled());
  QVERIFY(!zoomIn->isEnabled());
  QVERIFY(!zoomReset->isEnabled());

  QTest::mouseClick(stepForward, Qt::LeftButton);

  QCOMPARE(chartView->candleCount(), 1U);
  QVERIFY(emptyState->isHidden());
  QVERIFY(stepBack->isEnabled());
  QVERIFY(playPause->isEnabled());
  QVERIFY(stepForward->isEnabled());
  QVERIFY(zoomOut->isEnabled());
  QVERIFY(zoomIn->isEnabled());
  QVERIFY(zoomReset->isEnabled());

  QTest::mouseClick(stepBack, Qt::LeftButton);

  QCOMPARE(chartView->candleCount(), 0U);
  QVERIFY(!emptyState->isHidden());
  QVERIFY(!stepBack->isEnabled());
  QVERIFY(playPause->isEnabled());
  QVERIFY(stepForward->isEnabled());
  QVERIFY(!zoomOut->isEnabled());
  QVERIFY(!zoomIn->isEnabled());
  QVERIFY(!zoomReset->isEnabled());
}

void ReplayTabTest::stepForwardAppendsOneCandle() {
  bte::frontend::ReplayTab tab;
  QVERIFY(loadPreview(tab));

  auto *stepForwardButton =
      tab.findChild<QToolButton *>("replayStepForwardButton");
  auto *chartView = tab.findChild<bte::frontend::QtChartsCandlestickView *>(
      "replayCandlestickChartView");
  auto *progress = tab.findChild<QProgressBar *>("replayProgressBar");
  auto *fit = tab.findChild<QToolButton *>("replayFitReachedBarsButton");
  QVERIFY(stepForwardButton != nullptr);
  QVERIFY(chartView != nullptr);
  QVERIFY(progress != nullptr);
  QVERIFY(fit != nullptr);

  QCOMPARE(chartView->candleCount(), 0U);
  QCOMPARE(progress->value(), 0);

  QTest::mouseClick(stepForwardButton, Qt::LeftButton);

  QCOMPARE(chartView->candleCount(), 1U);
  QVERIFY(progress->value() > 0);
  QVERIFY(fit->isEnabled());
  QTest::mouseClick(fit, Qt::LeftButton);
  QCOMPARE(chartView->candleCount(), 1U);
}

void ReplayTabTest::stepForwardUpdatesPortfolioSnapshot() {
  bte::frontend::ReplayTab tab;
  QVERIFY(loadPreview(tab));

  auto *stepForwardButton =
      tab.findChild<QToolButton *>("replayStepForwardButton");
  auto *cashLabel = tab.findChild<QLabel *>("replayCashLabel");
  auto *positionLabel = tab.findChild<QLabel *>("replayPositionLabel");
  auto *marketValueLabel = tab.findChild<QLabel *>("replayMarketValueLabel");
  auto *equityLabel = tab.findChild<QLabel *>("replayEquityLabel");
  auto *pnlLabel = tab.findChild<QLabel *>("replayPnlLabel");
  auto *realizedPnlLabel = tab.findChild<QLabel *>("replayRealizedPnlLabel");
  auto *unrealizedPnlLabel =
      tab.findChild<QLabel *>("replayUnrealizedPnlLabel");
  auto *lastPriceLabel = tab.findChild<QLabel *>("replayLastPriceLabel");
  auto *barIndexLabel = tab.findChild<QLabel *>("replayBarIndexLabel");
  QVERIFY(stepForwardButton != nullptr);
  QVERIFY(cashLabel != nullptr);
  QVERIFY(positionLabel != nullptr);
  QVERIFY(marketValueLabel != nullptr);
  QVERIFY(equityLabel != nullptr);
  QVERIFY(pnlLabel != nullptr);
  QVERIFY(realizedPnlLabel != nullptr);
  QVERIFY(unrealizedPnlLabel != nullptr);
  QVERIFY(lastPriceLabel != nullptr);
  QVERIFY(barIndexLabel != nullptr);

  QVERIFY(!cashLabel->text().contains("--"));
  QCOMPARE(positionLabel->text(), QString{"Position: 0"});
  QCOMPARE(marketValueLabel->text(), QString{"Market: $0.00"});
  QVERIFY(equityLabel->text().contains("$100,000.00"));
  QCOMPARE(pnlLabel->text(), QString{"PnL: $0.00"});
  QCOMPARE(realizedPnlLabel->text(), QString{"Realized P/L: $0.00"});
  QCOMPARE(unrealizedPnlLabel->text(), QString{"Unrealized P/L: $0.00"});
  QCOMPARE(lastPriceLabel->text(), QString{"Last: --"});
  QVERIFY(barIndexLabel->text().startsWith("Bar: 0/"));

  QTest::mouseClick(stepForwardButton, Qt::LeftButton);
  const auto firstLastPrice = lastPriceLabel->text();

  QVERIFY(!firstLastPrice.contains("--"));
  QVERIFY(barIndexLabel->text().startsWith("Bar: 1/"));

  QTest::mouseClick(stepForwardButton, Qt::LeftButton);
  QVERIFY(lastPriceLabel->text() != firstLastPrice);
  QVERIFY(barIndexLabel->text().startsWith("Bar: 2/"));
}

void ReplayTabTest::stepBackRewindsChartAndPortfolioSnapshot() {
  bte::frontend::ReplayTab tab;
  QVERIFY(loadPreview(tab));

  auto *stepForwardButton =
      tab.findChild<QToolButton *>("replayStepForwardButton");
  auto *stepBackButton = tab.findChild<QToolButton *>("replayStepBackButton");
  auto *chartView = tab.findChild<bte::frontend::QtChartsCandlestickView *>(
      "replayCandlestickChartView");
  auto *lastPriceLabel = tab.findChild<QLabel *>("replayLastPriceLabel");
  auto *barIndexLabel = tab.findChild<QLabel *>("replayBarIndexLabel");
  QVERIFY(stepForwardButton != nullptr);
  QVERIFY(stepBackButton != nullptr);
  QVERIFY(chartView != nullptr);
  QVERIFY(lastPriceLabel != nullptr);
  QVERIFY(barIndexLabel != nullptr);

  QTest::mouseClick(stepForwardButton, Qt::LeftButton);
  const auto firstLastPrice = lastPriceLabel->text();
  QTest::mouseClick(stepForwardButton, Qt::LeftButton);
  QVERIFY(lastPriceLabel->text() != firstLastPrice);
  QCOMPARE(chartView->candleCount(), 2U);
  QVERIFY(barIndexLabel->text().startsWith("Bar: 2/"));

  QTest::mouseClick(stepBackButton, Qt::LeftButton);

  QCOMPARE(chartView->candleCount(), 1U);
  QCOMPARE(lastPriceLabel->text(), firstLastPrice);
  QVERIFY(barIndexLabel->text().startsWith("Bar: 1/"));

  QTest::mouseClick(stepBackButton, Qt::LeftButton);

  QCOMPARE(chartView->candleCount(), 0U);
  QCOMPARE(lastPriceLabel->text(), QString{"Last: --"});
  QVERIFY(barIndexLabel->text().startsWith("Bar: 0/"));
}

void ReplayTabTest::loadReplayResetsPlaybackAndPortfolioSnapshot() {
  bte::frontend::ReplayTab tab;
  QVERIFY(loadPreview(tab));

  auto *stepForwardButton =
      tab.findChild<QToolButton *>("replayStepForwardButton");
  auto *loadButton = tab.findChild<QPushButton *>("replayLoadButton");
  auto *chartView = tab.findChild<bte::frontend::QtChartsCandlestickView *>(
      "replayCandlestickChartView");
  auto *progress = tab.findChild<QProgressBar *>("replayProgressBar");
  auto *lastPriceLabel = tab.findChild<QLabel *>("replayLastPriceLabel");
  auto *barIndexLabel = tab.findChild<QLabel *>("replayBarIndexLabel");
  auto *tradeLog = tab.findChild<QTableWidget *>("replayTradeLogTable");
  QVERIFY(stepForwardButton != nullptr);
  QVERIFY(loadButton != nullptr);
  QVERIFY(chartView != nullptr);
  QVERIFY(progress != nullptr);
  QVERIFY(lastPriceLabel != nullptr);
  QVERIFY(barIndexLabel != nullptr);
  QVERIFY(tradeLog != nullptr);

  QTest::mouseClick(stepForwardButton, Qt::LeftButton);
  QTest::mouseClick(stepForwardButton, Qt::LeftButton);
  QCOMPARE(chartView->candleCount(), 2U);
  QVERIFY(progress->value() > 0);
  QVERIFY(!lastPriceLabel->text().contains("--"));

  QVERIFY(loadPreview(tab));

  QCOMPARE(chartView->candleCount(), 0U);
  QCOMPARE(progress->value(), 0);
  QCOMPARE(lastPriceLabel->text(), QString{"Last: --"});
  QVERIFY(barIndexLabel->text().startsWith("Bar: 0/"));
  QCOMPARE(tradeLog->rowCount(), 0);
}

void ReplayTabTest::initialCapitalChangeUpdatesPortfolioSnapshot() {
  bte::frontend::ReplayTab tab;

  auto *initialCapital =
      tab.findChild<QDoubleSpinBox *>("replayInitialCapitalSpinBox");
  auto *cashLabel = tab.findChild<QLabel *>("replayCashLabel");
  auto *equityLabel = tab.findChild<QLabel *>("replayEquityLabel");
  auto *pnlLabel = tab.findChild<QLabel *>("replayPnlLabel");
  QVERIFY(initialCapital != nullptr);
  QVERIFY(cashLabel != nullptr);
  QVERIFY(equityLabel != nullptr);
  QVERIFY(pnlLabel != nullptr);

  initialCapital->setValue(250'000.0);

  QCOMPARE(cashLabel->text(), QString{"Cash: $250,000.00"});
  QCOMPARE(equityLabel->text(), QString{"Equity: $250,000.00"});
  QCOMPARE(pnlLabel->text(), QString{"PnL: $0.00"});
}

void ReplayTabTest::playAdvancesReplay() {
  bte::frontend::ReplayTab tab;
  tab.show();
  QVERIFY(loadPreview(tab));

  auto *speedCombo = tab.findChild<QComboBox *>("replaySpeedCombo");
  auto *playPauseButton = tab.findChild<QToolButton *>("replayPlayPauseButton");
  auto *chartView = tab.findChild<bte::frontend::QtChartsCandlestickView *>(
      "replayCandlestickChartView");
  auto *progress = tab.findChild<QProgressBar *>("replayProgressBar");
  QVERIFY(speedCombo != nullptr);
  QVERIFY(playPauseButton != nullptr);
  QVERIFY(chartView != nullptr);
  QVERIFY(progress != nullptr);

  speedCombo->setCurrentText("10x");
  QTest::mouseClick(playPauseButton, Qt::LeftButton);
  QCOMPARE(playPauseButton->accessibleName(), QString{"Pause"});

  QVERIFY(bte::test::waitUntil(
      [&chartView] { return chartView->candleCount() > 1U; },
      std::chrono::milliseconds{1'000}));
  QVERIFY(progress->value() > 0);
}

void ReplayTabTest::pauseStopsReplayAdvance() {
  bte::frontend::ReplayTab tab;
  tab.show();
  QVERIFY(loadPreview(tab));

  auto *speedCombo = tab.findChild<QComboBox *>("replaySpeedCombo");
  auto *playPauseButton = tab.findChild<QToolButton *>("replayPlayPauseButton");
  auto *chartView = tab.findChild<bte::frontend::QtChartsCandlestickView *>(
      "replayCandlestickChartView");
  QVERIFY(speedCombo != nullptr);
  QVERIFY(playPauseButton != nullptr);
  QVERIFY(chartView != nullptr);

  speedCombo->setCurrentText("10x");
  QTest::mouseClick(playPauseButton, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil(
      [&chartView] { return chartView->candleCount() > 2U; },
      std::chrono::milliseconds{1'000}));

  QTest::mouseClick(playPauseButton, Qt::LeftButton);
  QCOMPARE(playPauseButton->accessibleName(), QString{"Play"});
  const auto pausedCount = chartView->candleCount();
  QTest::qWait(250);

  QCOMPARE(chartView->candleCount(), pausedCount);
}

void ReplayTabTest::speedSelectionsUpdatePlaybackInterval() {
  bte::frontend::ReplayTab tab;
  auto *speedCombo = tab.findChild<QComboBox *>("replaySpeedCombo");
  auto *timer = tab.findChild<QTimer *>("replayPlaybackTimer");
  QVERIFY(speedCombo != nullptr);
  QVERIFY(timer != nullptr);

  speedCombo->setCurrentText("5x");
  QCOMPARE(timer->interval(), 200);
  speedCombo->setCurrentText("10x");
  QCOMPARE(timer->interval(), 100);
  speedCombo->setCurrentText("max");
  QCOMPARE(timer->interval(), 0);
  speedCombo->setCurrentText("1x");
  QCOMPARE(timer->interval(), 1000);
}

void ReplayTabTest::keyboardControlsStepAndTogglePlayback() {
  bte::frontend::ReplayTab tab;
  tab.show();
  QVERIFY(loadPreview(tab));
  tab.activateWindow();
  tab.setFocus();
  QCoreApplication::processEvents();
  auto *chartView = tab.findChild<bte::frontend::QtChartsCandlestickView *>(
      "replayCandlestickChartView");
  auto *timer = tab.findChild<QTimer *>("replayPlaybackTimer");
  QVERIFY(chartView != nullptr);
  QVERIFY(timer != nullptr);

  QTest::keyClick(&tab, Qt::Key_Right);
  QCOMPARE(chartView->candleCount(), 1U);
  QTest::keyClick(&tab, Qt::Key_Left);
  QCOMPARE(chartView->candleCount(), 0U);
  QTest::keyClick(&tab, Qt::Key_Space);
  QVERIFY(timer->isActive());
  QTest::keyClick(&tab, Qt::Key_Space);
  QVERIFY(!timer->isActive());
}

void ReplayTabTest::emptyAndCompletedPlaybackBoundariesRemainStable() {
  bte::frontend::ReplayTab tab;
  auto *schemaCombo = tab.findChild<QComboBox *>("replaySchemaCombo");
  auto *startDate = tab.findChild<QDateEdit *>("replayStartDateEdit");
  auto *endDate = tab.findChild<QDateEdit *>("replayEndDateEdit");
  auto *stepBackButton = tab.findChild<QToolButton *>("replayStepBackButton");
  auto *stepForwardButton =
      tab.findChild<QToolButton *>("replayStepForwardButton");
  auto *playPauseButton = tab.findChild<QToolButton *>("replayPlayPauseButton");
  auto *chartView = tab.findChild<bte::frontend::QtChartsCandlestickView *>(
      "replayCandlestickChartView");
  QVERIFY(schemaCombo != nullptr);
  QVERIFY(startDate != nullptr);
  QVERIFY(endDate != nullptr);
  QVERIFY(stepBackButton != nullptr);
  QVERIFY(stepForwardButton != nullptr);
  QVERIFY(playPauseButton != nullptr);
  QVERIFY(chartView != nullptr);

  schemaCombo->setCurrentText("ohlcv-1d");
  startDate->setDate(QDate{2018, 5, 1});
  endDate->setDate(QDate{2018, 5, 1});
  QVERIFY(loadPreview(tab));
  QCOMPARE(chartView->candleCount(), 0U);

  QTest::mouseClick(stepBackButton, Qt::LeftButton);
  QCOMPARE(chartView->candleCount(), 0U);
  QTest::mouseClick(stepForwardButton, Qt::LeftButton);
  QCOMPARE(chartView->candleCount(), 1U);
  QTest::mouseClick(stepForwardButton, Qt::LeftButton);
  QCOMPARE(chartView->candleCount(), 1U);

  QTest::mouseClick(playPauseButton, Qt::LeftButton);
  QCOMPARE(chartView->candleCount(), 1U);
  QCOMPARE(playPauseButton->text(), QString{"Play"});

  startDate->setDate(QDate{2035, 1, 1});
  endDate->setDate(QDate{2035, 1, 1});
  QVERIFY(loadPreview(tab));
  QCOMPARE(chartView->candleCount(), 0U);
  QTest::mouseClick(playPauseButton, Qt::LeftButton);
  QCOMPARE(chartView->candleCount(), 0U);
  QCOMPARE(playPauseButton->text(), QString{"Play"});
}

void ReplayTabTest::rendersNonBlankReplaySnapshot() {
  bte::frontend::ReplayTab tab;
  tab.resize(1200, 760);
  tab.show();
  QTest::qWait(100);

  const QImage snapshot =
      tab.grab().toImage().convertToFormat(QImage::Format_RGB32);
  QVERIFY(!snapshot.isNull());
  QVERIFY(snapshot.width() >= 1100);
  QVERIFY(snapshot.height() >= 700);

  const QRgb firstPixel = snapshot.pixel(0, 0);
  auto differentPixels = 0;
  for (int y = 0; y < snapshot.height(); y += 20) {
    for (int x = 0; x < snapshot.width(); x += 20) {
      if (snapshot.pixel(x, y) != firstPixel) {
        ++differentPixels;
      }
    }
  }
  QVERIFY(differentPixels > 20);

  if (qEnvironmentVariableIsSet("BTE_REPLAY_SNAPSHOT_PATH")) {
    QVERIFY(snapshot.save(qEnvironmentVariable("BTE_REPLAY_SNAPSHOT_PATH")));
  }
}

void ReplayTabTest::
    chartFirstLayoutIsCollapsibleAdjustableAndUsesMostOfTheViewport() {
  bte::frontend::ReplayTab tab;
  auto *setup = tab.findChild<QGroupBox *>("replaySetupBox");
  auto *setupToggle = tab.findChild<QToolButton *>("replaySetupToggleButton");
  auto *splitter = tab.findChild<QSplitter *>("replayChartTradeSplitter");
  auto *chartPanel = tab.findChild<QWidget *>("replayChartPanel");
  auto *tradeLogPanel = tab.findChild<QWidget *>("replayTradeLogPanel");
  auto *scrollArea = tab.findChild<QScrollArea *>("replayScrollArea");
  QVERIFY(setup != nullptr);
  QVERIFY(setupToggle != nullptr);
  QVERIFY(splitter != nullptr);
  QVERIFY(chartPanel != nullptr);
  QVERIFY(tradeLogPanel != nullptr);
  QVERIFY(scrollArea != nullptr);
  QVERIFY(setup->isHidden());
  QVERIFY(setupToggle->isCheckable());
  QCOMPARE(setupToggle->text(), QString{"Show replay setup"});
  QVERIFY(setupToggle->focusPolicy() != Qt::NoFocus);
  QCOMPARE(splitter->orientation(), Qt::Vertical);
  QVERIFY(!splitter->childrenCollapsible());

  const auto verifyChartShare = [&] {
    QCoreApplication::processEvents();
    QVERIFY2(chartPanel->height() * 100 >=
                 scrollArea->viewport()->height() * 55,
             qPrintable(QString{"chart=%1 viewport=%2"}
                            .arg(chartPanel->height())
                            .arg(scrollArea->viewport()->height())));
  };
  tab.resize(1200, 800);
  tab.show();
  QVERIFY(QTest::qWaitForWindowExposed(&tab));
  verifyChartShare();
  tab.resize(1440, 900);
  verifyChartShare();

  splitter->setSizes({350, 240});
  QCoreApplication::processEvents();
  QVERIFY(chartPanel->height() >= chartPanel->minimumHeight());
  QVERIFY(tradeLogPanel->height() >= tradeLogPanel->minimumHeight());

  QTest::mouseClick(setupToggle, Qt::LeftButton);
  QVERIFY(setup->isVisible());
  QCOMPARE(setupToggle->text(), QString{"Hide replay setup"});
  QTest::mouseClick(setupToggle, Qt::LeftButton);
  QVERIFY(setup->isHidden());

  tab.resize(1024, 768);
  QCoreApplication::processEvents();
  QCOMPARE(scrollArea->horizontalScrollBar()->maximum(), 0);
  verifyChartShare();
}

void ReplayTabTest::expandedSetupFitsAndCanBeReachedAtSupportedWindowSizes() {
  QTemporaryDir temporary;
  QVERIFY(temporary.isValid());
  const auto root = std::filesystem::path{temporary.path().toStdString()};
  QVERIFY(writeHourlyReplaySource(root));
  const ScopedCurrentDirectory currentDirectory{root};
  bte::frontend::ReplayTab tab{root / "Results", root / "Data"};
  auto *setup = tab.findChild<QGroupBox *>("replaySetupBox");
  auto *setupToggle = tab.findChild<QToolButton *>("replaySetupToggleButton");
  auto *scrollArea = tab.findChild<QScrollArea *>("replayScrollArea");
  QVERIFY(setup != nullptr);
  QVERIFY(setupToggle != nullptr);
  QVERIFY(scrollArea != nullptr);

  tab.resize(1024, 768);
  tab.show();
  QVERIFY(QTest::qWaitForWindowExposed(&tab));
  QTest::mouseClick(setupToggle, Qt::LeftButton);
  QVERIFY(setup->isVisible());

  const std::array<QWidget *, 9> controls{
      tab.findChild<QComboBox *>("replayResultCombo"),
      tab.findChild<QComboBox *>("replayResultTimeframeCombo"),
      tab.findChild<QPushButton *>("replayOpenResultButton"),
      tab.findChild<QComboBox *>("replaySymbolCombo"),
      tab.findChild<QComboBox *>("replaySchemaCombo"),
      tab.findChild<QDateEdit *>("replayStartDateEdit"),
      tab.findChild<QDateEdit *>("replayEndDateEdit"),
      tab.findChild<QDoubleSpinBox *>("replayInitialCapitalSpinBox"),
      tab.findChild<QPushButton *>("replayLoadButton")};
  for (auto *control : controls) {
    QVERIFY(control != nullptr);
    QVERIFY(control->isEnabled());
  }

  const std::array<QSize, 3> windowSizes{QSize{1024, 768}, QSize{1200, 800},
                                         QSize{1440, 900}};
  const std::array<QWidget *, 8> keyboardOrder{
      controls[1], controls[2], controls[3], controls[4],
      controls[5], controls[6], controls[7], controls[8]};
  for (const auto &windowSize : windowSizes) {
    tab.resize(windowSize);
    QCoreApplication::processEvents();
    QCOMPARE(scrollArea->horizontalScrollBar()->maximum(), 0);

    for (auto *control : controls) {
      scrollArea->ensureWidgetVisible(control, 0, 8);
      QCoreApplication::processEvents();
      const auto topLeft = control->mapTo(scrollArea->viewport(), QPoint{0, 0});
      QVERIFY2(topLeft.x() >= 0 && topLeft.x() + control->width() <=
                                       scrollArea->viewport()->width(),
               qPrintable(QString{"%1 exceeds the %2px viewport"}
                              .arg(control->objectName())
                              .arg(windowSize.width())));
      QVERIFY(control->focusPolicy() != Qt::NoFocus);
      QVERIFY(scrollArea->viewport()->rect().intersects(
          QRect{topLeft, control->size()}));
    }

    scrollArea->verticalScrollBar()->setValue(0);
    controls[0]->setFocus();
    QCOMPARE(QApplication::focusWidget(), controls[0]);
    QTest::keyClick(controls[0], Qt::Key_Tab);
    QCOMPARE(QApplication::focusWidget(), keyboardOrder.front());
    for (std::size_t index = 1; index < keyboardOrder.size(); ++index) {
      for (auto attempt = 0;
           attempt < 4 && QApplication::focusWidget() != keyboardOrder[index];
           ++attempt) {
        auto *focusedWidget = QApplication::focusWidget();
        QVERIFY(focusedWidget != nullptr);
        QTest::keyClick(focusedWidget, Qt::Key_Tab);
      }
      QCOMPARE(QApplication::focusWidget(), keyboardOrder[index]);
      QCoreApplication::processEvents();
      const auto topLeft =
          keyboardOrder[index]->mapTo(scrollArea->viewport(), QPoint{0, 0});
      QVERIFY(scrollArea->viewport()->rect().intersects(
          QRect{topLeft, keyboardOrder[index]->size()}));
    }
  }
}

void ReplayTabTest::collapsedSetupKeepsModeSourceAndResultStatusVisible() {
  QTemporaryDir temporary;
  QVERIFY(temporary.isValid());
  const auto root = std::filesystem::path{temporary.path().toStdString()};
  QVERIFY(writeHourlyReplaySource(root));
  const ScopedCurrentDirectory currentDirectory{root};
  const auto blockedCatalog = root / "BlockedCatalog";
  {
    std::ofstream file{blockedCatalog};
    file << "not a directory";
  }
  bte::frontend::ReplayTab tab{blockedCatalog, root / "Data"};
  tab.resize(1024, 768);
  tab.show();
  QVERIFY(QTest::qWaitForWindowExposed(&tab));

  auto *setup = tab.findChild<QGroupBox *>("replaySetupBox");
  auto *setupToggle = tab.findChild<QToolButton *>("replaySetupToggleButton");
  auto *loadButton = tab.findChild<QPushButton *>("replayLoadButton");
  auto *context = tab.findChild<QLabel *>("replayModeSourceLabel");
  auto *status = tab.findChild<QLabel *>("replayResultStatusLabel");
  auto *timeframe = tab.findChild<QComboBox *>("replaySchemaCombo");
  QVERIFY(setup != nullptr);
  QVERIFY(setupToggle != nullptr);
  QVERIFY(loadButton != nullptr);
  QVERIFY(context != nullptr);
  QVERIFY(status != nullptr);
  QVERIFY(timeframe != nullptr);
  QVERIFY(setup->isHidden());
  QVERIFY(context->isVisible());
  QVERIFY(context->text().contains("Bar-only preview"));
  QVERIFY(context->text().contains("AAPL"));
  QVERIFY(bte::test::waitUntil([status] {
    return status->text().startsWith("Cannot load saved results");
  }));
  QVERIFY(status->isVisible());
  const auto hourlyIndex = timeframe->findText("ohlcv-1h");
  QVERIFY(hourlyIndex >= 0);
  timeframe->setCurrentIndex(hourlyIndex);
  QVERIFY(context->text().contains("ohlcv-1h"));
  QVERIFY(status->isVisible());
  const auto catalogError = status->text();
  setupToggle->click();
  QVERIFY(setup->isVisible());
  loadButton->click();
  QVERIFY(status->text() == catalogError ||
          status->text().startsWith("Loading CSV preview"));
  QVERIFY(bte::test::waitUntil(
      [status] { return status->text().startsWith("Bar-only preview —"); }));
  QVERIFY(status->isVisible());
  setupToggle->click();
  QVERIFY(setup->isHidden());
  QVERIFY(status->isVisible());

  std::filesystem::remove(blockedCatalog);
  std::filesystem::create_directories(blockedCatalog);
  tab.hide();
  tab.show();
  QVERIFY(bte::test::waitUntil(
      [status] { return status->text() == "No saved Backtest results"; }));
  QVERIFY(!status->isVisible());

  tab.openResult("missing-result");
  QVERIFY(bte::test::waitUntil(
      [status] { return status->text().contains("Cannot open result"); }));
  QVERIFY(setup->isHidden());
  QVERIFY(context->isVisible());
  QVERIFY(status->isVisible());
  QVERIFY(context->text().contains("Result replay"));
  QVERIFY(context->text().contains("missing-result"));

  bte::frontend::ReplayTab neutral{root / "EmptyCatalog", root / "Data"};
  neutral.resize(1024, 768);
  neutral.show();
  QVERIFY(QTest::qWaitForWindowExposed(&neutral));
  auto *neutralContext = neutral.findChild<QLabel *>("replayModeSourceLabel");
  auto *neutralStatus = neutral.findChild<QLabel *>("replayResultStatusLabel");
  QVERIFY(neutralContext != nullptr);
  QVERIFY(neutralStatus != nullptr);
  QVERIFY(bte::test::waitUntil([neutralStatus] {
    return neutralStatus->text() == "No saved Backtest results";
  }));
  QVERIFY(neutralContext->isVisible());
  QVERIFY(!neutralStatus->isVisible());

  neutral.openResult(QString{});
  QVERIFY(bte::test::waitUntil([neutralStatus] {
    return neutralStatus->text() == "Select a saved result";
  }));
  QVERIFY(neutralStatus->isVisible());
  QCOMPARE(neutralContext->text(), QString{"Result replay · Hourly"});

  QTemporaryDir noSourceTemporary;
  QVERIFY(noSourceTemporary.isValid());
  const auto noSourceRoot =
      std::filesystem::path{noSourceTemporary.path().toStdString()};
  std::filesystem::create_directories(noSourceRoot / "StockData" / "Extracted");
  {
    const ScopedCurrentDirectory emptyDirectory{noSourceRoot};
    bte::frontend::ReplayTab noSource{noSourceRoot / "Results",
                                      noSourceRoot / "Data"};
    noSource.resize(1024, 768);
    noSource.show();
    QVERIFY(QTest::qWaitForWindowExposed(&noSource));
    auto *noSourceContext =
        noSource.findChild<QLabel *>("replayModeSourceLabel");
    auto *noSourceSchema = noSource.findChild<QComboBox *>("replaySchemaCombo");
    QVERIFY(noSourceContext != nullptr);
    QVERIFY(noSourceSchema != nullptr);
    QCOMPARE(noSourceContext->text(),
             QString{"Bar-only preview · No supported CSV sources"});
    QVERIFY(noSourceSchema->currentText().isEmpty());
  }
}

void ReplayTabTest::chartAndDetailsCanBeResizedByDraggingSplitterHandle() {
  bte::frontend::ReplayTab tab;
  auto *splitter = tab.findChild<QSplitter *>("replayChartTradeSplitter");
  QVERIFY(splitter != nullptr);
  tab.resize(1440, 1300);
  tab.show();
  QVERIFY(QTest::qWaitForWindowExposed(&tab));
  QCoreApplication::processEvents();

  auto *handle = splitter->handle(1);
  QVERIFY(handle != nullptr);
  const auto sizesBefore = splitter->sizes();
  QCOMPARE(sizesBefore.size(), 2);
  const auto dragHandle = [handle](const QPoint &start, const QPoint &end) {
    const auto globalStart = handle->mapToGlobal(start);
    const auto globalEnd = handle->mapToGlobal(end);
    QMouseEvent press{QEvent::MouseButtonPress, QPointF{start},
                      QPointF{globalStart},     Qt::LeftButton,
                      Qt::LeftButton,           Qt::NoModifier};
    QApplication::sendEvent(handle, &press);
    QMouseEvent move{QEvent::MouseMove, QPointF{end},   QPointF{globalEnd},
                     Qt::NoButton,      Qt::LeftButton, Qt::NoModifier};
    QApplication::sendEvent(handle, &move);
    QMouseEvent release{QEvent::MouseButtonRelease,
                        QPointF{end},
                        QPointF{globalEnd},
                        Qt::LeftButton,
                        Qt::NoButton,
                        Qt::NoModifier};
    QApplication::sendEvent(handle, &release);
  };

  auto start = handle->rect().center();
  dragHandle(start, start + QPoint{0, 80});
  QCoreApplication::processEvents();

  const auto sizesAfterExpand = splitter->sizes();
  QVERIFY2(sizesAfterExpand[0] > sizesBefore[0],
           qPrintable(QString{"chart size did not grow: before=%1 after=%2"}
                          .arg(sizesBefore[0])
                          .arg(sizesAfterExpand[0])));
  QVERIFY(sizesAfterExpand[1] < sizesBefore[1]);

  start = handle->rect().center();
  dragHandle(start, start + QPoint{0, -40});
  QCoreApplication::processEvents();
  const auto sizesAfterShrink = splitter->sizes();
  QVERIFY(sizesAfterShrink[0] < sizesAfterExpand[0]);
  QVERIFY(sizesAfterShrink[1] > sizesAfterExpand[1]);
}

void ReplayTabTest::compactViewportCanScrollToTradeLog() {
  bte::frontend::ReplayTab tab;
  tab.resize(1000, 560);
  tab.show();
  QTest::qWait(100);

  auto *scrollArea = tab.findChild<QScrollArea *>("replayScrollArea");
  QVERIFY(scrollArea != nullptr);
  QVERIFY(scrollArea->verticalScrollBar() != nullptr);
  QVERIFY(scrollArea->verticalScrollBar()->maximum() > 0);

  auto *tradeLog = tab.findChild<QTableWidget *>("replayTradeLogTable");
  QVERIFY(tradeLog != nullptr);

  scrollArea->verticalScrollBar()->setValue(
      scrollArea->verticalScrollBar()->maximum());
  QTest::qWait(50);

  const QPoint tradeLogTopLeft =
      tradeLog->mapTo(scrollArea->viewport(), QPoint{0, 0});
  const QRect viewportRect = scrollArea->viewport()->rect();
  QVERIFY(viewportRect.intersects(QRect{tradeLogTopLeft, tradeLog->size()}));
}

void ReplayTabTest::setupToggleShowsAContrastingKeyboardFocusIndicator() {
  bte::frontend::ReplayTab tab;
  auto *setupToggle = tab.findChild<QToolButton *>("replaySetupToggleButton");
  QVERIFY(setupToggle != nullptr);

  tab.resize(1200, 800);
  tab.show();
  QVERIFY(QTest::qWaitForWindowExposed(&tab));
  setupToggle->setFocus(Qt::OtherFocusReason);
  QVERIFY(bte::test::waitUntil(
      [&] { return QApplication::focusWidget() == setupToggle; }));
  QApplication::processEvents();

  const auto image =
      setupToggle->grab().toImage().convertToFormat(QImage::Format_RGB32);
  QVERIFY(!image.isNull());
  const auto fillColor = bte::test::contrast::dominantInteriorColor(image);
  const auto focusBorderColor =
      bte::test::contrast::mostContrastingVerticalEdgeColor(image, fillColor);
  QVERIFY2(
      bte::test::contrast::ratio(focusBorderColor, fillColor) >= 3.0,
      "Replay setup toggle focus must meet the 3:1 control contrast target");
}

void ReplayTabTest::replayPageShowsAContrastingKeyboardFocusIndicator() {
  bte::frontend::ReplayTab tab;
  tab.resize(1200, 800);
  tab.show();
  QVERIFY(QTest::qWaitForWindowExposed(&tab));
  tab.setFocus(Qt::OtherFocusReason);
  QVERIFY(bte::test::waitUntil(
      [&] { return QApplication::focusWidget() == &tab; }));
  QApplication::processEvents();
  const auto *indicator = tab.findChild<QWidget *>("replayPageFocusIndicator");
  QVERIFY(indicator != nullptr);
  QVERIFY(indicator->isVisible());

  const auto image = tab.grab().toImage().convertToFormat(QImage::Format_RGB32);
  QVERIFY(!image.isNull());
  const auto fillColor = bte::test::contrast::dominantInteriorColor(image);
  const auto focusBorderColor =
      bte::test::contrast::mostContrastingVerticalEdgeColor(image, fillColor);
  const auto focusContrast =
      bte::test::contrast::ratio(focusBorderColor, fillColor);
  QVERIFY2(focusContrast >= 3.0,
           qPrintable(QString{"Replay page focus color %1 vs fill %2 gives "
                              "%3:1; target is 3:1"}
                          .arg(focusBorderColor.name())
                          .arg(fillColor.name())
                          .arg(focusContrast)));
}

void ReplayTabTest::replayPageFocusIndicatorTracksKeyboardFocusLoss() {
  bte::frontend::ReplayTab tab;
  auto *setupToggle = tab.findChild<QToolButton *>("replaySetupToggleButton");
  const auto *indicator = tab.findChild<QWidget *>("replayPageFocusIndicator");
  QVERIFY(setupToggle != nullptr);
  QVERIFY(indicator != nullptr);

  tab.resize(1200, 800);
  tab.show();
  QVERIFY(QTest::qWaitForWindowExposed(&tab));
  tab.setFocus(Qt::OtherFocusReason);
  QVERIFY(bte::test::waitUntil(
      [&] { return QApplication::focusWidget() == &tab; }));
  QVERIFY(indicator->isVisible());

  setupToggle->setFocus(Qt::OtherFocusReason);
  QVERIFY(bte::test::waitUntil(
      [&] { return QApplication::focusWidget() == setupToggle; }));
  QVERIFY(!indicator->isVisible());

  tab.setFocus(Qt::OtherFocusReason);
  QVERIFY(bte::test::waitUntil(
      [&] { return QApplication::focusWidget() == &tab; }));
  QVERIFY(indicator->isVisible());
}

void ReplayTabTest::replayPageShowEventPreservesFocusIndicator() {
  bte::frontend::ReplayTab tab;
  auto *setupToggle = tab.findChild<QToolButton *>("replaySetupToggleButton");
  QVERIFY(setupToggle != nullptr);
  tab.resize(1200, 800);
  tab.show();
  QVERIFY(QTest::qWaitForWindowExposed(&tab));
  tab.setFocus(Qt::OtherFocusReason);
  QVERIFY(bte::test::waitUntil(
      [&] { return QApplication::focusWidget() == &tab; }));

  auto *indicator = tab.findChild<QWidget *>("replayPageFocusIndicator");
  QVERIFY(indicator != nullptr);
  indicator->hide();

  QShowEvent showEvent;
  QApplication::sendEvent(&tab, &showEvent);

  QVERIFY(indicator->isVisible());

  setupToggle->setFocus(Qt::OtherFocusReason);
  QVERIFY(bte::test::waitUntil(
      [&] { return QApplication::focusWidget() == setupToggle; }));
  QVERIFY(!indicator->isVisible());

  QShowEvent showEventWithoutPageFocus;
  QApplication::sendEvent(&tab, &showEventWithoutPageFocus);

  QVERIFY(!indicator->isVisible());
}

void ReplayTabTest::
    replayPageFocusIndicatorDoesNotMaskAccessibleChildHitTesting() {
  bte::frontend::ReplayTab tab;
  auto *setupToggle = tab.findChild<QToolButton *>("replaySetupToggleButton");
  QVERIFY(setupToggle != nullptr);

  tab.resize(1200, 800);
  tab.show();
  QVERIFY(QTest::qWaitForWindowExposed(&tab));
  tab.setFocus(Qt::OtherFocusReason);
  QVERIFY(bte::test::waitUntil(
      [&] { return QApplication::focusWidget() == &tab; }));

  const auto *indicator = tab.findChild<QWidget *>("replayPageFocusIndicator");
  QVERIFY(indicator != nullptr);
  QVERIFY(indicator->isVisible());

  auto *tabInterface = QAccessible::queryAccessibleInterface(&tab);
  QVERIFY(tabInterface != nullptr);
  const auto buttonCenter =
      setupToggle->mapToGlobal(setupToggle->rect().center());
  auto *hit = tabInterface;
  for (auto depth = 0; depth < 16; ++depth) {
    auto *child = hit->childAt(buttonCenter.x(), buttonCenter.y());
    if (child == nullptr || child == hit) {
      break;
    }
    hit = child;
  }
  QCOMPARE(hit->object(), static_cast<QObject *>(setupToggle));
}

void ReplayTabTest::replayTransportButtonBorderMeetsTheControlContrastTarget() {
  bte::frontend::ReplayTab tab;
  auto *stepForward = tab.findChild<QToolButton *>("replayStepForwardButton");
  QVERIFY(stepForward != nullptr);
  stepForward->setEnabled(true);

  tab.resize(1200, 800);
  tab.show();
  QVERIFY(QTest::qWaitForWindowExposed(&tab));
  QApplication::processEvents();

  const auto image =
      stepForward->grab().toImage().convertToFormat(QImage::Format_RGB32);
  QVERIFY(!image.isNull());
  const auto fillColor = bte::test::contrast::dominantInteriorColor(image);
  const auto borderColor =
      bte::test::contrast::mostContrastingVerticalEdgeColor(image, fillColor);
  const auto borderContrast =
      bte::test::contrast::ratio(borderColor, fillColor);
  QVERIFY2(borderContrast >= 3.0,
           qPrintable(QString{"Transport border %1 against fill %2 gives %3:1 "
                              "at DPR %4, image %5x%6"}
                          .arg(borderColor.name())
                          .arg(fillColor.name())
                          .arg(borderContrast)
                          .arg(image.devicePixelRatio())
                          .arg(image.width())
                          .arg(image.height())));
}

void ReplayTabTest::replayProgressIndicatorMeetsTheControlContrastTarget() {
  bte::frontend::ReplayTab tab;
  auto *progress = tab.findChild<QProgressBar *>("replayProgressBar");
  QVERIFY(progress != nullptr);

  tab.resize(1200, 800);
  tab.show();
  QVERIFY(QTest::qWaitForWindowExposed(&tab));
  QApplication::processEvents();

  const auto image =
      progress->grab().toImage().convertToFormat(QImage::Format_RGB32);
  QVERIFY(!image.isNull());
  const auto trackColor = bte::test::contrast::dominantInteriorColor(image);
  const auto borderColor =
      bte::test::contrast::mostContrastingVerticalEdgeColor(image, trackColor);
  const auto borderContrast =
      bte::test::contrast::ratio(borderColor, trackColor);
  QVERIFY2(borderContrast >= 3.0,
           qPrintable(QString{"Progress border %1 against track %2 gives %3:1"}
                          .arg(borderColor.name())
                          .arg(trackColor.name())
                          .arg(borderContrast)));
}

void ReplayTabTest::splitterHandleMeetsTheControlContrastTarget() {
  bte::frontend::ReplayTab tab;
  auto *splitter = tab.findChild<QSplitter *>("replayChartTradeSplitter");
  QVERIFY(splitter != nullptr);

  tab.resize(1200, 800);
  tab.show();
  QVERIFY(QTest::qWaitForWindowExposed(&tab));
  QApplication::processEvents();

  auto *handle = splitter->handle(1);
  QVERIFY(handle != nullptr);
  const auto image =
      handle->grab().toImage().convertToFormat(QImage::Format_RGB32);
  QVERIFY(!image.isNull());
  const auto handleColor =
      image.pixelColor(image.width() / 2, image.height() / 2);
  const auto panelColor = QColor{0x0b, 0x17, 0x24};
  QVERIFY2(bte::test::contrast::ratio(handleColor, panelColor) >= 3.0,
           "Replay splitter handle must meet the 3:1 control contrast target");
}

void ReplayTabTest::expandedSetupKeepsControlsReachableAtWindowSizes() {
  bte::frontend::ReplayTab tab;
  tab.resize(1024, 768);
  tab.show();
  QVERIFY(QTest::qWaitForWindowExposed(&tab));
  auto *toggle = tab.findChild<QToolButton *>("replaySetupToggleButton");
  auto *load = tab.findChild<QPushButton *>("replayLoadButton");
  auto *open = tab.findChild<QPushButton *>("replayOpenResultButton");
  auto *symbol = tab.findChild<QComboBox *>("replaySymbolCombo");
  auto *schema = tab.findChild<QComboBox *>("replaySchemaCombo");
  auto *start = tab.findChild<QDateEdit *>("replayStartDateEdit");
  auto *end = tab.findChild<QDateEdit *>("replayEndDateEdit");
  auto *capital =
      tab.findChild<QDoubleSpinBox *>("replayInitialCapitalSpinBox");
  auto *result = tab.findChild<QComboBox *>("replayResultCombo");
  auto *timeframe = tab.findChild<QComboBox *>("replayResultTimeframeCombo");
  auto *setup = tab.findChild<QGroupBox *>("replaySetupBox");
  auto *activeSource = tab.findChild<QLabel *>("replayActiveSourceLabel");
  auto *stepBack = tab.findChild<QToolButton *>("replayStepBackButton");
  auto *playPause = tab.findChild<QToolButton *>("replayPlayPauseButton");
  auto *stepForward = tab.findChild<QToolButton *>("replayStepForwardButton");
  auto *scroll = tab.findChild<QScrollArea *>("replayScrollArea");
  QVERIFY(toggle && load && open && symbol && schema && start && end &&
          capital && result && timeframe && setup && activeSource && stepBack &&
          playPause && stepForward && scroll);
  QTest::mouseClick(toggle, Qt::LeftButton);
  QCoreApplication::processEvents();
  const std::array sizes{QSize{1024, 768}, QSize{1200, 800}, QSize{1440, 900}};
  const std::array<QWidget *, 9> controls{
      symbol, schema, start, end, capital, load, result, timeframe, open};
  QVERIFY(loadPreview(tab));
  for (const auto size : sizes) {
    tab.resize(size);
    QCoreApplication::processEvents();
    QCOMPARE(scroll->horizontalScrollBar()->maximum(), 0);
    for (auto *control : controls) {
      QVERIFY(control->isVisible());
      QVERIFY(control->focusPolicy() != Qt::NoFocus);
      QVERIFY(!control->accessibleName().isEmpty());
      scroll->ensureWidgetVisible(control);
      QCoreApplication::processEvents();
      const auto position = control->mapTo(scroll->viewport(), QPoint{0, 0});
      const auto bounds = QRect{position, control->size()};
      QVERIFY2(scroll->viewport()->rect().intersects(bounds),
               qPrintable(control->objectName()));
      control->setFocus();
      QCOMPARE(tab.focusWidget(), control);
    }

    QTest::mouseClick(toggle, Qt::LeftButton);
    QCoreApplication::processEvents();
    QVERIFY(setup->isHidden());
    QVERIFY(activeSource->isVisible());
    QVERIFY(activeSource->text().contains("Preview"));
    QCOMPARE(scroll->horizontalScrollBar()->maximum(), 0);
    QVERIFY(stepBack->isVisible());
    QVERIFY(!stepBack->isEnabled());
    const std::array<QWidget *, 3> collapsedControls{toggle, playPause,
                                                     stepForward};
    for (auto *control : collapsedControls) {
      QVERIFY(control->isVisible());
      QVERIFY(control->focusPolicy() != Qt::NoFocus);
      scroll->ensureWidgetVisible(control);
      QCoreApplication::processEvents();
      const auto position = control->mapTo(scroll->viewport(), QPoint{0, 0});
      QVERIFY(scroll->viewport()->rect().intersects(
          QRect{position, control->size()}));
      control->setFocus();
      QCOMPARE(tab.focusWidget(), control);
    }
    QTest::mouseClick(toggle, Qt::LeftButton);
    QCoreApplication::processEvents();
  }
}

void ReplayTabTest::previewLoadsOnlyOnExplicitRequestAndReportsFailure() {
  bte::bindings::testing::clearReplayPreviewRequestHooks();
  bte::frontend::ReplayTab tab;
  auto *symbol = tab.findChild<QComboBox *>("replaySymbolCombo");
  auto *load = tab.findChild<QPushButton *>("replayLoadButton");
  auto *status = tab.findChild<QLabel *>("replayResultStatusLabel");
  QVERIFY(symbol && load && status);
  QCOMPARE(bte::bindings::testing::replayPreviewRequestCount(), 0U);
  QVERIFY(status->text().contains("Load"));

  symbol->setCurrentText("MSFT");
  QCoreApplication::processEvents();
  QCOMPARE(bte::bindings::testing::replayPreviewRequestCount(), 0U);

  QTest::mouseClick(load, Qt::LeftButton);
  QCOMPARE(bte::bindings::testing::replayPreviewRequestCount(), 1U);
  QVERIFY(bte::test::waitUntil([&] { return status->text().contains("bars"); },
                               std::chrono::milliseconds{5'000}));

  symbol->addItem("NOT_A_TRACKED_SYMBOL");
  symbol->setCurrentText("NOT_A_TRACKED_SYMBOL");
  QCoreApplication::processEvents();
  QCOMPARE(bte::bindings::testing::replayPreviewRequestCount(), 1U);
  QTest::mouseClick(load, Qt::LeftButton);
  QCOMPARE(bte::bindings::testing::replayPreviewRequestCount(), 2U);
  QVERIFY(bte::test::waitUntil(
      [&] { return status->text().contains("Cannot load preview"); },
      std::chrono::milliseconds{5'000}));
  bte::bindings::testing::clearReplayPreviewRequestHooks();
}

void ReplayTabTest::cancelingPreviewForSettingsChangeRestoresLoadButton() {
  bte::bindings::testing::clearReplayPreviewRequestHooks();
  bte::frontend::ReplayTab tab;
  auto *symbol = tab.findChild<QComboBox *>("replaySymbolCombo");
  auto *load = tab.findChild<QPushButton *>("replayLoadButton");
  QVERIFY(symbol && load);

  bte::bindings::testing::blockNextReplayPreviewUntilCancelled();
  QTest::mouseClick(load, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil(
      [] { return bte::bindings::testing::replayPreviewWorkerStarted(); },
      std::chrono::milliseconds{1000}));
  QVERIFY(!load->isEnabled());
  QCOMPARE(load->text(), QString{"Loading…"});

  symbol->setCurrentText("MSFT");

  QVERIFY(load->isEnabled());
  QCOMPARE(load->text(), QString{"Load"});
  bte::bindings::testing::clearReplayPreviewRequestHooks();
}

void ReplayTabTest::cancelingPreviewForResultOpenRestoresLoadButton() {
  bte::bindings::testing::clearReplayPreviewRequestHooks();
  bte::frontend::ReplayTab tab;
  auto *load = tab.findChild<QPushButton *>("replayLoadButton");
  QVERIFY(load != nullptr);

  bte::bindings::testing::blockNextReplayPreviewUntilCancelled();
  QTest::mouseClick(load, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil(
      [] { return bte::bindings::testing::replayPreviewWorkerStarted(); },
      std::chrono::milliseconds{1000}));
  QVERIFY(!load->isEnabled());
  QCOMPARE(load->text(), QString{"Loading…"});

  tab.openResult("0123456789abcdef0123456789abcdef");

  QVERIFY(load->isEnabled());
  QCOMPARE(load->text(), QString{"Load"});
  bte::bindings::testing::clearReplayPreviewRequestHooks();
}

void ReplayTabTest::unavailableCatalogKeepsLoadDisabledAfterSettingsChange() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto root = std::filesystem::path{directory.path().toStdString()};
  const auto csvDirectory = root / "EmptySource";
  std::filesystem::create_directories(csvDirectory);
  const ScopedReplayCsvDirectoryOverride sourceOverride{csvDirectory};
  bte::frontend::ReplayTab tab{root / "Results", root / "Data"};
  auto *load = tab.findChild<QPushButton *>("replayLoadButton");
  auto *startDate = tab.findChild<QDateEdit *>("replayStartDateEdit");
  QVERIFY(load && startDate);
  QVERIFY(!load->isEnabled());

  startDate->setDate(startDate->date().addDays(1));

  QVERIFY(!load->isEnabled());
}

void ReplayTabTest::reportsAnUnavailableSymbolCatalog() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto root = std::filesystem::path{directory.path().toStdString()};
  const auto csvDirectory = root / "MissingSource";
  const ScopedReplayCsvDirectoryOverride sourceOverride{csvDirectory};
  bte::frontend::ReplayTab tab{root / "Results", root / "Data"};

  const auto *load = tab.findChild<QPushButton *>("replayLoadButton");
  const auto *symbols = tab.findChild<QComboBox *>("replaySymbolCombo");
  QVERIFY(load != nullptr);
  QVERIFY(symbols != nullptr);
  QVERIFY(!load->isEnabled());
  QCOMPARE(symbols->count(), 1);
  QCOMPARE(symbols->currentText(), QString{"Source catalog unavailable"});
}

void ReplayTabTest::selectsAaplWhenTheSourceCatalogContainsIt() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto root = std::filesystem::path{directory.path().toStdString()};
  const auto dataDirectory = root / "StockData";
  const auto csvDirectory = dataDirectory / "Extracted";
  std::filesystem::create_directories(csvDirectory);
  std::ofstream csv{csvDirectory / "AAPL.csv"};
  csv << "symbol,ts,open,high,low,close,volume,schemaName\n"
         "AAPL,2024-01-02 14:00:00+00:00,100,105,99,104,1000,ohlcv-1h\n";
  csv.close();
  std::ofstream symbolsFile{dataDirectory / "Symbols.txt"};
  symbolsFile << "AAPL\n";
  symbolsFile.close();
  const ScopedReplayCsvDirectoryOverride sourceOverride{csvDirectory};
  bte::frontend::ReplayTab tab{root / "Results", root / "Data"};

  const auto *load = tab.findChild<QPushButton *>("replayLoadButton");
  const auto *symbols = tab.findChild<QComboBox *>("replaySymbolCombo");
  QVERIFY(load != nullptr);
  QVERIFY(symbols != nullptr);
  QVERIFY(load->isEnabled());
  QCOMPARE(symbols->currentText(), QString{"AAPL"});
}

} // namespace

QTEST_MAIN(ReplayTabTest)

#include "UnitTest_ReplayTab.moc"

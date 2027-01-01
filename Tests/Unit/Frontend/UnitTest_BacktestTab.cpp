#include "Bte/Frontend/BacktestTab.h"
#include "Bte/Frontend/ExecutionSlot.h"
#include "Bte/Frontend/StrategyTab.h"

#include <Bte/Bindings/ResultReplay.h>
#include <Bte/Data/ReleaseSnapshot.h>

#include "BacktestSnapshotSummaryWorker.h"
#include "ColorContrastTest.h"

#include "WaitUntil.h"

#include <QAbstractButton>
#include <QAbstractItemModel>
#include <QApplication>
#include <QByteArray>
#include <QCalendarWidget>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QCoreApplication>
#include <QDateEdit>
#include <QDebug>
#include <QDoubleSpinBox>
#include <QGridLayout>
#include <QGroupBox>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMetaObject>
#include <QModelIndex>
#include <QObject>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QRect>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSignalSpy>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QStandardPaths>
#include <QTableView>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QTimer>
#include <QToolButton>
#include <QVariant>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace {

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

bte::bindings::ResultCatalogSnapshot
draftCatalog(const std::vector<std::string> &ids) {
  bte::bindings::ResultCatalogSnapshot snapshot;
  for (const auto &id : ids) {
    snapshot.entries.emplace_back();
    snapshot.entries.back().resultId = id;
  }
  return snapshot;
}

bte::bindings::BacktestSnapshot filledSnapshot() {
  return bte::bindings::BacktestSnapshot{
      .outcome = bte::bindings::BacktestOutcome::filled,
      .fill =
          bte::bindings::BacktestFillSnapshot{
              .timestamp = bte::core::Timestamp{std::chrono::sys_days{
                  std::chrono::year{2024} / 1 / 3}},
              .quantityShares = 10,
              .price = 110.011,
              .amount = 1'100.11,
          },
      .fills = {bte::bindings::BacktestFillSnapshot{
          .timestamp = bte::core::Timestamp{std::chrono::sys_days{
              std::chrono::year{2024} / 1 / 3}},
          .quantityShares = 10,
          .price = 110.011,
          .amount = 1'100.11,
      }},
      .initialCapital = 2'000.0,
      .cash = 899.89,
      .marketValue = 1'200.0,
      .equity = 2'099.89,
      .pnl = 99.89,
      .finalPrice = 120.0,
      .positionShares = 10,
      .barsProcessed = 2,
      .resultId = {},
      .canonicalResultHash = {},
      .terminalReason = {},
      .strategyDiagnostics = {},
  };
}

bte::bindings::BacktestSnapshot
noFillSnapshot(const bte::bindings::BacktestOutcome outcome) {
  return bte::bindings::BacktestSnapshot{
      .outcome = outcome,
      .fill = {},
      .fills = {},
      .initialCapital = 100.0,
      .cash = 100.0,
      .marketValue = 0.0,
      .equity = 100.0,
      .pnl = 0.0,
      .finalPrice = 200.0,
      .positionShares = 0,
      .barsProcessed = 2,
      .resultId = {},
      .canonicalResultHash = {},
      .terminalReason = {},
      .strategyDiagnostics = {},
  };
}

bool isVisibleInsideViewport(const QWidget &widget,
                             const QScrollArea &scrollArea) {
  const auto *viewport = scrollArea.viewport();
  const auto widgetRect =
      QRect{widget.mapTo(viewport, QPoint{}), widget.size()};
  return widget.isVisible() && viewport->rect().contains(widgetRect);
}

bte::core::Result<bte::data::SnapshotBuildResult>
buildApplicationSnapshot(const std::filesystem::path &root,
                         const std::string &symbol, const bool empty = false) {
  const auto sourceDirectory = root / "Source";
  std::filesystem::create_directories(sourceDirectory);
  std::ofstream source{sourceDirectory / (symbol + ".csv")};
  source << "symbol,ts,open,high,low,close,volume,schemaName\n";
  if (!empty) {
    source << symbol
           << ",2024-01-02 00:00:00+00:00,100,101,99,100,1200,ohlcv-1h\n";
  }
  source.close();
  if (!source) {
    return bte::core::makeError(bte::core::ErrorCode::internal,
                                "Unable to write application snapshot fixture");
  }
  return bte::data::buildReleaseSnapshot({
      .sourceDirectory = sourceDirectory,
      .storeDirectory = root / "Data",
      .symbols = {symbol},
      .rowsPerSegment = 2,
      .calendarHash = std::string(64, 'a'),
      .splitManifestHash = std::string(64, 'b'),
  });
}

struct PreviousDataDayControls final {
  QComboBox *strategy;
  QComboBox *metric;
  QComboBox *comparison;
  QDoubleSpinBox *threshold;
  QSpinBox *period;
  QPushButton *run;
};

PreviousDataDayControls
previousDataDayControls(bte::frontend::BacktestTab &tab) {
  return {
      .strategy = tab.findChild<QComboBox *>("backtestStrategyCombo"),
      .metric = tab.findChild<QComboBox *>("backtestBuyMetricCombo"),
      .comparison = tab.findChild<QComboBox *>("backtestBuyComparisonCombo"),
      .threshold =
          tab.findChild<QDoubleSpinBox *>("backtestBuyThresholdSpinBox"),
      .period = tab.findChild<QSpinBox *>("backtestBuyPeriodSpinBox"),
      .run = tab.findChild<QPushButton *>("backtestRunButton"),
  };
}

bool previousDataDayControlsArePresent(
    const PreviousDataDayControls &controls) {
  return controls.strategy != nullptr && controls.metric != nullptr &&
         controls.comparison != nullptr && controls.threshold != nullptr &&
         controls.period != nullptr && controls.run != nullptr;
}

bool previousDataDayUiContractIsVisible(
    const PreviousDataDayControls &controls) {
  const auto expectedHelp = std::array{
      QString{"CSV"},
      QString{"UTC data day"},
      QString{"extended-hours"},
      QString{"current UTC date"},
      QString{"inclusive"},
      QString{"missing history"},
  };
  const auto descriptions = std::array{
      controls.metric->toolTip(),
      controls.metric->accessibleDescription(),
      controls.threshold->toolTip(),
      controls.threshold->accessibleDescription(),
  };
  return controls.comparison->count() == 2 &&
         controls.comparison->itemText(0) == "Down at least" &&
         controls.comparison->itemText(1) == "Up at least" &&
         controls.threshold->minimum() == 0.0001 &&
         std::ranges::all_of(descriptions,
                             [&expectedHelp](const auto &help) {
                               return std::ranges::all_of(
                                   expectedHelp, [&help](const auto &phrase) {
                                     return help.contains(phrase,
                                                          Qt::CaseInsensitive);
                                   });
                             }) &&
         controls.period->toolTip().contains("UTC data days, not bars",
                                             Qt::CaseInsensitive) &&
         controls.period->accessibleDescription().contains(
             "UTC data days, not bars", Qt::CaseInsensitive);
}

bool runBacktestAndWait(QPushButton *run, std::atomic_int &runCount,
                        const int expectedRunCount) {
  QTest::mouseClick(run, Qt::LeftButton);
  return bte::test::waitUntil([&runCount, run, expectedRunCount] {
    return runCount.load() == expectedRunCount && run->isEnabled();
  });
}

bool capturedPreviousDataDayConditionMatches(
    std::mutex &captureMutex,
    const std::optional<bte::bindings::BacktestConfiguration> &captured,
    const bte::strategy::Comparison expectedComparison,
    const double expectedThreshold) {
  const std::scoped_lock lock{captureMutex};
  if (!captured.has_value() || !captured->selectableStrategy.has_value() ||
      captured->selectableStrategy->buy.conditions.size() != 1U) {
    return false;
  }
  const auto &condition = captured->selectableStrategy->buy.conditions[0];
  return condition.source == bte::strategy::ConditionSource::
                                 previousDataDayCloseChangePercent &&
         condition.comparison == expectedComparison &&
         condition.threshold == expectedThreshold &&
         condition.thresholdDomain == bte::indicators::NumericDomain::percent;
}

bool legacyConditionEditorIsRestored(const PreviousDataDayControls &controls) {
  return controls.comparison->count() == 6 &&
         controls.threshold->minimum() == -1'000'000'000.0;
}

class BacktestTabTest final : public QObject {
  Q_OBJECT

private slots:
  void initTestCase();
  void backtestIdlePresentationIsCompactAndActionsHaveEmphasis();
  void backtestRunningStateEmphasizesCancellation();
  void failedBacktestRevealsCompactDiagnostics();
  void completedBacktestEmphasizesResultAndFinancialSummary();
  void completedBacktestWithoutFillsShowsCompactEmptyState();
  void draftDiscardRefreshFailureRestoresRunAsPrimaryAction();
  void exposesAccessibleRunConfiguration();
  void disabledActionsUseTheNeutralButtonColor();
  void defaultInputBorderMeetsTheControlContrastTarget();
  void primaryActionTextMeetsContrastTargetInNormalAndHoverStates();
  void focusedPrimaryActionHasAContrastingFocusRing();
  void compactAndWideViewportsKeepBacktestReachable();
  void completedDraftEnablesSaveActionsAndReplayUsesPublishedId();
  void invalidDisplayNameDoesNotStartResultPublication();
  void savingOneOfMultipleDraftsKeepsReplayOnThatResult();
  void saveFailureKeepsDraftAvailableAndNeverNavigates();
  void draftWorkerExceptionsRemainVisibleAndRetryable();
  void managedPythonRunCanBeSavedAndReplayedThroughTheGui();
  void nonPersistedTestConstructorsRejectSaveAndDiscard();
  void draftActionsIgnoreUnavailableAndReentrantSignals();
  void unsavedRunsLoadSurviveNewRunsAndCanBeDiscarded();
  void draftNoticesRemainSeparateFromValidRunActionsAndClearOnRefresh();
  void calendarYearsAreDirectlySelectable();
  void runExecutesOffTheUiThreadAndDisplaysFill();
  void largeBacktestFillLogDoesNotBlockEventLoop();
  void runningBacktestKeepsStatusAndCancelReachableAtCompactAndWideSizes();
  void failedRunClearsPriorResultAndPreservesError();
  void presentsRejectedAndCancelledOutcomes();
  void runSubmitsEveryVisibleConfigurationField();
  void destructionCancelsAndJoinsActiveRun();
  void workerExceptionIsPresentedAsAnError();
  void unknownWorkerExceptionIsPresentedAsAnError();
  void pythonDraftIsFrozenAndPassedToTheRunWorker();
  void pythonCompletionStatusNeverNamesAnotherStrategy();
  void terminalRunStatusTakesPrecedenceOverOrderOutcome();
  void canceledOperationsDoNotCancelDraftActions();
  void destructionCancelsDraftListing();
  void pythonActionsExplainWhenNoDraftIsAvailable();
  void verificationWithoutRunnerShowsUnavailableStateAndIdleCancelIsIgnored();
  void backtestAndVerificationActionsRejectOverlap();
  void pythonBacktestRequiresConsentBeforeStarting();
  void strategyTabHandoffIsCapturedByTheBacktestRun();
  void reproducibilityVerificationReportsProgressAndCompletion();
  void reproducibilityVerificationCanBeCanceled();
  void reproducibilityVerificationShowsStatusesAndAttemptDetails();
  void verificationWorkerFailuresArePresented();
  void unknownVerificationAndRunStatusesUseFallbackLabels();
  void backtestDiagnosticsIncludeTerminalEvidence();
  void strategyPageRunUsesBacktestSelectionAndReturnsOutput();
  void strategyPageRunCanBeCanceled();
  void defaultRunnerExecutesTrackedBars();
  void typedSymbolMustMatchSnapshotBeforeRunning();
  void applicationConfiguredRunnerUsesEnvironmentStorage();
  void applicationConfiguredRunnerRequiresSnapshotBeforeRun();
  void applicationConfiguredRunnerListsVerifiedSnapshotSymbols();
  void applicationConfiguredRunnerAdoptsNewSnapshot();
  void applicationConfiguredRunnerDistinguishesEmptySnapshot();
  void snapshotSummaryWorkerContainsStandardAndUnknownExceptions();
  void snapshotSummaryWorkerUsesFallbackWhenErrorCreationThrows();
  void snapshotSummaryWorkerUsesFallbackForUnknownErrorCreation();
  void applicationConfiguredRunnerWiresPersistedVerification();
  void selectableConditionsSubmitTypedPlanToBackend();
  void selectableMetricsSubmitTypedPlansToBackend();
  void selectableConditionRowsPreserveTypedPlansAndIdentity();
  void selectableConditionFieldsFollowKeyboardOrderWhenEnabled();
  void previousDataDayCloseMetricUsesPositiveDownUpAndExplainsUtcSource();
  void selectableMetricUnitsDescribeEveryConditionRow();
  void metricLabelsDoNotRescaleSignedOrZeroThresholds();
  void selectableConditionStatusNamesItsSelectedStrategy();
  void selectableControlsPresentNoSignalAndSellFill();
};

void BacktestTabTest::initTestCase() {
  QStandardPaths::setTestModeEnabled(true);
  QCoreApplication::setOrganizationName("StockBackTestSystemTests");
  QCoreApplication::setApplicationName("BacktestTabTests");
  QSettings::setDefaultFormat(QSettings::IniFormat);
  QSettings::setPath(
      QSettings::IniFormat, QSettings::UserScope,
      QStandardPaths::writableLocation(QStandardPaths::TempLocation));
}

void BacktestTabTest::
    draftNoticesRemainSeparateFromValidRunActionsAndClearOnRefresh() {
  const auto resultId = std::string(32, 'a');
  const auto preservedId = std::string(32, 'b');
  const std::string diagnostic =
      "Legacy unleased <staging> was preserved unchanged.";
  std::atomic_int calls = 0;
  bte::frontend::BacktestTab tab{
      [](const bte::bindings::BacktestConfiguration &,
         const bte::core::CancellationToken &) {
        return bte::core::Result<bte::bindings::BacktestSnapshot>{
            filledSnapshot()};
      },
      [](const std::string &id, const std::string &,
         const bte::core::CancellationToken &) {
        return bte::core::Result<std::string>{id};
      },
      [&calls, &resultId, &preservedId,
       &diagnostic](const bte::core::CancellationToken &) {
        auto snapshot = draftCatalog({resultId});
        if (++calls == 1) {
          snapshot.notices.push_back({
              .resultId = preservedId,
              .reason = bte::bindings::ResultRecoveryReason::legacyUnleased,
              .diagnostic = diagnostic,
          });
        }
        return bte::core::Result<bte::bindings::ResultCatalogSnapshot>{
            std::move(snapshot)};
      },
      [](const std::string &, const bte::core::CancellationToken &) {
        return bte::core::Result<void>{};
      }};
  auto *notices = tab.findChild<QLabel *>("backtestRecoveryNoticesLabel");
  auto *drafts = tab.findChild<QComboBox *>("backtestUnsavedRunsCombo");
  auto *run = tab.findChild<QPushButton *>("backtestRunButton");
  auto *save = tab.findChild<QPushButton *>("backtestSaveResultButton");
  auto *saveAndReplay =
      tab.findChild<QPushButton *>("backtestSaveAndReplayButton");
  auto *refresh =
      tab.findChild<QPushButton *>("backtestRefreshUnsavedRunsButton");
  auto *scroll = tab.findChild<QScrollArea *>("backtestScrollArea");
  QVERIFY(notices != nullptr);
  QVERIFY(drafts != nullptr);
  QVERIFY(run != nullptr);
  QVERIFY(save != nullptr);
  QVERIFY(saveAndReplay != nullptr);
  QVERIFY(refresh != nullptr);
  QVERIFY(scroll != nullptr);
  QVERIFY(bte::test::waitUntil([&] {
    return !notices->isHidden() && drafts->count() == 1 && save->isEnabled();
  }));
  QCOMPARE(run->property("actionEmphasis").toString(), QString{"secondary"});
  QCOMPARE(saveAndReplay->property("actionEmphasis").toString(),
           QString{"primary"});
  QVERIFY(notices->text().contains(QString::fromStdString(preservedId)));
  QVERIFY(notices->text().contains(QString::fromStdString(diagnostic)));
  QCOMPARE(notices->textFormat(), Qt::PlainText);
  QCOMPARE(drafts->currentData().toString(), QString::fromStdString(resultId));
  tab.show();
  QVERIFY(QTest::qWaitForWindowExposed(&tab));
  for (const auto &size : {QSize{1024, 768}, QSize{1440, 900}}) {
    tab.resize(size);
    QApplication::processEvents();
    QCOMPARE(scroll->horizontalScrollBar()->maximum(), 0);
    QVERIFY(isVisibleInsideViewport(*notices, *scroll));
    QVERIFY(notices->text().contains(QString::fromStdString(diagnostic)));
    QVERIFY(isVisibleInsideViewport(*drafts, *scroll) && drafts->count() == 1);
    QVERIFY(isVisibleInsideViewport(*save, *scroll) && save->isEnabled());
  }
  refresh->click();
  QVERIFY(
      bte::test::waitUntil([&] { return calls == 2 && notices->isHidden(); }));
  QVERIFY(notices->text().isEmpty());
  QCOMPARE(drafts->count(), 1);
  QVERIFY(save->isEnabled());
  QCOMPARE(run->property("actionEmphasis").toString(), QString{"secondary"});
  QCOMPARE(saveAndReplay->property("actionEmphasis").toString(),
           QString{"primary"});
}

void BacktestTabTest::draftDiscardRefreshFailureRestoresRunAsPrimaryAction() {
  const auto resultId = std::string(32, 'c');
  std::atomic_int catalogCalls = 0;
  bte::frontend::BacktestTab tab{
      [](bte::bindings::BacktestConfiguration, bte::core::CancellationToken) {
        return bte::core::Result<bte::bindings::BacktestSnapshot>{
            filledSnapshot()};
      },
      [](const std::string &id, const std::string &,
         bte::core::CancellationToken) {
        return bte::core::Result<std::string>{id};
      },
      [&catalogCalls, &resultId](bte::core::CancellationToken) {
        if (++catalogCalls == 1) {
          return bte::core::Result<bte::bindings::ResultCatalogSnapshot>{
              draftCatalog({resultId})};
        }
        return bte::core::Result<bte::bindings::ResultCatalogSnapshot>{
            bte::core::makeError(bte::core::ErrorCode::internal,
                                 "catalog refresh unavailable")};
      },
      [](const std::string &, bte::core::CancellationToken) {
        return bte::core::Result<void>{};
      }};
  auto *run = tab.findChild<QPushButton *>("backtestRunButton");
  auto *save = tab.findChild<QPushButton *>("backtestSaveResultButton");
  auto *saveAndReplay =
      tab.findChild<QPushButton *>("backtestSaveAndReplayButton");
  auto *discard = tab.findChild<QPushButton *>("backtestDiscardDraftButton");
  auto *drafts = tab.findChild<QComboBox *>("backtestUnsavedRunsCombo");
  auto *status = tab.findChild<QLabel *>("backtestStatusLabel");
  QVERIFY(run != nullptr);
  QVERIFY(save != nullptr);
  QVERIFY(saveAndReplay != nullptr);
  QVERIFY(discard != nullptr);
  QVERIFY(drafts != nullptr);
  QVERIFY(status != nullptr);
  QVERIFY(bte::test::waitUntil([&] {
    return catalogCalls == 1 && drafts->count() == 1 && save->isEnabled();
  }));
  QCOMPARE(run->property("actionEmphasis").toString(), QString{"secondary"});
  QCOMPARE(saveAndReplay->property("actionEmphasis").toString(),
           QString{"primary"});

  QTest::mouseClick(discard, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil([&] {
    return catalogCalls >= 2 &&
           status->text().contains("Cannot load unsaved runs");
  }));

  QVERIFY(run->isEnabled());
  QCOMPARE(run->property("actionEmphasis").toString(), QString{"primary"});
  QCOMPARE(save->property("actionEmphasis").toString(), QString{"secondary"});
  QCOMPARE(saveAndReplay->property("actionEmphasis").toString(),
           QString{"secondary"});
  QVERIFY(!save->isEnabled());
  QVERIFY(!saveAndReplay->isEnabled());
  QVERIFY(!discard->isEnabled());
}

void BacktestTabTest::
    completedDraftEnablesSaveActionsAndReplayUsesPublishedId() {
  auto snapshot = filledSnapshot();
  snapshot.resultId = "0123456789abcdef0123456789abcdef";
  std::atomic_int publishCount = 0;
  std::atomic_bool namesCorrect = true;
  bte::frontend::BacktestTab tab{
      [snapshot](bte::bindings::BacktestConfiguration,
                 bte::core::CancellationToken) {
        return bte::core::Result<bte::bindings::BacktestSnapshot>{snapshot};
      },
      [&publishCount, &namesCorrect](const std::string &resultId,
                                     const std::string &displayName,
                                     bte::core::CancellationToken) {
        ++publishCount;
        if (displayName != "AAPL May 2018") {
          namesCorrect = false;
        }
        return bte::core::Result<std::string>{resultId};
      }};
  auto *run = tab.findChild<QPushButton *>("backtestRunButton");
  auto *save = tab.findChild<QPushButton *>("backtestSaveResultButton");
  auto *saveAndReplay =
      tab.findChild<QPushButton *>("backtestSaveAndReplayButton");
  auto *resultName = tab.findChild<QLineEdit *>("backtestResultNameEdit");
  auto *status = tab.findChild<QLabel *>("backtestStatusLabel");
  auto *scroll = tab.findChild<QScrollArea *>("backtestScrollArea");
  QVERIFY(run != nullptr);
  QVERIFY(save != nullptr);
  QVERIFY(saveAndReplay != nullptr);
  QVERIFY(resultName != nullptr);
  QVERIFY(status != nullptr);
  QVERIFY(scroll != nullptr);
  QVERIFY(!save->isEnabled());
  QVERIFY(!saveAndReplay->isEnabled());
  QCOMPARE(save->text(), QString{"Save Result"});
  QCOMPARE(saveAndReplay->text(), QString{"Save && Replay"});
  QVERIFY(!save->accessibleName().isEmpty());
  QVERIFY(!saveAndReplay->accessibleName().isEmpty());
  QSignalSpy opened{&tab, &bte::frontend::BacktestTab::openResultInReplay};

  QTest::mouseClick(run, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil([save, saveAndReplay] {
    return save->isEnabled() && saveAndReplay->isEnabled();
  }));
  tab.show();
  QVERIFY(QTest::qWaitForWindowExposed(&tab));
  for (const auto &size : {QSize{1024, 768}, QSize{1440, 900}}) {
    tab.resize(size);
    QApplication::processEvents();
    QCOMPARE(scroll->horizontalScrollBar()->maximum(), 0);
    QVERIFY(status->text().contains("Completed"));
    QVERIFY(isVisibleInsideViewport(*status, *scroll));
    QVERIFY(run->isEnabled());
    QVERIFY(isVisibleInsideViewport(*save, *scroll) && save->isEnabled());
    QVERIFY(isVisibleInsideViewport(*saveAndReplay, *scroll) &&
            saveAndReplay->isEnabled());
  }
  resultName->setText("  AAPL May 2018  ");
  QTest::mouseClick(save, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil([&publishCount, save] {
    return publishCount.load() == 1 && save->isEnabled();
  }));
  QCOMPARE(opened.count(), 0);

  auto *symbol = tab.findChild<QComboBox *>("backtestSymbolCombo");
  QVERIFY(symbol != nullptr);
  const auto originalSymbol = symbol->currentText();
  symbol->setCurrentIndex((symbol->currentIndex() + 1) % symbol->count());
  QVERIFY(symbol->currentText() != originalSymbol);
  QTest::mouseClick(saveAndReplay, Qt::LeftButton);
  QTest::mouseClick(saveAndReplay, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil([&publishCount, &opened] {
    return publishCount.load() == 2 && opened.count() == 1;
  }));

  QVERIFY(bte::test::waitUntil([save, saveAndReplay] {
    return save->isEnabled() && saveAndReplay->isEnabled();
  }));
  QCOMPARE(opened.count(), 1);
  QCOMPARE(opened.first().first().toString(),
           QString{"0123456789abcdef0123456789abcdef"});
  QCOMPARE(publishCount.load(), 2);
  QVERIFY(namesCorrect.load());
}

void BacktestTabTest::invalidDisplayNameDoesNotStartResultPublication() {
  auto snapshot = filledSnapshot();
  snapshot.resultId = "0123456789abcdef0123456789abcdef";
  std::atomic_int publishCount = 0;
  bte::frontend::BacktestTab tab{
      [snapshot](bte::bindings::BacktestConfiguration,
                 bte::core::CancellationToken) {
        return bte::core::Result<bte::bindings::BacktestSnapshot>{snapshot};
      },
      [&publishCount](const std::string &, const std::string &,
                      bte::core::CancellationToken) {
        ++publishCount;
        return bte::core::Result<std::string>{"unexpected"};
      }};
  auto *run = tab.findChild<QPushButton *>("backtestRunButton");
  auto *save = tab.findChild<QPushButton *>("backtestSaveResultButton");
  auto *name = tab.findChild<QLineEdit *>("backtestResultNameEdit");
  auto *status = tab.findChild<QLabel *>("backtestStatusLabel");
  QVERIFY(run != nullptr);
  QVERIFY(save != nullptr);
  QVERIFY(name != nullptr);
  QVERIFY(status != nullptr);

  QTest::mouseClick(run, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil([save] { return save->isEnabled(); }));
  // The editor limits Unicode characters, while persistence limits UTF-8
  // bytes. Exercise the byte limit with multibyte characters under 160 chars.
  name->setText(QString(54, QChar{0x4E2D}));
  QTest::mouseClick(save, Qt::LeftButton);

  QVERIFY(status->text().contains("Result name is too long"));
  QVERIFY(save->isEnabled());
  QCOMPARE(publishCount.load(), 0);
}

void BacktestTabTest::saveFailureKeepsDraftAvailableAndNeverNavigates() {
  auto snapshot = filledSnapshot();
  snapshot.resultId = "0123456789abcdef0123456789abcdef";
  std::atomic_int runCount = 0;
  std::atomic_int publishCount = 0;
  bte::frontend::BacktestTab tab{
      [&runCount, snapshot](bte::bindings::BacktestConfiguration,
                            bte::core::CancellationToken) {
        ++runCount;
        return bte::core::Result<bte::bindings::BacktestSnapshot>{snapshot};
      },
      [&publishCount](const std::string &, const std::string &,
                      bte::core::CancellationToken) {
        ++publishCount;
        return bte::core::Result<std::string>{bte::core::makeError(
            bte::core::ErrorCode::internal, "publication failed")};
      }};
  auto *run = tab.findChild<QPushButton *>("backtestRunButton");
  auto *save = tab.findChild<QPushButton *>("backtestSaveResultButton");
  auto *saveAndReplay =
      tab.findChild<QPushButton *>("backtestSaveAndReplayButton");
  auto *status = tab.findChild<QLabel *>("backtestStatusLabel");
  QVERIFY(run != nullptr);
  QVERIFY(save != nullptr);
  QVERIFY(saveAndReplay != nullptr);
  QVERIFY(status != nullptr);
  QSignalSpy opened{&tab, &bte::frontend::BacktestTab::openResultInReplay};

  QTest::mouseClick(run, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil(
      [saveAndReplay] { return saveAndReplay->isEnabled(); }));
  QTest::mouseClick(saveAndReplay, Qt::LeftButton);
  QTest::mouseClick(saveAndReplay, Qt::LeftButton);

  QVERIFY(bte::test::waitUntil([status, save, saveAndReplay] {
    return status->text().contains("Cannot save") && save->isEnabled() &&
           saveAndReplay->isEnabled();
  }));
  QCOMPARE(runCount.load(), 1);
  QCOMPARE(publishCount.load(), 1);
  QCOMPARE(opened.count(), 0);
}

void BacktestTabTest::draftWorkerExceptionsRemainVisibleAndRetryable() {
  const auto resultId = std::string{"0123456789abcdef0123456789abcdef"};
  auto snapshot = filledSnapshot();
  snapshot.resultId = resultId;
  std::atomic_int listCount = 0;
  std::atomic_int publishCount = 0;
  std::atomic_int discardCount = 0;
  bte::frontend::BacktestTab tab{
      [snapshot](bte::bindings::BacktestConfiguration,
                 bte::core::CancellationToken) {
        return bte::core::Result<bte::bindings::BacktestSnapshot>{snapshot};
      },
      [&publishCount](
          const std::string &, const std::string &,
          bte::core::CancellationToken) -> bte::core::Result<std::string> {
        if (++publishCount == 1) {
          throw std::runtime_error{"publish exception"};
        }
        throw 42;
      },
      [&listCount, resultId](bte::core::CancellationToken)
          -> bte::core::Result<bte::bindings::ResultCatalogSnapshot> {
        if (++listCount == 1) {
          throw std::runtime_error{"list exception"};
        }
        if (listCount == 2) {
          throw 42;
        }
        return draftCatalog({resultId});
      },
      [&discardCount](const std::string &,
                      bte::core::CancellationToken) -> bte::core::Result<void> {
        if (++discardCount == 1) {
          throw std::runtime_error{"discard exception"};
        }
        throw 42;
      }};
  auto *status = tab.findChild<QLabel *>("backtestStatusLabel");
  auto *refresh =
      tab.findChild<QPushButton *>("backtestRefreshUnsavedRunsButton");
  auto *drafts = tab.findChild<QComboBox *>("backtestUnsavedRunsCombo");
  auto *discard = tab.findChild<QPushButton *>("backtestDiscardDraftButton");
  auto *run = tab.findChild<QPushButton *>("backtestRunButton");
  auto *save = tab.findChild<QPushButton *>("backtestSaveResultButton");
  QVERIFY(status != nullptr);
  QVERIFY(refresh != nullptr);
  QVERIFY(drafts != nullptr);
  QVERIFY(discard != nullptr);
  QVERIFY(run != nullptr);
  QVERIFY(save != nullptr);

  QVERIFY(bte::test::waitUntil([status] {
    return status->text().contains("Cannot load unsaved runs") &&
           status->text().contains("list exception");
  }));
  QTest::mouseClick(refresh, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil([status, refresh] {
    return status->text().contains("draft list worker failed") &&
           refresh->isEnabled();
  }));
  QTest::mouseClick(refresh, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil([drafts] { return drafts->count() == 1; }));
  QTest::mouseClick(refresh, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil([&listCount, refresh] {
    return listCount.load() == 4 && refresh->isEnabled();
  }));
  QTest::mouseClick(discard, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil([status, discard] {
    return status->text().contains("Cannot discard draft") &&
           status->text().contains("discard exception") && discard->isEnabled();
  }));
  QTest::mouseClick(discard, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil([status, discard] {
    return status->text().contains("draft discard worker failed") &&
           discard->isEnabled();
  }));

  QTest::mouseClick(run, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil([save] { return save->isEnabled(); }));
  QTest::mouseClick(save, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil([status, save] {
    return status->text().contains("Cannot save") &&
           status->text().contains("publish exception") && save->isEnabled();
  }));
  QTest::mouseClick(save, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil([status, save] {
    return status->text().contains("save worker failed") && save->isEnabled();
  }));
}

void BacktestTabTest::nonPersistedTestConstructorsRejectSaveAndDiscard() {
  auto snapshot = filledSnapshot();
  snapshot.resultId = "0123456789abcdef0123456789abcdef";
  const auto runner = [snapshot](bte::bindings::BacktestConfiguration,
                                 bte::core::CancellationToken) {
    return bte::core::Result<bte::bindings::BacktestSnapshot>{snapshot};
  };
  bte::frontend::BacktestTab unsaved{runner};
  auto *run = unsaved.findChild<QPushButton *>("backtestRunButton");
  auto *save = unsaved.findChild<QPushButton *>("backtestSaveResultButton");
  auto *status = unsaved.findChild<QLabel *>("backtestStatusLabel");
  QVERIFY(run != nullptr);
  QVERIFY(save != nullptr);
  QVERIFY(status != nullptr);
  QTest::mouseClick(run, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil([save] { return save->isEnabled(); }));
  QTest::mouseClick(save, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil([status] {
    return status->text().contains(
        "Result saving requires persisted Backtest storage");
  }));

  bte::frontend::BacktestTab noDraftStorage{
      runner, [](const std::string &resultId, const std::string &,
                 bte::core::CancellationToken) {
        return bte::core::Result<std::string>{resultId};
      }};
  auto *drafts =
      noDraftStorage.findChild<QComboBox *>("backtestUnsavedRunsCombo");
  auto *discard =
      noDraftStorage.findChild<QPushButton *>("backtestDiscardDraftButton");
  auto *refresh = noDraftStorage.findChild<QPushButton *>(
      "backtestRefreshUnsavedRunsButton");
  auto *discardStatus =
      noDraftStorage.findChild<QLabel *>("backtestStatusLabel");
  QVERIFY(drafts != nullptr);
  QVERIFY(discard != nullptr);
  QVERIFY(refresh != nullptr);
  QVERIFY(discardStatus != nullptr);
  QVERIFY(bte::test::waitUntil([refresh] { return refresh->isEnabled(); }));
  const auto draftId = QString::fromStdString(snapshot.resultId);
  drafts->addItem(draftId, draftId);
  drafts->setCurrentIndex(0);
  QVERIFY(bte::test::waitUntil([discard] { return discard->isEnabled(); }));
  QTest::mouseClick(discard, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil([discardStatus] {
    return discardStatus->text().contains(
        "Draft discard requires persisted Backtest storage");
  }));
}

void BacktestTabTest::draftActionsIgnoreUnavailableAndReentrantSignals() {
  std::promise<void> allowList;
  auto listGate = allowList.get_future().share();
  std::atomic_int listCalls = 0;
  std::atomic_int publishCalls = 0;
  std::atomic_int discardCalls = 0;
  bte::frontend::BacktestTab tab{
      [](bte::bindings::BacktestConfiguration, bte::core::CancellationToken) {
        return bte::core::Result<bte::bindings::BacktestSnapshot>{
            filledSnapshot()};
      },
      [&publishCalls](const std::string &resultId, const std::string &,
                      bte::core::CancellationToken) {
        ++publishCalls;
        return bte::core::Result<std::string>{resultId};
      },
      [&listCalls, listGate](bte::core::CancellationToken) {
        ++listCalls;
        listGate.wait();
        return bte::core::Result<bte::bindings::ResultCatalogSnapshot>{
            draftCatalog({})};
      },
      [&discardCalls](const std::string &, bte::core::CancellationToken) {
        ++discardCalls;
        return bte::core::Result<void>{};
      }};
  auto *refresh =
      tab.findChild<QPushButton *>("backtestRefreshUnsavedRunsButton");
  auto *save = tab.findChild<QPushButton *>("backtestSaveResultButton");
  auto *discard = tab.findChild<QPushButton *>("backtestDiscardDraftButton");
  QVERIFY(refresh != nullptr);
  QVERIFY(save != nullptr);
  QVERIFY(discard != nullptr);
  const auto started =
      bte::test::waitUntil([&listCalls] { return listCalls.load() == 1; });
  const auto refreshSignal = QMetaObject::invokeMethod(refresh, "clicked");
  const auto saveSignal = QMetaObject::invokeMethod(save, "clicked");
  const auto discardSignal = QMetaObject::invokeMethod(discard, "clicked");
  allowList.set_value();
  QVERIFY(started);
  QVERIFY(refreshSignal);
  QVERIFY(saveSignal);
  QVERIFY(discardSignal);
  QVERIFY(bte::test::waitUntil([refresh] { return refresh->isEnabled(); }));
  QCOMPARE(listCalls.load(), 1);
  QCOMPARE(publishCalls.load(), 0);
  QCOMPARE(discardCalls.load(), 0);
}

void BacktestTabTest::savingOneOfMultipleDraftsKeepsReplayOnThatResult() {
  const auto firstId = std::string{"11111111111111111111111111111111"};
  const auto secondId = std::string{"22222222222222222222222222222222"};
  auto snapshot = filledSnapshot();
  snapshot.resultId = firstId;
  std::mutex draftsMutex;
  auto storedDrafts = std::vector<std::string>{firstId, secondId};
  auto publishedIds = std::vector<std::string>{};
  bte::frontend::BacktestTab tab{
      [snapshot](bte::bindings::BacktestConfiguration,
                 bte::core::CancellationToken) {
        return bte::core::Result<bte::bindings::BacktestSnapshot>{snapshot};
      },
      [&draftsMutex, &storedDrafts,
       &publishedIds](const std::string &resultId, const std::string &,
                      bte::core::CancellationToken) {
        const std::scoped_lock lock{draftsMutex};
        publishedIds.push_back(resultId);
        std::erase(storedDrafts, resultId);
        return bte::core::Result<std::string>{resultId};
      },
      [&draftsMutex, &storedDrafts](bte::core::CancellationToken) {
        const std::scoped_lock lock{draftsMutex};
        return bte::core::Result<bte::bindings::ResultCatalogSnapshot>{
            draftCatalog(storedDrafts)};
      },
      [](const std::string &, bte::core::CancellationToken) {
        return bte::core::Result<void>{};
      }};
  auto *drafts = tab.findChild<QComboBox *>("backtestUnsavedRunsCombo");
  auto *run = tab.findChild<QPushButton *>("backtestRunButton");
  auto *save = tab.findChild<QPushButton *>("backtestSaveResultButton");
  auto *saveAndReplay =
      tab.findChild<QPushButton *>("backtestSaveAndReplayButton");
  QVERIFY(drafts != nullptr);
  QVERIFY(run != nullptr);
  QVERIFY(save != nullptr);
  QVERIFY(saveAndReplay != nullptr);
  QVERIFY(bte::test::waitUntil([drafts] { return drafts->count() == 2; }));
  QSignalSpy opened{&tab, &bte::frontend::BacktestTab::openResultInReplay};

  QTest::mouseClick(run, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil([save] { return save->isEnabled(); }));
  QTest::mouseClick(save, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil([drafts, &secondId] {
    return drafts->count() == 1 &&
           drafts->itemData(0).toString() == QString::fromStdString(secondId);
  }));
  QVERIFY(bte::test::waitUntil(
      [saveAndReplay] { return saveAndReplay->isEnabled(); }));
  QCOMPARE(save->property("resultId").toString(),
           QString::fromStdString(firstId));
  QTest::mouseClick(saveAndReplay, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil([&opened] { return opened.count() == 1; }));
  QCOMPARE(opened.first().first().toString(), QString::fromStdString(firstId));
  const auto expected = std::vector<std::string>{firstId, firstId};
  {
    const std::scoped_lock lock{draftsMutex};
    QCOMPARE(publishedIds, expected);
  }
}

void BacktestTabTest::unsavedRunsLoadSurviveNewRunsAndCanBeDiscarded() {
  const auto firstId = std::string{"11111111111111111111111111111111"};
  const auto secondId = std::string{"22222222222222222222222222222222"};
  const auto newId = std::string{"33333333333333333333333333333333"};
  std::mutex draftsMutex;
  auto storedDrafts = std::vector<std::string>{firstId, secondId};
  auto snapshot = filledSnapshot();
  snapshot.resultId = newId;
  bte::frontend::BacktestTab tab{
      [snapshot](bte::bindings::BacktestConfiguration,
                 bte::core::CancellationToken) {
        return bte::core::Result<bte::bindings::BacktestSnapshot>{snapshot};
      },
      [](const std::string &resultId, const std::string &,
         bte::core::CancellationToken) {
        return bte::core::Result<std::string>{resultId};
      },
      [&draftsMutex, &storedDrafts](bte::core::CancellationToken) {
        const std::scoped_lock lock{draftsMutex};
        return bte::core::Result<bte::bindings::ResultCatalogSnapshot>{
            draftCatalog(storedDrafts)};
      },
      [&draftsMutex, &storedDrafts](const std::string &resultId,
                                    bte::core::CancellationToken) {
        const std::scoped_lock lock{draftsMutex};
        std::erase(storedDrafts, resultId);
        return bte::core::Result<void>{};
      }};
  auto *drafts = tab.findChild<QComboBox *>("backtestUnsavedRunsCombo");
  auto *discard = tab.findChild<QPushButton *>("backtestDiscardDraftButton");
  auto *run = tab.findChild<QPushButton *>("backtestRunButton");
  auto *scroll = tab.findChild<QScrollArea *>("backtestScrollArea");
  auto *status = tab.findChild<QLabel *>("backtestStatusLabel");
  QVERIFY(drafts != nullptr);
  QVERIFY(discard != nullptr);
  QVERIFY(run != nullptr);
  QVERIFY(scroll != nullptr);
  QVERIFY(status != nullptr);

  QVERIFY(bte::test::waitUntil([drafts] { return drafts->count() == 2; }));
  QCOMPARE(drafts->itemData(0).toString(), QString::fromStdString(firstId));
  QCOMPARE(drafts->itemData(1).toString(), QString::fromStdString(secondId));
  QTest::mouseClick(discard, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil([drafts, &secondId] {
    return drafts->count() == 1 &&
           drafts->itemData(0).toString() == QString::fromStdString(secondId);
  }));

  QTest::mouseClick(run, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil([drafts, &newId] {
    return drafts->findData(QString::fromStdString(newId)) >= 0;
  }));
  QCOMPARE(drafts->count(), 2);
  QVERIFY(drafts->findData(QString::fromStdString(secondId)) >= 0);

  tab.show();
  QVERIFY(QTest::qWaitForWindowExposed(&tab));
  for (const auto &size : {QSize{1024, 768}, QSize{1440, 900}}) {
    tab.resize(size);
    QApplication::processEvents();
    QCOMPARE(scroll->horizontalScrollBar()->maximum(), 0);
    QVERIFY(status->text().contains("Completed"));
    QVERIFY(isVisibleInsideViewport(*drafts, *scroll) && drafts->count() == 2);
    QVERIFY(isVisibleInsideViewport(*discard, *scroll) && discard->isEnabled());
  }
}

void BacktestTabTest::exposesAccessibleRunConfiguration() {
  const bte::frontend::BacktestTab tab;

  const auto *strategy = tab.findChild<QComboBox *>("backtestStrategyCombo");
  const auto *run = tab.findChild<QPushButton *>("backtestRunButton");
  QVERIFY(strategy != nullptr);
  QVERIFY(run != nullptr);
  QCOMPARE(strategy->currentText(), QString{"Starter market buy"});
  QVERIFY(!run->shortcut().isEmpty());
  QVERIFY(!tab.accessibleName().isEmpty());

  const auto widgets = tab.findChildren<QWidget *>();
  for (const auto *widget : widgets) {
    if (widget->objectName().startsWith("backtest")) {
      QVERIFY2(!widget->accessibleName().isEmpty(),
               qPrintable(widget->objectName()));
    }
  }
}

void BacktestTabTest::disabledActionsUseTheNeutralButtonColor() {
  bte::frontend::BacktestTab tab;
  auto *save = tab.findChild<QPushButton *>("backtestSaveResultButton");
  QVERIFY(save != nullptr);
  QVERIFY(!save->isEnabled());

  tab.resize(1440, 900);
  tab.show();
  QVERIFY(QTest::qWaitForWindowExposed(&tab));
  QApplication::processEvents();

  const auto image =
      save->grab().toImage().convertToFormat(QImage::Format_RGB32);
  QVERIFY(!image.isNull());
  const auto interiorColor = image.pixelColor(8, image.height() / 2);
  const QColor expectedColor{0x26, 0x37, 0x47};
  QCOMPARE(interiorColor, expectedColor);
  const auto disabledBorderColor =
      bte::test::contrast::mostContrastingVerticalEdgeColor(image,
                                                            interiorColor);
  const auto disabledBorderContrast =
      bte::test::contrast::ratio(disabledBorderColor, interiorColor);
  QVERIFY2(bte::test::contrast::ratio(
               bte::test::contrast::brightestInteriorColor(image),
               bte::test::contrast::dominantInteriorColor(image)) >= 4.5,
           "Disabled-action text must meet the 4.5:1 text contrast target");
  QVERIFY2(disabledBorderContrast >= 3.0,
           qPrintable(QString{"Disabled border %1 against fill %2 gives %3:1 "
                              "at DPR %4, image %5x%6"}
                          .arg(disabledBorderColor.name())
                          .arg(interiorColor.name())
                          .arg(disabledBorderContrast)
                          .arg(image.devicePixelRatio())
                          .arg(image.width())
                          .arg(image.height())));
}

void BacktestTabTest::defaultInputBorderMeetsTheControlContrastTarget() {
  bte::frontend::BacktestTab tab;
  auto *symbol = tab.findChild<QComboBox *>("backtestSymbolCombo");
  QVERIFY(symbol != nullptr);

  tab.resize(1024, 768);
  tab.show();
  QVERIFY(QTest::qWaitForWindowExposed(&tab));
  QApplication::processEvents();

  const auto image =
      symbol->grab().toImage().convertToFormat(QImage::Format_RGB32);
  QVERIFY(!image.isNull());
  const auto fillColor = bte::test::contrast::dominantInteriorColor(image);
  const auto borderColor =
      bte::test::contrast::mostContrastingVerticalEdgeColor(image, fillColor);
  const auto borderContrast =
      bte::test::contrast::ratio(borderColor, fillColor);
  QVERIFY2(borderContrast >= 3.0,
           qPrintable(QString{"Input border %1 against fill %2 gives %3:1 "
                              "at DPR %4, image %5x%6"}
                          .arg(borderColor.name())
                          .arg(fillColor.name())
                          .arg(borderContrast)
                          .arg(image.devicePixelRatio())
                          .arg(image.width())
                          .arg(image.height())));
}

void BacktestTabTest::
    primaryActionTextMeetsContrastTargetInNormalAndHoverStates() {
  bte::frontend::BacktestTab tab;
  auto *run = tab.findChild<QPushButton *>("backtestRunButton");
  QVERIFY(run != nullptr);
  run->setEnabled(true);

  tab.resize(1024, 768);
  tab.show();
  QVERIFY(QTest::qWaitForWindowExposed(&tab));
  QApplication::processEvents();

  const auto image = [run] {
    return run->grab().toImage().convertToFormat(QImage::Format_RGB32);
  };
  const auto normalImage = image();
  QVERIFY(!normalImage.isNull());
  QVERIFY2(
      bte::test::contrast::ratio(
          bte::test::contrast::brightestInteriorColor(normalImage),
          bte::test::contrast::dominantInteriorColor(normalImage)) >= 4.5,
      "Enabled primary-action text must meet the 4.5:1 text contrast target");

  QTest::mouseMove(run, run->rect().center());
  QApplication::processEvents();
  const auto hoverImage = image();
  QVERIFY(!hoverImage.isNull());
  QVERIFY2(
      bte::test::contrast::ratio(
          bte::test::contrast::brightestInteriorColor(hoverImage),
          bte::test::contrast::dominantInteriorColor(hoverImage)) >= 4.5,
      "Hovered primary-action text must meet the 4.5:1 text contrast target");
}

void BacktestTabTest::focusedPrimaryActionHasAContrastingFocusRing() {
  bte::frontend::BacktestTab tab;
  auto *run = tab.findChild<QPushButton *>("backtestRunButton");
  QVERIFY(run != nullptr);
  run->setEnabled(true);

  tab.resize(1024, 768);
  tab.show();
  QVERIFY(QTest::qWaitForWindowExposed(&tab));
  run->setFocus(Qt::OtherFocusReason);
  QVERIFY(
      bte::test::waitUntil([&] { return QApplication::focusWidget() == run; }));
  QApplication::processEvents();

  const auto image =
      run->grab().toImage().convertToFormat(QImage::Format_RGB32);
  QVERIFY(!image.isNull());
  const auto fillColor = bte::test::contrast::dominantInteriorColor(image);
  const auto focusBorderColor =
      bte::test::contrast::mostContrastingVerticalEdgeColor(image, fillColor);
  QVERIFY2(bte::test::contrast::ratio(focusBorderColor, fillColor) >= 3.0,
           "The focused primary-action border must meet the 3:1 control "
           "contrast target");
}

void BacktestTabTest::compactAndWideViewportsKeepBacktestReachable() {
  bte::frontend::BacktestTab tab;
  tab.resize(1024, 768);
  tab.show();
  QVERIFY(QTest::qWaitForWindowExposed(&tab));

  auto *scroll = tab.findChild<QScrollArea *>("backtestScrollArea");
  auto *symbol = tab.findChild<QComboBox *>("backtestSymbolCombo");
  auto *strategy = tab.findChild<QComboBox *>("backtestStrategyCombo");
  auto *run = tab.findChild<QPushButton *>("backtestRunButton");
  auto *configuration = tab.findChild<QGroupBox *>("backtestConfigurationBox");
  auto *unsavedRuns = tab.findChild<QGroupBox *>("backtestUnsavedRunsBox");
  auto *drafts = tab.findChild<QComboBox *>("backtestUnsavedRunsCombo");
  auto *status = tab.findChild<QLabel *>("backtestStatusLabel");
  auto *saveActions = tab.findChild<QWidget *>("backtestSaveActions");
  auto *title = tab.findChild<QLabel *>("backtestTitleLabel");
  auto *scope = tab.findChild<QLabel *>("backtestScopeLabel");
  QVERIFY(scroll && symbol && strategy && run && configuration && unsavedRuns &&
          drafts && status && saveActions && title && scope);
  QCOMPARE(configuration->sizePolicy().verticalPolicy(), QSizePolicy::Maximum);
  QCOMPARE(unsavedRuns->sizePolicy().verticalPolicy(), QSizePolicy::Maximum);
  QCOMPARE(drafts->placeholderText(), QString{"No unsaved runs"});
  const auto saveActionsPosition =
      saveActions->mapTo(scroll->widget(), QPoint{0, 0});
  const auto statusPosition = status->mapTo(scroll->widget(), QPoint{0, 0});
  const auto statusToSaveGap =
      saveActionsPosition.y() - statusPosition.y() - status->height();
  QVERIFY2(
      statusToSaveGap >= 0 && statusToSaveGap <= 32,
      qPrintable(QString{"Status-to-save gap is %1 px"}.arg(statusToSaveGap)));
  const auto titlePosition = title->mapTo(scroll->widget(), QPoint{0, 0});
  const auto scopePosition = scope->mapTo(scroll->widget(), QPoint{0, 0});
  const auto configurationPosition =
      configuration->mapTo(scroll->widget(), QPoint{0, 0});
  const auto titleToScopeGap =
      scopePosition.y() - titlePosition.y() - title->height();
  QVERIFY(titleToScopeGap >= 0 && titleToScopeGap <= 24);
  const auto scopeToConfigurationGap =
      configurationPosition.y() - scopePosition.y() - scope->height();
  QVERIFY(scopeToConfigurationGap >= 0 && scopeToConfigurationGap <= 24);
  QCOMPARE(scroll->horizontalScrollBar()->maximum(), 0);
  QVERIFY(run->isVisible());
  const auto runPosition = run->mapTo(scroll->viewport(), QPoint{0, 0});
  QVERIFY(runPosition.y() >= 0);
  QVERIFY(runPosition.y() + run->height() <= scroll->viewport()->height());

  symbol->setFocus();
  QCOMPARE(tab.focusWidget(), symbol);
  QTest::keyClick(symbol, Qt::Key_Tab);
  QCOMPARE(tab.focusWidget(), strategy);
  auto reachedRun = false;
  for (auto index = 0; index < 12 && !reachedRun; ++index) {
    QTest::keyClick(tab.focusWidget(), Qt::Key_Tab);
    reachedRun = tab.focusWidget() == run;
  }
  QVERIFY(reachedRun);

  tab.resize(1200, 800);
  QCoreApplication::processEvents();
  QCOMPARE(scroll->horizontalScrollBar()->maximum(), 0);
  QVERIFY(run->isVisible());
  const auto mediumSaveActionsPosition =
      saveActions->mapTo(scroll->widget(), QPoint{0, 0});
  const auto mediumStatusPosition =
      status->mapTo(scroll->widget(), QPoint{0, 0});
  const auto mediumStatusToSaveGap = mediumSaveActionsPosition.y() -
                                     mediumStatusPosition.y() -
                                     status->height();
  QVERIFY2(mediumStatusToSaveGap >= 0 && mediumStatusToSaveGap <= 32,
           qPrintable(QString{"Medium status-to-save gap is %1 px"}.arg(
               mediumStatusToSaveGap)));

  tab.resize(1440, 900);
  QCoreApplication::processEvents();
  QCOMPARE(scroll->horizontalScrollBar()->maximum(), 0);
  QVERIFY(run->isVisible());
  const auto wideSaveActionsPosition =
      saveActions->mapTo(scroll->widget(), QPoint{0, 0});
  const auto wideStatusPosition = status->mapTo(scroll->widget(), QPoint{0, 0});
  const auto wideStatusToSaveGap =
      wideSaveActionsPosition.y() - wideStatusPosition.y() - status->height();
  QVERIFY2(wideStatusToSaveGap >= 0 && wideStatusToSaveGap <= 32,
           qPrintable(QString{"Wide status-to-save gap is %1 px"}.arg(
               wideStatusToSaveGap)));

  tab.resize(1440, 1200);
  QCoreApplication::processEvents();
  const auto tallStatusPosition = status->mapTo(scroll->widget(), QPoint{0, 0});
  const auto tallSaveActionsPosition =
      saveActions->mapTo(scroll->widget(), QPoint{0, 0});
  const auto tallStatusToSaveGap =
      tallSaveActionsPosition.y() - tallStatusPosition.y() - status->height();
  QVERIFY2(tallStatusToSaveGap >= 0 && tallStatusToSaveGap <= 32,
           qPrintable(QString{"Tall status-to-save gap is %1 px"}.arg(
               tallStatusToSaveGap)));
  QVERIFY2(status->height() <= status->sizeHint().height() + 4,
           qPrintable(QString{"Tall status grew to %1 px (hint %2 px)"}
                          .arg(status->height())
                          .arg(status->sizeHint().height())));
}

void BacktestTabTest::calendarYearsAreDirectlySelectable() {
  bte::frontend::BacktestTab tab;

  auto *start = tab.findChild<QDateEdit *>("backtestStartDateEdit");
  auto *startYear = tab.findChild<QComboBox *>("backtestStartYearCombo");
  auto *endYear = tab.findChild<QComboBox *>("backtestEndYearCombo");
  QVERIFY(start != nullptr);
  QVERIFY(startYear != nullptr);
  QVERIFY(endYear != nullptr);
  QVERIFY(start->calendarWidget()->isAncestorOf(startYear));
  const auto *end = tab.findChild<QDateEdit *>("backtestEndDateEdit");
  QVERIFY(end != nullptr);
  QVERIFY(end->calendarWidget()->isAncestorOf(endYear));
  QVERIFY(startYear->count() > 100);
  QCOMPARE(startYear->currentText(), QString{"2018"});
  QVERIFY(startYear->minimumWidth() >= 88);
  QVERIFY(endYear->minimumWidth() >= 88);

  startYear->setCurrentText("2035");
  QCOMPARE(start->calendarWidget()->yearShown(), 2035);

  start->setDate(QDate{2024, 2, 29});
  QCOMPARE(startYear->currentText(), QString{"2024"});

  startYear->setCurrentIndex(0);
  QCOMPARE(start->calendarWidget()->yearShown(), start->minimumDate().year());
  startYear->setCurrentIndex(startYear->count() - 1);
  QCOMPARE(start->calendarWidget()->yearShown(), start->maximumDate().year());
  startYear->setCurrentText("10000");
  QCOMPARE(start->calendarWidget()->yearShown(), start->maximumDate().year());
}

void BacktestTabTest::runExecutesOffTheUiThreadAndDisplaysFill() {
  std::atomic_bool ranOffUiThread = false;
  bte::frontend::BacktestTab tab{[&ranOffUiThread](
                                     bte::bindings::BacktestConfiguration,
                                     bte::core::CancellationToken) {
    ranOffUiThread =
        QThread::currentThread() != QCoreApplication::instance()->thread();
    return bte::core::Result<bte::bindings::BacktestSnapshot>{filledSnapshot()};
  }};

  auto *run = tab.findChild<QPushButton *>("backtestRunButton");
  auto *status = tab.findChild<QLabel *>("backtestStatusLabel");
  auto *equity = tab.findChild<QLabel *>("backtestEquityLabel");
  auto *pnl = tab.findChild<QLabel *>("backtestPnlLabel");
  auto *trades = tab.findChild<QTableView *>("backtestTradeLogTable");
  QVERIFY(run != nullptr);
  QVERIFY(status != nullptr);
  QVERIFY(equity != nullptr);
  QVERIFY(pnl != nullptr);
  QVERIFY(trades != nullptr);

  QTest::mouseClick(run, Qt::LeftButton);

  QVERIFY(bte::test::waitUntil(
      [&status] { return status->text().contains("Completed"); }));
  QVERIFY(ranOffUiThread);
  QVERIFY(run->isEnabled());
  QVERIFY(!equity->text().contains("--"));
  QVERIFY(!pnl->text().contains("--"));
  QCOMPARE(equity->accessibleName(), equity->text());
  QCOMPARE(status->accessibleName(), status->text());
  QCOMPARE(trades->model()->rowCount(), 1);
}

void BacktestTabTest::largeBacktestFillLogDoesNotBlockEventLoop() {
  constexpr auto barCount = 315'578;
  bte::frontend::BacktestTab tab{
      [](const bte::bindings::BacktestConfiguration &,
         const bte::core::CancellationToken &cancellation) {
        std::vector<bte::core::Bar> bars;
        bars.reserve(barCount);
        for (int index = 0; index < barCount; ++index) {
          const auto close = index % 2 == 0 ? 101.0 : 99.0;
          bars.push_back({.ts = bte::core::Timestamp{std::chrono::hours{index}},
                          .open = 100.0,
                          .high = 102.0,
                          .low = 98.0,
                          .close = close,
                          .volume = 1000.0});
        }
        const bte::strategy::SelectableStrategyPlan plan{
            .buy = {.conditions = {{.comparison =
                                        bte::strategy::Comparison::greaterThan,
                                    .threshold = 100.0}}},
            .sell = {.conditions = {
                         {.comparison = bte::strategy::Comparison::lessThan,
                          .threshold = 100.0}}}};
        return bte::bindings::runBacktestSession(std::move(bars), 100'000.0, 1,
                                                 plan, cancellation);
      }};
  auto *run = tab.findChild<QPushButton *>("backtestRunButton");
  auto *tradeLog = tab.findChild<QTableView *>("backtestTradeLogTable");
  QVERIFY(run && tradeLog);
  tab.show();
  auto insertions = 0;
  QObject::connect(tradeLog->model(), &QAbstractItemModel::rowsInserted, &tab,
                   [&insertions] { ++insertions; });
  auto lastTick = std::chrono::steady_clock::now();
  auto longestGap = std::chrono::steady_clock::duration::zero();
  QTimer heartbeat;
  heartbeat.setInterval(10);
  QObject::connect(&heartbeat, &QTimer::timeout, &tab, [&] {
    const auto now = std::chrono::steady_clock::now();
    longestGap = std::max(longestGap, now - lastTick);
    lastTick = now;
  });
  heartbeat.start();
  run->click();
  QVERIFY(bte::test::waitUntil(
      [&] { return tradeLog->model()->rowCount() == barCount - 1; },
      std::chrono::seconds{60}));
  QTest::qWait(30);
  const auto delay =
      std::chrono::duration_cast<std::chrono::milliseconds>(longestGap);
  qInfo() << "Longest GUI heartbeat gap (ms):" << delay.count()
          << "Rows inserted signals:" << insertions;
  QVERIFY2(delay < std::chrono::milliseconds{500},
           "GUI event loop stalled while displaying fills");
  QVERIFY(insertions <= 1);
  QCOMPARE(tradeLog->model()->index(0, 1).data().toString(), QString{"Buy"});
  QCOMPARE(tradeLog->model()->index(barCount - 2, 1).data().toString(),
           QString{"Buy"});
  const auto *model = tradeLog->model();
  QCOMPARE(model->columnCount(), 5);
  QCOMPARE(model->headerData(4, Qt::Horizontal).toString(), QString{"Amount"});
  QCOMPARE(model->index(0, 0).data().toString(),
           QString{"1970-01-01T01:00:00Z"});
  QCOMPARE(model->index(0, 2).data().toString(), QString{"$100.0100"});
  QCOMPARE(model->index(0, 3).data().toString(), QString{"1"});
  QCOMPARE(model->index(0, 4).data().toString(), QString{"$100.01"});
  QCOMPARE(model->index(1, 1).data().toString(), QString{"Sell"});
  QVERIFY(!model->index(barCount - 1, 0).isValid());
  QVERIFY(!model->data(QModelIndex{}).isValid());
  QVERIFY(!model->data(model->index(0, 0), Qt::EditRole).isValid());
  const QStandardItemModel unrelatedModel{1, 1};
  QVERIFY(unrelatedModel.index(0, 0).isValid());
  QVERIFY(!model->data(unrelatedModel.index(0, 0)).isValid());
  QVERIFY(!model->headerData(5, Qt::Horizontal).isValid());
  QVERIFY(!model->headerData(-1, Qt::Horizontal).isValid());
  QVERIFY(!model->headerData(0, Qt::Horizontal, Qt::EditRole).isValid());
  QVERIFY(!model->headerData(0, Qt::Vertical).isValid());
  QCOMPARE(model->rowCount(model->index(0, 0)), 0);
  QCOMPARE(model->columnCount(model->index(0, 0)), 0);
}

void BacktestTabTest::
    runningBacktestKeepsStatusAndCancelReachableAtCompactAndWideSizes() {
  std::atomic_bool started = false;
  std::atomic_bool release = false;
  bte::frontend::BacktestTab tab{[&started, &release](
                                     bte::bindings::BacktestConfiguration,
                                     bte::core::CancellationToken) {
    started.store(true);
    const auto timeout =
        std::chrono::steady_clock::now() + std::chrono::seconds{5};
    while (!release.load() && std::chrono::steady_clock::now() < timeout) {
      QThread::msleep(1);
    }
    return bte::core::Result<bte::bindings::BacktestSnapshot>{filledSnapshot()};
  }};
  auto *scroll = tab.findChild<QScrollArea *>("backtestScrollArea");
  auto *run = tab.findChild<QPushButton *>("backtestRunButton");
  auto *cancel = tab.findChild<QPushButton *>("backtestCancelOperationButton");
  auto *status = tab.findChild<QLabel *>("backtestStatusLabel");
  auto *save = tab.findChild<QPushButton *>("backtestSaveResultButton");
  QVERIFY(scroll != nullptr);
  QVERIFY(run != nullptr);
  QVERIFY(cancel != nullptr);
  QVERIFY(status != nullptr);
  QVERIFY(save != nullptr);

  tab.resize(1024, 768);
  tab.show();
  QVERIFY(QTest::qWaitForWindowExposed(&tab));
  QTest::mouseClick(run, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil([&started] { return started.load(); }));

  for (const auto &size : {QSize{1024, 768}, QSize{1440, 900}}) {
    tab.resize(size);
    QApplication::processEvents();
    QCOMPARE(scroll->horizontalScrollBar()->maximum(), 0);
    QVERIFY(status->text().contains("Running"));
    QVERIFY(isVisibleInsideViewport(*status, *scroll));
    QVERIFY(!run->isEnabled());
    QVERIFY(isVisibleInsideViewport(*cancel, *scroll) && cancel->isEnabled());
    QVERIFY(!save->isEnabled());
  }

  release.store(true);
  QVERIFY(bte::test::waitUntil([&status, &run] {
    return run->isEnabled() && status->text().contains("Completed");
  }));
}

void BacktestTabTest::failedRunClearsPriorResultAndPreservesError() {
  std::atomic_int invocation = 0;
  bte::frontend::BacktestTab tab{
      [&invocation](bte::bindings::BacktestConfiguration,
                    bte::core::CancellationToken) {
        if (invocation.fetch_add(1) == 0) {
          return bte::core::Result<bte::bindings::BacktestSnapshot>{
              filledSnapshot()};
        }
        return bte::core::Result<bte::bindings::BacktestSnapshot>{
            bte::core::makeError(bte::core::ErrorCode::notFound,
                                 "source file is missing")};
      }};

  auto *run = tab.findChild<QPushButton *>("backtestRunButton");
  auto *status = tab.findChild<QLabel *>("backtestStatusLabel");
  auto *cash = tab.findChild<QLabel *>("backtestCashLabel");
  auto *equity = tab.findChild<QLabel *>("backtestEquityLabel");
  auto *pnl = tab.findChild<QLabel *>("backtestPnlLabel");
  auto *bars = tab.findChild<QLabel *>("backtestBarsLabel");
  auto *trades = tab.findChild<QTableView *>("backtestTradeLogTable");
  auto *scroll = tab.findChild<QScrollArea *>("backtestScrollArea");
  auto *save = tab.findChild<QPushButton *>("backtestSaveResultButton");
  auto *saveAndReplay =
      tab.findChild<QPushButton *>("backtestSaveAndReplayButton");
  QVERIFY(run != nullptr);
  QVERIFY(status != nullptr);
  QVERIFY(cash != nullptr);
  QVERIFY(equity != nullptr);
  QVERIFY(pnl != nullptr);
  QVERIFY(bars != nullptr);
  QVERIFY(trades != nullptr);
  QVERIFY(scroll != nullptr);
  QVERIFY(save != nullptr);
  QVERIFY(saveAndReplay != nullptr);

  tab.show();
  QVERIFY(QTest::qWaitForWindowExposed(&tab));

  QTest::mouseClick(run, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil(
      [&trades] { return trades->model()->rowCount() == 1; }));
  QCOMPARE(trades->model()->rowCount(), 1);
  QTest::mouseClick(run, Qt::LeftButton);

  QVERIFY(bte::test::waitUntil(
      [&status] { return status->text().contains("source file is missing"); }));
  QCOMPARE(trades->model()->rowCount(), 0);
  QVERIFY(cash->text().contains("--"));
  QVERIFY(equity->text().contains("--"));
  QVERIFY(pnl->text().contains("--"));
  QVERIFY(bars->text().contains("--"));
  for (const auto &size : {QSize{1024, 768}, QSize{1440, 900}}) {
    tab.resize(size);
    QApplication::processEvents();
    QCOMPARE(scroll->horizontalScrollBar()->maximum(), 0);
    QVERIFY(status->text().contains("source file is missing"));
    QVERIFY(isVisibleInsideViewport(*status, *scroll));
    QVERIFY(run->isEnabled());
    QVERIFY(!save->isEnabled());
    QVERIFY(!saveAndReplay->isEnabled());
  }
}

void BacktestTabTest::presentsRejectedAndCancelledOutcomes() {
  const auto runOutcome = [](const bte::bindings::BacktestOutcome outcome,
                             const QString &expectedText) {
    bte::frontend::BacktestTab tab{
        [outcome](bte::bindings::BacktestConfiguration,
                  bte::core::CancellationToken) {
          return bte::core::Result<bte::bindings::BacktestSnapshot>{
              noFillSnapshot(outcome)};
        }};
    auto *run = tab.findChild<QPushButton *>("backtestRunButton");
    auto *status = tab.findChild<QLabel *>("backtestStatusLabel");
    auto *trades = tab.findChild<QTableView *>("backtestTradeLogTable");
    QVERIFY(run != nullptr);
    QVERIFY(status != nullptr);
    QVERIFY(trades != nullptr);

    QTest::mouseClick(run, Qt::LeftButton);
    QVERIFY(bte::test::waitUntil([&status, expectedText] {
      return status->text().contains(expectedText);
    }));
    QCOMPARE(trades->model()->rowCount(), 0);
  };

  runOutcome(bte::bindings::BacktestOutcome::rejectedInsufficientCash,
             "insufficient cash");
  runOutcome(bte::bindings::BacktestOutcome::cancelledNoFutureMarketData,
             "no future market data");
}

void BacktestTabTest::runSubmitsEveryVisibleConfigurationField() {
  std::mutex captureMutex;
  std::optional<bte::bindings::BacktestConfiguration> captured;
  bte::frontend::BacktestTab tab{
      [&captureMutex, &captured](bte::bindings::BacktestConfiguration config,
                                 bte::core::CancellationToken) {
        const std::scoped_lock lock{captureMutex};
        captured = std::move(config);
        return bte::core::Result<bte::bindings::BacktestSnapshot>{
            filledSnapshot()};
      }};
  auto *symbol = tab.findChild<QComboBox *>("backtestSymbolCombo");
  auto *start = tab.findChild<QDateEdit *>("backtestStartDateEdit");
  auto *end = tab.findChild<QDateEdit *>("backtestEndDateEdit");
  auto *capital =
      tab.findChild<QDoubleSpinBox *>("backtestInitialCapitalSpinBox");
  auto *quantity = tab.findChild<QSpinBox *>("backtestQuantitySpinBox");
  auto *run = tab.findChild<QPushButton *>("backtestRunButton");
  auto *status = tab.findChild<QLabel *>("backtestStatusLabel");
  QVERIFY(symbol != nullptr);
  QVERIFY(start != nullptr);
  QVERIFY(end != nullptr);
  QVERIFY(capital != nullptr);
  QVERIFY(quantity != nullptr);
  QVERIFY(run != nullptr);
  QVERIFY(status != nullptr);

  symbol->setCurrentText("MSFT");
  start->setDate(QDate{2020, 2, 3});
  end->setDate(QDate{2021, 4, 5});
  capital->setValue(12'345.67);
  quantity->setValue(321);
  QTest::mouseClick(run, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil(
      [&status] { return status->text().contains("Completed"); }));

  const std::scoped_lock lock{captureMutex};
  QVERIFY(captured.has_value());
  QCOMPARE(captured->symbol, QString{"MSFT"});
  QCOMPARE(captured->schema, QString{"ohlcv-1h"});
  QCOMPARE(captured->startDate, QDate(2020, 2, 3));
  QCOMPARE(captured->endDate, QDate(2021, 4, 5));
  QCOMPARE(captured->initialCapital, 12'345.67);
  QCOMPARE(captured->quantityShares, 321);
}

void BacktestTabTest::destructionCancelsAndJoinsActiveRun() {
  std::atomic_bool started = false;
  std::atomic_bool observedCancellation = false;
  auto tab = std::make_unique<bte::frontend::BacktestTab>(
      [&started, &observedCancellation](bte::bindings::BacktestConfiguration,
                                        bte::core::CancellationToken token) {
        started.store(true);
        while (!token.isCancellationRequested()) {
          QThread::msleep(1);
        }
        observedCancellation.store(true);
        return bte::core::Result<bte::bindings::BacktestSnapshot>{
            bte::core::makeError(bte::core::ErrorCode::cancelled,
                                 "backtest was cancelled")};
      });
  auto *run = tab->findChild<QPushButton *>("backtestRunButton");
  QVERIFY(run != nullptr);
  QTest::mouseClick(run, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil([&started] { return started.load(); }));

  tab.reset();

  QVERIFY(observedCancellation.load());
}

void BacktestTabTest::workerExceptionIsPresentedAsAnError() {
  bte::frontend::BacktestTab tab{
      [](bte::bindings::BacktestConfiguration, bte::core::CancellationToken)
          -> bte::core::Result<bte::bindings::BacktestSnapshot> {
        throw std::runtime_error{"unexpected runner failure"};
      }};
  auto *run = tab.findChild<QPushButton *>("backtestRunButton");
  auto *status = tab.findChild<QLabel *>("backtestStatusLabel");
  QVERIFY(run != nullptr);
  QVERIFY(status != nullptr);

  QTest::mouseClick(run, Qt::LeftButton);

  QVERIFY(bte::test::waitUntil([&status] {
    return status->text().contains("unexpected runner failure");
  }));
  QVERIFY(run->isEnabled());
}

void BacktestTabTest::unknownWorkerExceptionIsPresentedAsAnError() {
  bte::frontend::BacktestTab tab{
      [](bte::bindings::BacktestConfiguration, bte::core::CancellationToken)
          -> bte::core::Result<bte::bindings::BacktestSnapshot> { throw 7; }};
  auto *run = tab.findChild<QPushButton *>("backtestRunButton");
  auto *status = tab.findChild<QLabel *>("backtestStatusLabel");
  QVERIFY(run != nullptr);
  QVERIFY(status != nullptr);

  QTest::mouseClick(run, Qt::LeftButton);

  QVERIFY(bte::test::waitUntil(
      [&status] { return status->text().contains("backtest worker failed"); }));
  QVERIFY(run->isEnabled());
}

void BacktestTabTest::pythonDraftIsFrozenAndPassedToTheRunWorker() {
  std::mutex captureMutex;
  std::optional<bte::bindings::BacktestConfiguration> captured;
  std::atomic_int calls = 0;
  bte::frontend::BacktestTab tab{
      [&captureMutex, &captured,
       &calls](bte::bindings::BacktestConfiguration configuration,
               bte::core::CancellationToken) {
        {
          const std::scoped_lock lock{captureMutex};
          captured = std::move(configuration);
        }
        ++calls;
        return bte::core::Result<bte::bindings::BacktestSnapshot>{
            filledSnapshot()};
      }};
  tab.setConsentProvider([](const std::string &) { return true; });
  tab.setPythonStrategyDraft("def create_strategy(params):\n    return None\n",
                             "{\"quantity\":3}");
  auto *run = tab.findChild<QPushButton *>("backtestRunButton");
  QVERIFY(run != nullptr);
  QVERIFY(run->isEnabled());
  QTest::mouseClick(run, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil(
      [&calls, run] { return calls.load() == 1 && run->isEnabled(); }));
  const std::scoped_lock lock{captureMutex};
  QVERIFY(captured.has_value());
  QVERIFY(captured->pythonStrategy.has_value());
  QCOMPARE(QString::fromStdString(captured->pythonStrategy->sourceUtf8),
           QString{"def create_strategy(params):\n    return None\n"});
  QCOMPARE(
      QString::fromStdString(captured->pythonStrategy->canonicalParametersJson),
      QString{"{\"quantity\":3}"});
  QVERIFY(captured->pythonStrategy->sourceConsentGranted);
  QVERIFY(!captured->selectableStrategy.has_value());
}

void BacktestTabTest::pythonCompletionStatusNeverNamesAnotherStrategy() {
  using Outcome = bte::bindings::BacktestOutcome;
  for (const auto outcome :
       {Outcome::filled, Outcome::rejectedInsufficientCash,
        Outcome::cancelledNoFutureMarketData, Outcome::completedNoSignal}) {
    bte::frontend::BacktestTab tab{
        [outcome](bte::bindings::BacktestConfiguration,
                  bte::core::CancellationToken) {
          auto snapshot = outcome == Outcome::filled ? filledSnapshot()
                                                     : noFillSnapshot(outcome);
          snapshot.outcome = outcome;
          return bte::core::Result<bte::bindings::BacktestSnapshot>{snapshot};
        }};
    tab.setConsentProvider([](const std::string &) { return true; });
    tab.setPythonStrategyDraft("source", "{}");
    auto *run = tab.findChild<QPushButton *>("backtestRunButton");
    auto *status = tab.findChild<QLabel *>("backtestStatusLabel");
    QVERIFY(run != nullptr);
    QVERIFY(status != nullptr);
    QTest::mouseClick(run, Qt::LeftButton);
    QVERIFY(bte::test::waitUntil(
        [status] { return status->text().contains("Completed"); }));
    QVERIFY(status->text().contains("Python"));
    QVERIFY(!status->text().contains("starter"));
    QVERIFY(!status->text().contains("selectable"));
    if (outcome == Outcome::completedNoSignal) {
      QVERIFY(status->text().contains("no orders"));
    }
  }
}

void BacktestTabTest::terminalRunStatusTakesPrecedenceOverOrderOutcome() {
  using Status = bte::results::RunStatus;
  const std::array cases{
      std::pair{Status::failed, QString{"Backtest failed"}},
      std::pair{Status::canceled, QString{"Backtest canceled"}},
      std::pair{Status::interrupted, QString{"Backtest interrupted"}},
      std::pair{Status::incomplete, QString{"Backtest incomplete"}},
      std::pair{Status::running, QString{"Backtest running"}},
      std::pair{static_cast<Status>(255), QString{"Backtest unknown"}}};
  for (const auto &example : cases) {
    bte::frontend::BacktestTab tab{
        [example](bte::bindings::BacktestConfiguration,
                  bte::core::CancellationToken) {
          auto snapshot = filledSnapshot();
          snapshot.status = example.first;
          snapshot.terminalReason = "audit callback failure";
          return bte::core::Result<bte::bindings::BacktestSnapshot>{snapshot};
        }};
    auto *run = tab.findChild<QPushButton *>("backtestRunButton");
    auto *status = tab.findChild<QLabel *>("backtestStatusLabel");
    auto *diagnostics =
        tab.findChild<QPlainTextEdit *>("backtestStrategyDiagnostics");
    QVERIFY(run != nullptr);
    QVERIFY(status != nullptr);
    QVERIFY(diagnostics != nullptr);
    QTest::mouseClick(run, Qt::LeftButton);
    QVERIFY(bte::test::waitUntil([run] { return run->isEnabled(); }));
    QCOMPARE(status->text(), example.second);
    QVERIFY(diagnostics->toPlainText().contains("audit callback failure"));
  }
}

void BacktestTabTest::canceledOperationsDoNotCancelDraftActions() {
  for (const auto verification : {false, true}) {
    std::atomic_bool started = false;
    std::atomic_bool canceledDraft = false;
    std::atomic_int listed = 0;
    std::atomic_int published = 0;
    std::atomic_int discarded = 0;
    const auto resultId = std::string(32, 'a');
    const auto awaitCancellation =
        [&started](const bte::core::CancellationToken &token) {
          started = true;
          const auto deadline =
              std::chrono::steady_clock::now() + std::chrono::seconds{2};
          while (!token.isCancellationRequested() &&
                 std::chrono::steady_clock::now() < deadline) {
            QThread::msleep(1);
          }
          return bte::core::makeError(bte::core::ErrorCode::cancelled,
                                      "audit operation canceled");
        };
    bte::frontend::BacktestTab tab{
        [awaitCancellation](bte::bindings::BacktestConfiguration,
                            const bte::core::CancellationToken &token) {
          return bte::core::Result<bte::bindings::BacktestSnapshot>{
              awaitCancellation(token)};
        },
        [&published,
         &canceledDraft](const std::string &id, const std::string &,
                         const bte::core::CancellationToken &token) {
          ++published;
          canceledDraft = token.isCancellationRequested();
          return bte::core::Result<std::string>{id};
        },
        [&listed, &canceledDraft,
         resultId](const bte::core::CancellationToken &token)
            -> bte::core::Result<bte::bindings::ResultCatalogSnapshot> {
          ++listed;
          if (token.isCancellationRequested()) {
            canceledDraft = true;
            return bte::core::makeError(bte::core::ErrorCode::cancelled,
                                        "draft list canceled");
          }
          return draftCatalog({resultId});
        },
        [&discarded, &canceledDraft](
            const std::string &, const bte::core::CancellationToken &token) {
          ++discarded;
          canceledDraft = token.isCancellationRequested();
          return bte::core::Result<void>{};
        }};
    tab.setConsentProvider([](const std::string &) { return true; });
    tab.setPythonStrategyDraft("source", "{}");
    tab.setVerificationRunner(
        [awaitCancellation](
            const bte::bindings::BacktestConfiguration &,
            const bte::core::CancellationToken &token,
            const bte::bindings::PythonVerificationProgressObserver &) {
          return bte::core::Result<bte::results::VerificationEvidence>{
              awaitCancellation(token)};
        });
    auto *run = tab.findChild<QPushButton *>("backtestRunButton");
    auto *verify =
        tab.findChild<QPushButton *>("backtestVerifyReproducibilityButton");
    auto *cancel =
        tab.findChild<QPushButton *>("backtestCancelOperationButton");
    auto *refresh =
        tab.findChild<QPushButton *>("backtestRefreshUnsavedRunsButton");
    auto *save = tab.findChild<QPushButton *>("backtestSaveResultButton");
    auto *discard = tab.findChild<QPushButton *>("backtestDiscardDraftButton");
    auto *status = tab.findChild<QLabel *>("backtestStatusLabel");
    QVERIFY(bte::test::waitUntil(
        [&] { return listed == 1 && refresh->isEnabled(); }));
    QTest::mouseClick(verification ? verify : run, Qt::LeftButton);
    QVERIFY(bte::test::waitUntil([&] { return started.load(); }));
    QTest::mouseClick(cancel, Qt::LeftButton);
    QVERIFY(bte::test::waitUntil([&] {
      return listed >= 2 && refresh->isEnabled() && run->isEnabled();
    }));
    QVERIFY(!canceledDraft.load());
    QVERIFY(status->text().contains("audit operation canceled"));
    QVERIFY(save->isEnabled());
    QTest::mouseClick(save, Qt::LeftButton);
    QVERIFY(bte::test::waitUntil(
        [&] { return published == 1 && discard->isEnabled(); }));
    QVERIFY(!canceledDraft.load());
    QTest::mouseClick(discard, Qt::LeftButton);
    QVERIFY(bte::test::waitUntil(
        [&] { return discarded == 1 && run->isEnabled(); }));
    QVERIFY(!canceledDraft.load());
  }
}

void BacktestTabTest::destructionCancelsDraftListing() {
  std::atomic_bool started = false;
  std::atomic_bool observedCancellation = false;
  auto tab = std::make_unique<bte::frontend::BacktestTab>(
      [](bte::bindings::BacktestConfiguration, bte::core::CancellationToken) {
        return bte::core::Result<bte::bindings::BacktestSnapshot>{
            filledSnapshot()};
      },
      [](const std::string &id, const std::string &,
         bte::core::CancellationToken) {
        return bte::core::Result<std::string>{id};
      },
      [&started,
       &observedCancellation](const bte::core::CancellationToken &token) {
        started = true;
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds{2};
        while (!token.isCancellationRequested() &&
               std::chrono::steady_clock::now() < deadline) {
          QThread::msleep(1);
        }
        observedCancellation = token.isCancellationRequested();
        return bte::core::Result<bte::bindings::ResultCatalogSnapshot>{
            draftCatalog({})};
      },
      [](const std::string &, bte::core::CancellationToken) {
        return bte::core::Result<void>{};
      });
  QVERIFY(bte::test::waitUntil([&] { return started.load(); }));
  tab.reset();
  QVERIFY(observedCancellation.load());
}

void BacktestTabTest::pythonActionsExplainWhenNoDraftIsAvailable() {
  std::atomic_int runCalls = 0;
  std::atomic_int verificationCalls = 0;
  bte::frontend::BacktestTab tab{
      [&runCalls](const bte::bindings::BacktestConfiguration &,
                  const bte::core::CancellationToken &) {
        ++runCalls;
        return bte::core::Result<bte::bindings::BacktestSnapshot>{
            filledSnapshot()};
      }};
  auto *strategy = tab.findChild<QComboBox *>("backtestStrategyCombo");
  auto *run = tab.findChild<QPushButton *>("backtestRunButton");
  auto *verify =
      tab.findChild<QPushButton *>("backtestVerifyReproducibilityButton");
  auto *status = tab.findChild<QLabel *>("backtestStatusLabel");
  QVERIFY(strategy != nullptr);
  QVERIFY(run != nullptr);
  QVERIFY(verify != nullptr);
  QVERIFY(status != nullptr);

  strategy->setCurrentText("Python Script draft");
  QVERIFY(!verify->isHidden());
  QVERIFY(!verify->isEnabled());
  QTest::mouseClick(run, Qt::LeftButton);
  QCOMPARE(status->text(), QString{"Choose a Python Script draft first"});
  QCOMPARE(runCalls.load(), 0);

  tab.setVerificationRunner(
      [&verificationCalls](
          const bte::bindings::BacktestConfiguration &,
          const bte::core::CancellationToken &,
          const bte::bindings::PythonVerificationProgressObserver &) {
        ++verificationCalls;
        return bte::core::Result<bte::results::VerificationEvidence>{
            bte::results::VerificationEvidence{}};
      });
  QVERIFY(verify->isEnabled());
  QTest::mouseClick(verify, Qt::LeftButton);
  QCOMPARE(status->text(), QString{"Choose a Python Script draft first"});
  QCOMPARE(verificationCalls.load(), 0);
}

void BacktestTabTest::
    verificationWithoutRunnerShowsUnavailableStateAndIdleCancelIsIgnored() {
  bte::frontend::BacktestTab tab{
      [](const bte::bindings::BacktestConfiguration &,
         const bte::core::CancellationToken &) {
        return bte::core::Result<bte::bindings::BacktestSnapshot>{
            filledSnapshot()};
      }};
  tab.setPythonStrategyDraft("source", "{}");
  auto *strategy = tab.findChild<QComboBox *>("backtestStrategyCombo");
  auto *verify =
      tab.findChild<QPushButton *>("backtestVerifyReproducibilityButton");
  auto *cancel = tab.findChild<QPushButton *>("backtestCancelOperationButton");
  auto *status = tab.findChild<QLabel *>("backtestStatusLabel");
  QVERIFY(strategy != nullptr);
  QVERIFY(verify != nullptr);
  QVERIFY(cancel != nullptr);
  QVERIFY(status != nullptr);

  strategy->setCurrentIndex(2);
  verify->setEnabled(true);
  QTest::mouseClick(verify, Qt::LeftButton);
  QCOMPARE(status->text(),
           QString{"Managed reproducibility verification is unavailable"});

  cancel->setEnabled(true);
  QTest::mouseClick(cancel, Qt::LeftButton);
  QCOMPARE(status->text(),
           QString{"Managed reproducibility verification is unavailable"});
}

void BacktestTabTest::backtestAndVerificationActionsRejectOverlap() {
  std::atomic_bool allowBacktestToFinish = false;
  std::atomic_int backtestCalls = 0;
  std::atomic_int verificationCalls = 0;
  bte::frontend::BacktestTab tab{
      [&allowBacktestToFinish,
       &backtestCalls](const bte::bindings::BacktestConfiguration &,
                       const bte::core::CancellationToken &) {
        ++backtestCalls;
        while (!allowBacktestToFinish.load()) {
          QThread::msleep(1);
        }
        return bte::core::Result<bte::bindings::BacktestSnapshot>{
            filledSnapshot()};
      }};
  tab.setConsentProvider([](const std::string &) { return true; });
  tab.setPythonStrategyDraft("source", "{}");
  tab.setVerificationRunner(
      [&verificationCalls](
          const bte::bindings::BacktestConfiguration &,
          const bte::core::CancellationToken &,
          const bte::bindings::PythonVerificationProgressObserver &) {
        ++verificationCalls;
        return bte::core::Result<bte::results::VerificationEvidence>{
            bte::results::VerificationEvidence{}};
      });
  auto *strategy = tab.findChild<QComboBox *>("backtestStrategyCombo");
  auto *run = tab.findChild<QPushButton *>("backtestRunButton");
  auto *verify =
      tab.findChild<QPushButton *>("backtestVerifyReproducibilityButton");
  auto *status = tab.findChild<QLabel *>("backtestStatusLabel");
  QVERIFY(strategy != nullptr);
  QVERIFY(run != nullptr);
  QVERIFY(verify != nullptr);
  QVERIFY(status != nullptr);
  strategy->setCurrentIndex(2);

  const auto slot = std::make_shared<bte::frontend::ExecutionSlot>();
  tab.setExecutionSlot(slot);
  const QObject tradingOwner;
  QVERIFY(slot->tryAcquire(&tradingOwner));
  QVERIFY(verify->isEnabled());
  verify->click();
  QVERIFY(status->text().startsWith("Cannot verify"));
  QVERIFY(status->text().contains("execution slot"));
  QCOMPARE(verificationCalls.load(), 0);
  run->click();
  QVERIFY(status->text().startsWith("Cannot run"));
  QVERIFY(status->text().contains("execution slot"));
  QVERIFY(run->isEnabled());
  QCOMPARE(backtestCalls.load(), 0);
  slot->release(&tradingOwner);

  QTest::mouseClick(run, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil(
      [&backtestCalls] { return backtestCalls.load() == 1; }));
  verify->setEnabled(true);
  QTest::mouseClick(verify, Qt::LeftButton);
  run->setEnabled(true);
  QTest::mouseClick(run, Qt::LeftButton);
  QCOMPARE(verificationCalls.load(), 0);
  QCOMPARE(backtestCalls.load(), 1);

  allowBacktestToFinish.store(true);
  QVERIFY(
      bte::test::waitUntil([&] { return slot->tryAcquire(&tradingOwner); }));
  QVERIFY(run->isEnabled());
  slot->release(&tradingOwner);
}

void BacktestTabTest::pythonBacktestRequiresConsentBeforeStarting() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  std::atomic_int calls = 0;
  auto promptCount = std::make_shared<int>(0);
  auto informativeText = std::make_shared<QString>();
  bte::frontend::BacktestTab tab{
      [&calls](const bte::bindings::BacktestConfiguration &,
               const bte::core::CancellationToken &) {
        ++calls;
        return bte::core::Result<bte::bindings::BacktestSnapshot>{
            filledSnapshot()};
      }};
  const auto source = QString{"source-%1"}.arg(directory.path());
  tab.setPythonStrategyDraft(source, "{}");
  auto *run = tab.findChild<QPushButton *>("backtestRunButton");
  auto *status = tab.findChild<QLabel *>("backtestStatusLabel");
  QVERIFY(run != nullptr);
  QVERIFY(status != nullptr);

  const auto scheduleConsentChoice = [promptCount, informativeText](
                                         const QString &buttonText) {
    auto timer = std::make_unique<QTimer>();
    timer->setInterval(10);
    const QPointer<QTimer> timerGuard{timer.get()};
    QObject::connect(timer.get(), &QTimer::timeout, qApp,
                     [buttonText, promptCount, informativeText, timerGuard] {
                       if (timerGuard.isNull()) {
                         return;
                       }
                       auto *dialog = qobject_cast<QMessageBox *>(
                           QApplication::activeModalWidget());
                       if (dialog == nullptr) {
                         return;
                       }
                       for (auto *button : dialog->buttons()) {
                         if (button->text() == buttonText) {
                           ++*promptCount;
                           *informativeText = dialog->informativeText();
                           timerGuard->stop();
                           button->click();
                           return;
                         }
                       }
                     });
    QTimer::singleShot(5000, timer.get(), [timerGuard] {
      if (timerGuard.isNull() || !timerGuard->isActive()) {
        return;
      }
      timerGuard->stop();
      if (auto *const dialog = QApplication::activeModalWidget();
          dialog != nullptr) {
        dialog->close();
      }
    });
    timer->start();
    return timer;
  };

  auto consentTimer = scheduleConsentChoice("Cancel");
  QTest::mouseClick(run, Qt::LeftButton);
  consentTimer.reset();
  QVERIFY(bte::test::waitUntil(
      [status] { return status->text().contains("Consent was not granted"); },
      std::chrono::milliseconds{5000}));
  QCOMPARE(calls.load(), 0);
  QCOMPARE(*promptCount, 1);
  QVERIFY(informativeText->contains("API version: 1"));
  QVERIFY(informativeText->contains("Source SHA-256:"));

  consentTimer = scheduleConsentChoice("Allow this source");
  QTest::mouseClick(run, Qt::LeftButton);
  consentTimer.reset();
  const auto backtestCompleted = bte::test::waitUntil(
      [&calls, run] { return calls.load() == 1 && run->isEnabled(); });
  QVERIFY2(backtestCompleted,
           qPrintable(QString{"Backtest did not complete: calls=%1, "
                              "status='%2', consent prompts=%3"}
                          .arg(calls.load())
                          .arg(status->text())
                          .arg(*promptCount)));
  QCOMPARE(*promptCount, 2);

  consentTimer = scheduleConsentChoice("Cancel");
  QTest::mouseClick(run, Qt::LeftButton);
  consentTimer.reset();
  QVERIFY(bte::test::waitUntil(
      [&calls, run] { return calls.load() == 2 && run->isEnabled(); }));
  QCOMPARE(*promptCount, 2);

  tab.setPythonStrategyDraft(source + "-changed", "{}");
  consentTimer = scheduleConsentChoice("Cancel");
  QTest::mouseClick(run, Qt::LeftButton);
  consentTimer.reset();
  QVERIFY(bte::test::waitUntil(
      [status] { return status->text().contains("Consent was not granted"); },
      std::chrono::milliseconds{5000}));
  QCOMPARE(calls.load(), 2);
  QCOMPARE(*promptCount, 3);
}

void BacktestTabTest::strategyTabHandoffIsCapturedByTheBacktestRun() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  std::mutex captureMutex;
  std::optional<bte::bindings::BacktestConfiguration> captured;
  std::atomic_int calls = 0;
  bte::frontend::BacktestTab backtest{
      [&captureMutex, &captured,
       &calls](bte::bindings::BacktestConfiguration configuration,
               bte::core::CancellationToken) {
        {
          const std::scoped_lock lock{captureMutex};
          captured = std::move(configuration);
        }
        ++calls;
        return bte::core::Result<bte::bindings::BacktestSnapshot>{
            filledSnapshot()};
      }};
  backtest.setConsentProvider([](const std::string &) { return true; });

  bte::frontend::StrategyTab strategy{
      std::filesystem::path{directory.path().toStdString()} / "drafts",
      {},
      [](const std::string &) { return true; }};
  auto *editor =
      strategy.findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
  auto *use =
      strategy.findChild<QPushButton *>("pythonStrategyUseInBacktestButton");
  auto *run = backtest.findChild<QPushButton *>("backtestRunButton");
  auto *selectedStrategy =
      backtest.findChild<QComboBox *>("backtestStrategyCombo");
  QVERIFY(editor != nullptr);
  QVERIFY(use != nullptr);
  QVERIFY(run != nullptr);
  QVERIFY(selectedStrategy != nullptr);

  const auto source =
      QString{"def create_strategy(params):\n    return None\n"};
  editor->setPlainText(source);
  connect(&strategy, &bte::frontend::StrategyTab::useInBacktest, &backtest,
          [&backtest](const QString &sourceUtf8,
                      const QString &canonicalParametersJson) {
            backtest.setPythonStrategyDraft(sourceUtf8,
                                            canonicalParametersJson);
          });

  QTest::mouseClick(use, Qt::LeftButton);
  QCOMPARE(selectedStrategy->currentIndex(), 2);
  QVERIFY(run->isEnabled());
  QTest::mouseClick(run, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil(
      [&calls, run] { return calls.load() == 1 && run->isEnabled(); }));

  const std::scoped_lock lock{captureMutex};
  QVERIFY(captured.has_value());
  QVERIFY(captured->pythonStrategy.has_value());
  QCOMPARE(QString::fromStdString(captured->pythonStrategy->sourceUtf8),
           source);
  QCOMPARE(
      QString::fromStdString(captured->pythonStrategy->canonicalParametersJson),
      QString{"{\"fast_period\":5,\"quantity\":1,\"slow_period\":20}"});
  QVERIFY(captured->pythonStrategy->sourceConsentGranted);
}

void BacktestTabTest::
    reproducibilityVerificationReportsProgressAndCompletion() {
  std::atomic_int calls = 0;
  std::atomic_int progress = 0;
  bte::frontend::BacktestTab tab{[](bte::bindings::BacktestConfiguration,
                                    bte::core::CancellationToken) {
    return bte::core::Result<bte::bindings::BacktestSnapshot>{filledSnapshot()};
  }};
  tab.setConsentProvider([](const std::string &) { return true; });
  tab.setPythonStrategyDraft("source", "{}");
  tab.setVerificationRunner(
      [&calls, &progress](
          const bte::bindings::BacktestConfiguration &configuration,
          const bte::core::CancellationToken &,
          const bte::bindings::PythonVerificationProgressObserver &observe) {
        ++calls;
        if (!configuration.pythonStrategy.has_value()) {
          return bte::core::Result<bte::results::VerificationEvidence>{
              bte::core::makeError(bte::core::ErrorCode::invalidArgument,
                                   "python strategy missing")};
        }
        bte::results::VerificationEvidence evidence;
        evidence.verificationId = "verification-id";
        evidence.status = bte::results::VerificationStatus::running;
        evidence.progressOrdinal = 1;
        observe(evidence);
        ++progress;
        evidence.status = bte::results::VerificationStatus::verified;
        evidence.progressOrdinal = 3;
        observe(evidence);
        ++progress;
        return bte::core::Result<bte::results::VerificationEvidence>{evidence};
      });
  auto *verify =
      tab.findChild<QPushButton *>("backtestVerifyReproducibilityButton");
  auto *run = tab.findChild<QPushButton *>("backtestRunButton");
  auto *status = tab.findChild<QLabel *>("backtestStatusLabel");
  QVERIFY(verify != nullptr);
  QVERIFY(run != nullptr);
  QVERIFY(status != nullptr);
  QVERIFY(!verify->isHidden());
  QVERIFY(verify->isEnabled());
  const auto slot = std::make_shared<bte::frontend::ExecutionSlot>();
  tab.setExecutionSlot(slot);
  QTest::mouseClick(verify, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil([&calls, &progress, status, run] {
    return calls.load() == 1 && progress.load() == 2 && run->isEnabled() &&
           status->text().contains("verified across 3 fresh runs");
  }));
  const QObject tradingOwner;
  QVERIFY(slot->tryAcquire(&tradingOwner));
  slot->release(&tradingOwner);
}

void BacktestTabTest::reproducibilityVerificationCanBeCanceled() {
  std::atomic_bool started = false;
  std::atomic_bool observedCancellation = false;
  std::atomic_int verificationCalls = 0;
  bte::frontend::BacktestTab tab{[](bte::bindings::BacktestConfiguration,
                                    bte::core::CancellationToken) {
    return bte::core::Result<bte::bindings::BacktestSnapshot>{filledSnapshot()};
  }};
  tab.setConsentProvider([](const std::string &) { return true; });
  tab.setPythonStrategyDraft("source", "{}");
  tab.setVerificationRunner(
      [&started, &observedCancellation, &verificationCalls](
          const bte::bindings::BacktestConfiguration &,
          const bte::core::CancellationToken &cancellation,
          const bte::bindings::PythonVerificationProgressObserver &) {
        ++verificationCalls;
        started.store(true);
        while (!cancellation.isCancellationRequested()) {
          QThread::msleep(1);
        }
        observedCancellation.store(true);
        bte::results::VerificationEvidence evidence;
        evidence.status = bte::results::VerificationStatus::canceled;
        return bte::core::Result<bte::results::VerificationEvidence>{evidence};
      });
  auto *verify =
      tab.findChild<QPushButton *>("backtestVerifyReproducibilityButton");
  auto *cancel = tab.findChild<QPushButton *>("backtestCancelOperationButton");
  auto *status = tab.findChild<QLabel *>("backtestStatusLabel");
  auto *run = tab.findChild<QPushButton *>("backtestRunButton");
  auto *strategy = tab.findChild<QComboBox *>("backtestStrategyCombo");
  QVERIFY(verify != nullptr);
  QVERIFY(cancel != nullptr);
  QVERIFY(status != nullptr);
  QVERIFY(run != nullptr);
  QVERIFY(strategy != nullptr);
  QTest::mouseClick(verify, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil([&started] { return started.load(); }));
  QCOMPARE(run->property("actionEmphasis").toString(), QString{"secondary"});
  QCOMPARE(cancel->property("actionEmphasis").toString(), QString{"primary"});
  strategy->setCurrentIndex(0);
  strategy->setCurrentIndex(2);
  QVERIFY(!verify->isEnabled());
  QTest::mouseClick(verify, Qt::LeftButton);
  QTest::qWait(50);
  QCOMPARE(verificationCalls.load(), 1);
  QTest::mouseClick(cancel, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil([&observedCancellation, status, run] {
    return observedCancellation.load() && run->isEnabled() &&
           status->text().contains("verification canceled");
  }));
  QCOMPARE(run->property("actionEmphasis").toString(), QString{"primary"});
  QCOMPARE(cancel->property("actionEmphasis").toString(), QString{"secondary"});
}

void BacktestTabTest::
    reproducibilityVerificationShowsStatusesAndAttemptDetails() {
  const auto statuses = std::array{
      std::pair{bte::results::VerificationStatus::running,
                QString{"attempt 3 of 3"}},
      std::pair{bte::results::VerificationStatus::verified,
                QString{"verified across 3 fresh runs"}},
      std::pair{bte::results::VerificationStatus::mismatch,
                QString{"mismatch after 1 attempts"}},
      std::pair{bte::results::VerificationStatus::failed,
                QString{"failed after 0 attempts"}},
      std::pair{bte::results::VerificationStatus::canceled,
                QString{"canceled after 0 attempts"}},
      std::pair{bte::results::VerificationStatus::interrupted,
                QString{"was interrupted"}},
  };
  std::atomic_int calls = 0;
  bte::frontend::BacktestTab tab{
      [](const bte::bindings::BacktestConfiguration &,
         const bte::core::CancellationToken &) {
        return bte::core::Result<bte::bindings::BacktestSnapshot>{
            filledSnapshot()};
      }};
  tab.setConsentProvider([](const std::string &) { return true; });
  tab.setPythonStrategyDraft("source", "{}");
  tab.setVerificationRunner(
      [&calls,
       &statuses](const bte::bindings::BacktestConfiguration &,
                  const bte::core::CancellationToken &,
                  const bte::bindings::PythonVerificationProgressObserver &) {
        const auto index = static_cast<std::size_t>(calls.fetch_add(1));
        bte::results::VerificationEvidence evidence;
        evidence.verificationId = "verification-id";
        evidence.status = statuses.at(index).first;
        evidence.progressOrdinal = index == 0 ? 3U : 0U;
        if (index == 0) {
          evidence.attempts = {
              {.ordinal = 1,
               .resultId = std::string{"completed-result"},
               .terminalStatus = bte::results::RunStatus::completed,
               .canonicalResultHash = std::nullopt,
               .error = std::nullopt},
              {.ordinal = 2,
               .resultId = std::nullopt,
               .terminalStatus = bte::results::RunStatus::failed,
               .canonicalResultHash = std::nullopt,
               .error =
                   bte::results::VerificationError{
                       .code = "StrategyRuntimeError",
                       .message = "worker exited unexpectedly"}},
              {.ordinal = 3,
               .resultId = std::string{"interrupted-result"},
               .terminalStatus = bte::results::RunStatus::interrupted,
               .canonicalResultHash = std::nullopt,
               .error = std::nullopt},
          };
        } else if (index == 1) {
          evidence.attempts = {
              {.ordinal = 1,
               .resultId = std::string{"canceled-result"},
               .terminalStatus = bte::results::RunStatus::canceled,
               .canonicalResultHash = std::nullopt,
               .error = std::nullopt},
              {.ordinal = 2,
               .resultId = std::nullopt,
               .terminalStatus = bte::results::RunStatus::incomplete,
               .canonicalResultHash = std::nullopt,
               .error =
                   bte::results::VerificationError{.code = "Incomplete",
                                                   .message =
                                                       "run did not complete"}},
              {.ordinal = 3,
               .resultId = std::string{"running-result"},
               .terminalStatus = bte::results::RunStatus::running,
               .canonicalResultHash = std::nullopt,
               .error = std::nullopt},
          };
        } else if (index == 2) {
          evidence.attempts = {
              {.ordinal = 1,
               .resultId = std::nullopt,
               .terminalStatus = std::nullopt,
               .canonicalResultHash = std::nullopt,
               .error = std::nullopt},
          };
        }
        return bte::core::Result<bte::results::VerificationEvidence>{
            std::move(evidence)};
      });
  auto *verify =
      tab.findChild<QPushButton *>("backtestVerifyReproducibilityButton");
  auto *run = tab.findChild<QPushButton *>("backtestRunButton");
  auto *status = tab.findChild<QLabel *>("backtestStatusLabel");
  auto *diagnostics =
      tab.findChild<QPlainTextEdit *>("backtestStrategyDiagnostics");
  QVERIFY(verify != nullptr);
  QVERIFY(run != nullptr);
  QVERIFY(status != nullptr);
  QVERIFY(diagnostics != nullptr);

  for (auto index = std::size_t{}; index < statuses.size(); ++index) {
    QTest::mouseClick(verify, Qt::LeftButton);
    QVERIFY(bte::test::waitUntil([&calls, &statuses, index, run, status] {
      return calls.load() == static_cast<int>(index + 1) && run->isEnabled() &&
             status->text().contains(statuses.at(index).second);
    }));
    if (index == 0) {
      const auto text = diagnostics->toPlainText();
      QVERIFY(text.contains("verification-id"));
      QVERIFY(text.contains("completed-result (completed)"));
      QVERIFY(
          text.contains("StrategyRuntimeError: worker exited unexpectedly"));
      QVERIFY(text.contains("interrupted-result (interrupted)"));
    } else if (index == 1) {
      const auto text = diagnostics->toPlainText();
      QVERIFY(text.contains("canceled-result (canceled)"));
      QVERIFY(text.contains("Incomplete: run did not complete (incomplete)"));
      QVERIFY(text.contains("running-result (running)"));
    } else if (index == 2) {
      QVERIFY(diagnostics->toPlainText().contains("Attempt 1: "));
    }
  }
}

void BacktestTabTest::verificationWorkerFailuresArePresented() {
  std::atomic_int invocation = 0;
  bte::frontend::BacktestTab tab{
      [](const bte::bindings::BacktestConfiguration &,
         const bte::core::CancellationToken &) {
        return bte::core::Result<bte::bindings::BacktestSnapshot>{
            filledSnapshot()};
      }};
  tab.setConsentProvider([](const std::string &) { return true; });
  tab.setPythonStrategyDraft("source", "{}");
  tab.setVerificationRunner(
      [&invocation](const bte::bindings::BacktestConfiguration &,
                    const bte::core::CancellationToken &,
                    const bte::bindings::PythonVerificationProgressObserver &)
          -> bte::core::Result<bte::results::VerificationEvidence> {
        switch (invocation.fetch_add(1)) {
        case 0:
          return bte::core::Result<bte::results::VerificationEvidence>{
              bte::core::makeError(bte::core::ErrorCode::internal,
                                   "stored evidence unavailable")};
        case 1:
          throw std::runtime_error{"verification exception"};
        default:
          throw 42;
        }
      });
  auto *verify =
      tab.findChild<QPushButton *>("backtestVerifyReproducibilityButton");
  auto *run = tab.findChild<QPushButton *>("backtestRunButton");
  auto *status = tab.findChild<QLabel *>("backtestStatusLabel");
  QVERIFY(verify != nullptr);
  QVERIFY(run != nullptr);
  QVERIFY(status != nullptr);

  QTest::mouseClick(verify, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil([&invocation, run, status] {
    return invocation.load() == 1 && run->isEnabled() &&
           status->text().contains("stored evidence unavailable");
  }));
  QTest::mouseClick(verify, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil([&invocation, run, status] {
    return invocation.load() == 2 && run->isEnabled() &&
           status->text().contains("verification worker failed: "
                                   "verification exception");
  }));
  QTest::mouseClick(verify, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil([&invocation, run, status] {
    return invocation.load() == 3 && run->isEnabled() &&
           status->text().contains("Verification could not complete") &&
           status->text().contains("verification worker failed");
  }));
}

void BacktestTabTest::unknownVerificationAndRunStatusesUseFallbackLabels() {
  bte::frontend::BacktestTab tab{
      [](const bte::bindings::BacktestConfiguration &,
         const bte::core::CancellationToken &) {
        return bte::core::Result<bte::bindings::BacktestSnapshot>{
            filledSnapshot()};
      }};
  tab.setConsentProvider([](const std::string &) { return true; });
  tab.setPythonStrategyDraft("source", "{\"quantity\":1}");
  tab.setVerificationRunner(
      [](const bte::bindings::BacktestConfiguration &,
         const bte::core::CancellationToken &,
         const bte::bindings::PythonVerificationProgressObserver &) {
        auto evidence = bte::results::VerificationEvidence{};
        evidence.verificationId = "unknown-status";
        evidence.status = static_cast<bte::results::VerificationStatus>(255);
        evidence.attempts = {
            {.ordinal = 1,
             .resultId = std::string{"result-with-unknown-status"},
             .terminalStatus = static_cast<bte::results::RunStatus>(255),
             .canonicalResultHash = std::nullopt,
             .error = std::nullopt},
        };
        return bte::core::Result<bte::results::VerificationEvidence>{
            std::move(evidence)};
      });
  auto *verify =
      tab.findChild<QPushButton *>("backtestVerifyReproducibilityButton");
  auto *run = tab.findChild<QPushButton *>("backtestRunButton");
  auto *status = tab.findChild<QLabel *>("backtestStatusLabel");
  auto *diagnostics =
      tab.findChild<QPlainTextEdit *>("backtestStrategyDiagnostics");
  QVERIFY(verify != nullptr);
  QVERIFY(run != nullptr);
  QVERIFY(status != nullptr);
  QVERIFY(diagnostics != nullptr);

  QTest::mouseClick(verify, Qt::LeftButton);

  QVERIFY(bte::test::waitUntil([run, status] {
    return run->isEnabled() && status->text().contains("status is unavailable");
  }));
  QVERIFY(diagnostics->toPlainText().contains(
      "result-with-unknown-status (unknown)"));
}

void BacktestTabTest::backtestDiagnosticsIncludeTerminalEvidence() {
  auto snapshot = filledSnapshot();
  snapshot.resultId = "diagnostic-result-id";
  snapshot.strategyDiagnostics = {
      "strategy warning", "order note",
      R"({"fields":{"base64":"aGVsbG8K","bytesSeen":"6","omittedBytes":"0"},"hook":"worker","level":"warning","message":"stdout"})",
      R"({"fields":{"base64":"ZXJyb3I=","bytesSeen":"8","omittedBytes":"3"},"hook":"worker","level":"warning","message":"stderr"})",
      R"({"fields":{"base64":"!","omittedBytes":"0"},"hook":"worker","message":"stdout"})"};
  snapshot.terminalReason = "Strategy stopped with a diagnostic.";
  snapshot.reproducibilityVerified = true;
  std::atomic_int calls = 0;
  bte::frontend::BacktestTab tab{
      [&calls, &snapshot](const bte::bindings::BacktestConfiguration &,
                          const bte::core::CancellationToken &) {
        ++calls;
        return bte::core::Result<bte::bindings::BacktestSnapshot>{snapshot};
      }};
  auto *run = tab.findChild<QPushButton *>("backtestRunButton");
  auto *diagnostics =
      tab.findChild<QPlainTextEdit *>("backtestStrategyDiagnostics");
  auto *diagnosticsBox = tab.findChild<QGroupBox *>("backtestDiagnosticsBox");
  auto *drafts = tab.findChild<QComboBox *>("backtestUnsavedRunsCombo");
  auto *refresh =
      tab.findChild<QPushButton *>("backtestRefreshUnsavedRunsButton");
  QVERIFY(run != nullptr);
  QVERIFY(diagnostics != nullptr);
  QVERIFY(diagnosticsBox != nullptr);
  QVERIFY(drafts != nullptr);
  QVERIFY(refresh != nullptr);
  QVERIFY(bte::test::waitUntil([refresh] { return refresh->isEnabled(); }));

  QTest::mouseClick(run, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil(
      [&calls, run] { return calls.load() == 1 && run->isEnabled(); }));
  QCOMPARE(diagnostics->toPlainText(),
           QString{"strategy warning\norder note\nstdout:\nhello\n\n"
                   "stderr:\nerror\n[3 output bytes omitted]\n"
                   "{\"fields\":{\"base64\":\"!\",\"omittedBytes\":\"0\"},"
                   "\"hook\":\"worker\",\"message\":\"stdout\"}\n"
                   "Strategy stopped with a diagnostic.\n"
                   "Reproducibility: verified"});
  QVERIFY(!diagnosticsBox->isHidden());
  QVERIFY(diagnosticsBox->isCheckable());
  QVERIFY(!diagnosticsBox->isChecked());
  QVERIFY(diagnostics->isHidden());
  diagnosticsBox->setFocus();
  QTest::keyClick(diagnosticsBox, Qt::Key_Space);
  QVERIFY(diagnosticsBox->isChecked());
  QVERIFY(!diagnostics->isHidden());
  QTest::keyClick(diagnosticsBox, Qt::Key_Space);
  QVERIFY(!diagnosticsBox->isChecked());
  QVERIFY(diagnostics->isHidden());
  QCOMPARE(drafts->count(), 1);
  QCOMPARE(drafts->currentData().toString(), QString{"diagnostic-result-id"});

  QTest::mouseClick(run, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil(
      [&calls, run] { return calls.load() == 2 && run->isEnabled(); }));
  QCOMPARE(drafts->count(), 1);
  snapshot.reproducibilityVerified = false;
  snapshot.reproducibilityDiagnostic = "verification store could not be read";
  QTest::mouseClick(run, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil(
      [&calls, run] { return calls.load() == 3 && run->isEnabled(); }));
  QVERIFY(diagnostics->toPlainText().contains(
      "Reproducibility status unavailable: verification store could not be "
      "read"));
  QCOMPARE(drafts->count(), 1);
}

void BacktestTabTest::strategyPageRunUsesBacktestSelectionAndReturnsOutput() {
  std::atomic_int calls = 0;
  QString selectedSymbol;
  auto snapshot = filledSnapshot();
  snapshot.strategyDiagnostics = {
      R"({"fields":{"base64":"aGVsbG8K","bytesSeen":"8","omittedBytes":"2"},"hook":"worker","level":"warning","message":"stdout"})"};
  bte::frontend::BacktestTab tab{
      [&calls, &snapshot,
       &selectedSymbol](const bte::bindings::BacktestConfiguration &config,
                        const bte::core::CancellationToken &) {
        if (config.pythonStrategy.has_value() &&
            config.pythonStrategy->sourceUtf8 == "source" &&
            config.symbol == selectedSymbol) {
          ++calls;
        }
        return bte::core::Result<bte::bindings::BacktestSnapshot>{snapshot};
      }};
  tab.setConsentProvider([](const std::string &) { return true; });
  auto *symbols = tab.findChild<QComboBox *>("backtestSymbolCombo");
  QVERIFY(symbols != nullptr);
  selectedSymbol = symbols->currentText();
  QVERIFY(!selectedSymbol.isEmpty());
  QSignalSpy updates{&tab, &bte::frontend::BacktestTab::pythonRunUpdated};
  tab.runPythonStrategy("source", "{}");
  QVERIFY(bte::test::waitUntil(
      [&updates, &calls] { return calls.load() == 1 && updates.size() >= 2; }));
  QVERIFY(updates.last().at(2).toString().contains("stdout:\nhello"));
  QVERIFY(updates.last().at(2).toString().contains("[2 output bytes omitted]"));
}

void BacktestTabTest::strategyPageRunCanBeCanceled() {
  std::atomic_bool started = false;
  std::atomic_bool canceled = false;
  bte::frontend::BacktestTab tab{
      [&started, &canceled](const bte::bindings::BacktestConfiguration &,
                            const bte::core::CancellationToken &token) {
        started = true;
        while (!token.isCancellationRequested()) {
          QThread::msleep(1);
        }
        canceled = true;
        return bte::core::Result<bte::bindings::BacktestSnapshot>{
            bte::core::makeError(bte::core::ErrorCode::cancelled, "canceled")};
      }};
  tab.setConsentProvider([](const std::string &) { return true; });
  QSignalSpy updates{&tab, &bte::frontend::BacktestTab::pythonRunUpdated};
  tab.runPythonStrategy("source", "{}");
  QVERIFY(bte::test::waitUntil([&started] { return started.load(); }));
  tab.runPythonStrategy("source", "{}");
  const auto overlapStatus = updates.last().at(0).toString();
  tab.cancelPythonRun();
  QVERIFY(bte::test::waitUntil([&canceled, &updates] {
    return canceled.load() && updates.size() >= 2 &&
           !updates.last().at(1).toBool();
  }));
  QCOMPARE(overlapStatus, QString{"Another Backtest is already running"});
  const auto completedUpdates = updates.size();
  tab.cancelPythonRun();
  QCOMPARE(updates.size(), completedUpdates);
}

void BacktestTabTest::typedSymbolMustMatchSnapshotBeforeRunning() {
  std::atomic_int calls = 0;
  bte::frontend::BacktestTab tab{
      [&calls](const bte::bindings::BacktestConfiguration &configuration,
               const bte::core::CancellationToken &) {
        if (configuration.symbol == "MSFT") {
          ++calls;
        } else {
          calls += 100;
        }
        return bte::core::Result<bte::bindings::BacktestSnapshot>{
            filledSnapshot()};
      }};
  auto *symbol = tab.findChild<QComboBox *>("backtestSymbolCombo");
  auto *run = tab.findChild<QPushButton *>("backtestRunButton");
  auto *verify =
      tab.findChild<QPushButton *>("backtestVerifyReproducibilityButton");
  auto *status = tab.findChild<QLabel *>("backtestStatusLabel");
  QVERIFY(symbol && run && verify && status);
  symbol->setEditText("NOT_IN_SNAPSHOT");
  run->click();
  QCOMPARE(calls.load(), 0);
  QCOMPARE(status->text(),
           QString{"Select a symbol available in the data snapshot."});
  verify->setEnabled(true);
  verify->click();
  QCOMPARE(status->text(),
           QString{"Select a symbol available in the data snapshot."});
  symbol->setEditText(" msft ");
  verify->click();
  QCOMPARE(status->text(), QString{"Choose a Python Script draft first"});
  run->click();
  QVERIFY(bte::test::waitUntil(
      [&calls, run] { return calls.load() == 1 && run->isEnabled(); }));
  QCOMPARE(symbol->currentText(), QString{"MSFT"});

  QSignalSpy updates{&tab, &bte::frontend::BacktestTab::pythonRunUpdated};
  run->setEnabled(false);
  tab.runPythonStrategy("source", "{}");
  QCOMPARE(updates.last().at(0).toString(),
           QString{"Cannot run — another Backtest operation is active"});

  run->setEnabled(true);
  tab.setConsentProvider([](const std::string &) { return false; });
  tab.runPythonStrategy("source", "{}");
  QCOMPARE(updates.last().at(1).toBool(), false);
  QCOMPARE(calls.load(), 1);
}

void BacktestTabTest::defaultRunnerExecutesTrackedBars() {
  bte::frontend::BacktestTab tab;
  auto *run = tab.findChild<QPushButton *>("backtestRunButton");
  auto *status = tab.findChild<QLabel *>("backtestStatusLabel");
  auto *bars = tab.findChild<QLabel *>("backtestBarsLabel");
  QVERIFY(run != nullptr);
  QVERIFY(status != nullptr);
  QVERIFY(bars != nullptr);

  QTest::mouseClick(run, Qt::LeftButton);

  QVERIFY(bte::test::waitUntil(
      [&status] { return status->text().contains("Completed"); }));
  QVERIFY(!bars->text().contains("--"));
  QVERIFY(run->isEnabled());
}

void BacktestTabTest::applicationConfiguredRunnerUsesEnvironmentStorage() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const ScopedEnvironmentRestore resultStoreRestore{"BTE_RESULT_STORE"};
  const ScopedEnvironmentRestore dataStoreRestore{"BTE_DATA_STORE"};
  const ScopedEnvironmentRestore snapshotRestore{"BTE_DATA_SNAPSHOT_ID"};
  const auto configuredRoot =
      std::filesystem::path{directory.path().toStdString()};
  QVERIFY(qputenv("BTE_RESULT_STORE",
                  (configuredRoot / "Results").string().c_str()));
  QVERIFY(
      qputenv("BTE_DATA_STORE", (configuredRoot / "Data").string().c_str()));
  QVERIFY(qputenv("BTE_DATA_SNAPSHOT_ID", std::string(64, 'd').c_str()));
  auto tab = bte::frontend::BacktestTab::createApplicationConfigured();
  auto *run = tab->findChild<QPushButton *>("backtestRunButton");
  auto *status = tab->findChild<QLabel *>("backtestSourceStatusLabel");
  QVERIFY(run && status);
  QVERIFY(bte::test::waitUntil([status] {
    return status->text().contains("unavailable", Qt::CaseInsensitive);
  }));
  QVERIFY(!run->isEnabled());
  QVERIFY(!std::filesystem::exists(configuredRoot / "Results" / "Results"));
}

void BacktestTabTest::applicationConfiguredRunnerRequiresSnapshotBeforeRun() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const ScopedEnvironmentRestore resultStoreRestore{"BTE_RESULT_STORE"};
  const ScopedEnvironmentRestore dataStoreRestore{"BTE_DATA_STORE"};
  const ScopedEnvironmentRestore snapshotRestore{"BTE_DATA_SNAPSHOT_ID"};
  const auto root = std::filesystem::path{directory.path().toStdString()};
  QVERIFY(qputenv("BTE_RESULT_STORE", (root / "Results").string().c_str()));
  QVERIFY(qputenv("BTE_DATA_STORE", (root / "Data").string().c_str()));
  QVERIFY(qunsetenv("BTE_DATA_SNAPSHOT_ID"));
  auto tab = bte::frontend::BacktestTab::createApplicationConfigured();
  auto *run = tab->findChild<QPushButton *>("backtestRunButton");
  auto *status = tab->findChild<QLabel *>("backtestSourceStatusLabel");
  auto *runStatus = tab->findChild<QLabel *>("backtestStatusLabel");
  QVERIFY(run && status && runStatus);
  QVERIFY(status->text().contains("Launch.sh"));
  QVERIFY(status->text().contains("No data snapshot is configured"));
  QVERIFY(!run->isEnabled());

  run->setEnabled(true);
  run->click();
  QCOMPARE(runStatus->text(),
           QString{"Cannot run — verify or configure a data snapshot first"});
}

void BacktestTabTest::
    applicationConfiguredRunnerListsVerifiedSnapshotSymbols() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const ScopedEnvironmentRestore resultStoreRestore{"BTE_RESULT_STORE"};
  const ScopedEnvironmentRestore dataStoreRestore{"BTE_DATA_STORE"};
  const ScopedEnvironmentRestore snapshotRestore{"BTE_DATA_SNAPSHOT_ID"};
  const auto root = std::filesystem::path{directory.path().toStdString()};
  const auto built = buildApplicationSnapshot(root, "ONLY");
  QVERIFY2(built.ok(), built.error().message.c_str());
  QVERIFY(qputenv("BTE_RESULT_STORE", (root / "Results").string().c_str()));
  QVERIFY(qputenv("BTE_DATA_STORE", (root / "Data").string().c_str()));
  QVERIFY(qputenv("BTE_DATA_SNAPSHOT_ID", built.value().snapshotId.c_str()));

  auto tab = bte::frontend::BacktestTab::createApplicationConfigured();
  auto *run = tab->findChild<QPushButton *>("backtestRunButton");
  auto *symbol = tab->findChild<QComboBox *>("backtestSymbolCombo");
  auto *status = tab->findChild<QLabel *>("backtestSourceStatusLabel");
  QVERIFY(run && symbol && status);
  QVERIFY(bte::test::waitUntil([run] { return run->isEnabled(); }));
  QVERIFY(status->text().contains("Verified"));
  QCOMPARE(symbol->count(), 1);
  QCOMPARE(symbol->currentText(), QString{"ONLY"});
}

void BacktestTabTest::applicationConfiguredRunnerAdoptsNewSnapshot() {
  bte::frontend::BacktestTab unconfigured;
  QSignalSpy rejected(&unconfigured,
                      &bte::frontend::BacktestTab::dataSnapshotApplied);
  unconfigured.setDataSnapshot(QString(64, 'a'));
  QCOMPARE(rejected.count(), 1);
  QCOMPARE(rejected.first().at(1).toBool(), false);
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const ScopedEnvironmentRestore resultStoreRestore{"BTE_RESULT_STORE"};
  const ScopedEnvironmentRestore dataStoreRestore{"BTE_DATA_STORE"};
  const ScopedEnvironmentRestore snapshotRestore{"BTE_DATA_SNAPSHOT_ID"};
  const auto root = std::filesystem::path{directory.path().toStdString()};
  const auto first = buildApplicationSnapshot(root, "ONLY");
  const auto second = buildApplicationSnapshot(root, "NEXT");
  QVERIFY(first.ok() && second.ok());
  QVERIFY(qputenv("BTE_RESULT_STORE", (root / "Results").string().c_str()));
  QVERIFY(qputenv("BTE_DATA_STORE", (root / "Data").string().c_str()));
  QVERIFY(qputenv("BTE_DATA_SNAPSHOT_ID", first.value().snapshotId.c_str()));
  auto tab = bte::frontend::BacktestTab::createApplicationConfigured();
  auto *symbol = tab->findChild<QComboBox *>("backtestSymbolCombo");
  QVERIFY(bte::test::waitUntil(
      [symbol] { return symbol->currentText() == "ONLY"; }));
  QSignalSpy applied(tab.get(),
                     &bte::frontend::BacktestTab::dataSnapshotApplied);
  tab->setDataSnapshot(QString::fromStdString(second.value().snapshotId));
  QVERIFY(bte::test::waitUntil([&applied] { return applied.count() == 1; }));
  QCOMPARE(applied.first().at(1).toBool(), true);
  QCOMPARE(symbol->currentText(), QString{"NEXT"});
  tab->setDataSnapshot(QString::fromStdString(second.value().snapshotId));
  tab->setDataSnapshot(QString::fromStdString(second.value().snapshotId));
  QVERIFY(bte::test::waitUntil([&applied] { return applied.count() == 3; }));
  QVERIFY(applied.at(1).at(1).toBool() != applied.at(2).at(1).toBool());
  QCOMPARE(symbol->currentText(), QString{"NEXT"});
  tab->setDataSnapshot(QString(64, 'f'));
  QVERIFY(bte::test::waitUntil([&applied] { return applied.count() == 4; }));
  QCOMPARE(applied.last().at(1).toBool(), false);
  QCOMPARE(symbol->currentText(), QString{"NEXT"});
}

void BacktestTabTest::applicationConfiguredRunnerDistinguishesEmptySnapshot() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const ScopedEnvironmentRestore resultStoreRestore{"BTE_RESULT_STORE"};
  const ScopedEnvironmentRestore dataStoreRestore{"BTE_DATA_STORE"};
  const ScopedEnvironmentRestore snapshotRestore{"BTE_DATA_SNAPSHOT_ID"};
  const auto root = std::filesystem::path{directory.path().toStdString()};
  const auto built = buildApplicationSnapshot(root, "EMPTY", true);
  QVERIFY2(built.ok(), built.error().message.c_str());
  QVERIFY(qputenv("BTE_RESULT_STORE", (root / "Results").string().c_str()));
  QVERIFY(qputenv("BTE_DATA_STORE", (root / "Data").string().c_str()));
  QVERIFY(qputenv("BTE_DATA_SNAPSHOT_ID", built.value().snapshotId.c_str()));

  auto tab = bte::frontend::BacktestTab::createApplicationConfigured();
  auto *run = tab->findChild<QPushButton *>("backtestRunButton");
  auto *symbol = tab->findChild<QComboBox *>("backtestSymbolCombo");
  auto *status = tab->findChild<QLabel *>("backtestSourceStatusLabel");
  QVERIFY(run && symbol && status);
  QVERIFY(bte::test::waitUntil(
      [status] { return status->text().contains("contains no market bars"); }));
  QVERIFY(!run->isEnabled());
  QCOMPARE(symbol->count(), 0);
}

void BacktestTabTest::
    snapshotSummaryWorkerContainsStandardAndUnknownExceptions() {
  const auto storage = bte::bindings::PersistedBacktestStorage{};
  const auto makeError = [](const bte::core::ErrorCode code,
                            std::string message) {
    return bte::core::makeError(code, std::move(message));
  };
  const auto standardFailure =
      bte::frontend::detail::loadSnapshotSummaryWithoutExceptions(
          storage,
          [](const bte::bindings::PersistedBacktestStorage &)
              -> bte::frontend::detail::SnapshotSummaryResult {
            throw std::runtime_error{"snapshot summary failed"};
          },
          makeError);
  QVERIFY(!standardFailure.ok());
  QCOMPARE(standardFailure.error().code, bte::core::ErrorCode::internal);
  QVERIFY(standardFailure.error().message.find("snapshot summary failed") !=
          std::string::npos);

  const auto unknownFailure =
      bte::frontend::detail::loadSnapshotSummaryWithoutExceptions(
          storage,
          [](const bte::bindings::PersistedBacktestStorage &)
              -> bte::frontend::detail::SnapshotSummaryResult { throw 42; },
          makeError);
  QVERIFY(!unknownFailure.ok());
  QCOMPARE(unknownFailure.error().code, bte::core::ErrorCode::internal);
  QCOMPARE(unknownFailure.error().message,
           std::string{"Unable to load Backtest snapshot summary"});
}

void BacktestTabTest::
    snapshotSummaryWorkerUsesFallbackWhenErrorCreationThrows() {
  const auto storage = bte::bindings::PersistedBacktestStorage{};
  const auto throwDuringErrorCreation = [](const bte::core::ErrorCode,
                                           std::string) -> bte::core::Error {
    throw std::bad_alloc{};
  };

  const auto result =
      bte::frontend::detail::loadSnapshotSummaryWithoutExceptions(
          storage,
          [](const bte::bindings::PersistedBacktestStorage &)
              -> bte::frontend::detail::SnapshotSummaryResult {
            throw std::runtime_error{"snapshot summary failed"};
          },
          throwDuringErrorCreation);

  QVERIFY(!result.ok());
  QCOMPARE(result.error().code, bte::core::ErrorCode::internal);
  QVERIFY(result.error().message.empty());
}

void BacktestTabTest::
    snapshotSummaryWorkerUsesFallbackForUnknownErrorCreation() {
  const auto storage = bte::bindings::PersistedBacktestStorage{};
  const auto throwDuringErrorCreation = [](const bte::core::ErrorCode,
                                           std::string) -> bte::core::Error {
    throw 42;
  };

  const auto result =
      bte::frontend::detail::loadSnapshotSummaryWithoutExceptions(
          storage,
          [](const bte::bindings::PersistedBacktestStorage &)
              -> bte::frontend::detail::SnapshotSummaryResult { throw 7; },
          throwDuringErrorCreation);

  QVERIFY(!result.ok());
  QCOMPARE(result.error().code, bte::core::ErrorCode::internal);
  QVERIFY(result.error().message.empty());
}

void BacktestTabTest::applicationConfiguredRunnerWiresPersistedVerification() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const ScopedEnvironmentRestore resultStoreRestore{"BTE_RESULT_STORE"};
  const ScopedEnvironmentRestore dataStoreRestore{"BTE_DATA_STORE"};
  const ScopedEnvironmentRestore snapshotRestore{"BTE_DATA_SNAPSHOT_ID"};
  const auto root = std::filesystem::path{directory.path().toStdString()};
  const auto built = buildApplicationSnapshot(root, "ONLY");
  QVERIFY2(built.ok(), built.error().message.c_str());
  QVERIFY(qputenv("BTE_RESULT_STORE", (root / "Results").string().c_str()));
  QVERIFY(qputenv("BTE_DATA_STORE", (root / "Data").string().c_str()));
  QVERIFY(qputenv("BTE_DATA_SNAPSHOT_ID", built.value().snapshotId.c_str()));
  auto tab = bte::frontend::BacktestTab::createApplicationConfigured();
  tab->setConsentProvider([](const std::string &) { return true; });
  tab->setPythonStrategyDraft("def create_strategy(params):\n    return None\n",
                              "{\"quantity\":1}");
  auto *verify =
      tab->findChild<QPushButton *>("backtestVerifyReproducibilityButton");
  auto *run = tab->findChild<QPushButton *>("backtestRunButton");
  auto *status = tab->findChild<QLabel *>("backtestStatusLabel");
  QVERIFY(verify != nullptr);
  QVERIFY(run != nullptr);
  QVERIFY(status != nullptr);
  QVERIFY(bte::test::waitUntil([verify] { return verify->isEnabled(); }));
  QVERIFY(verify->isEnabled());

  QTest::mouseClick(verify, Qt::LeftButton);

  QVERIFY(bte::test::waitUntil([run, status] {
    return run->isEnabled() &&
           status->text().startsWith("Verification could not complete");
  }));
}

void BacktestTabTest::selectableConditionsSubmitTypedPlanToBackend() {
  std::mutex captureMutex;
  std::optional<bte::bindings::BacktestConfiguration> captured;
  bte::frontend::BacktestTab tab{
      [&captureMutex,
       &captured](bte::bindings::BacktestConfiguration configuration,
                  bte::core::CancellationToken) {
        const std::scoped_lock lock{captureMutex};
        captured = std::move(configuration);
        return bte::core::Result<bte::bindings::BacktestSnapshot>{
            filledSnapshot()};
      }};
  auto *strategy = tab.findChild<QComboBox *>("backtestStrategyCombo");
  auto *buyLogic = tab.findChild<QComboBox *>("backtestBuyLogicCombo");
  auto *buyMetric = tab.findChild<QComboBox *>("backtestBuyMetricCombo");
  auto *buyPeriod = tab.findChild<QSpinBox *>("backtestBuyPeriodSpinBox");
  auto *buyThreshold =
      tab.findChild<QDoubleSpinBox *>("backtestBuyThresholdSpinBox");
  auto *buySecond =
      tab.findChild<QCheckBox *>("backtestBuySecondEnabledCheckBox");
  auto *buySecondMetric =
      tab.findChild<QComboBox *>("backtestBuySecondMetricCombo");
  auto *run = tab.findChild<QPushButton *>("backtestRunButton");
  auto *status = tab.findChild<QLabel *>("backtestStatusLabel");
  QVERIFY(strategy != nullptr);
  QVERIFY(buyLogic != nullptr);
  QVERIFY(buyMetric != nullptr);
  QVERIFY(buyPeriod != nullptr);
  QVERIFY(buyThreshold != nullptr);
  QVERIFY(buySecond != nullptr);
  QVERIFY(buySecondMetric != nullptr);
  QVERIFY(run != nullptr);
  QVERIFY(status != nullptr);

  strategy->setCurrentText("Selectable conditions");
  buyLogic->setCurrentIndex(1);
  buyMetric->setCurrentText("MACD histogram");
  buyPeriod->setValue(16);
  buyThreshold->setValue(60.0);
  buySecond->setChecked(true);
  buySecondMetric->setCurrentText("Close change %");
  QTest::mouseClick(run, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil(
      [&status] { return status->text().contains("Completed"); }));

  const std::scoped_lock lock{captureMutex};
  QVERIFY(captured.has_value());
  QVERIFY(captured->selectableStrategy.has_value());
  const auto &buy = captured->selectableStrategy->buy;
  QCOMPARE(buy.logic, bte::strategy::ConditionLogic::any);
  QCOMPARE(buy.conditions.size(), 2U);
  QCOMPARE(buy.conditions[0].source, bte::strategy::ConditionSource::indicator);
  QCOMPARE(buy.conditions[0].indicator.kind,
           bte::indicators::IndicatorKind::macd);
  QCOMPARE(buy.conditions[0].indicator.period, 8);
  QCOMPARE(buy.conditions[0].indicator.secondaryPeriod, 16);
  QCOMPARE(buy.conditions[0].indicator.signalPeriod, 5);
  QCOMPARE(buy.conditions[0].threshold, 60.0);
  QCOMPARE(buy.conditions[0].thresholdDomain,
           bte::indicators::NumericDomain::price);
  QCOMPARE(buy.conditions[1].source,
           bte::strategy::ConditionSource::closeChangePercent);
  QCOMPARE(buy.conditions[1].thresholdDomain,
           bte::indicators::NumericDomain::percent);
}

void BacktestTabTest::selectableMetricsSubmitTypedPlansToBackend() {
  struct MetricCase final {
    QString label;
    bte::strategy::ConditionSource source;
    bte::indicators::NumericDomain domain;
    std::optional<bte::indicators::IndicatorKind> indicatorKind;
    bte::indicators::IndicatorOutput indicatorOutput =
        bte::indicators::IndicatorOutput::value;
    int expectedLookbackPeriod = 0;
  };
  const auto metricCases = std::vector<MetricCase>{
      {"Close change %",
       bte::strategy::ConditionSource::closeChangePercent,
       bte::indicators::NumericDomain::percent,
       {}},
      {"Previous data-day close change %",
       bte::strategy::ConditionSource::previousDataDayCloseChangePercent,
       bte::indicators::NumericDomain::percent,
       {}},
      {"Up X% over selected period",
       bte::strategy::ConditionSource::dataDayGainPercent,
       bte::indicators::NumericDomain::percent,
       {},
       bte::indicators::IndicatorOutput::value,
       30},
      {"Down X% from period high",
       bte::strategy::ConditionSource::periodHighDrawdownPercent,
       bte::indicators::NumericDomain::percent,
       {},
       bte::indicators::IndicatorOutput::value,
       21},
      {"Up X% from period low",
       bte::strategy::ConditionSource::periodLowReboundPercent,
       bte::indicators::NumericDomain::percent,
       {},
       bte::indicators::IndicatorOutput::value,
       21},
      {"Break period high",
       bte::strategy::ConditionSource::breakPeriodHigh,
       bte::indicators::NumericDomain::scalar,
       {},
       bte::indicators::IndicatorOutput::value,
       21},
      {"Break period low",
       bte::strategy::ConditionSource::breakPeriodLow,
       bte::indicators::NumericDomain::scalar,
       {},
       bte::indicators::IndicatorOutput::value,
       21},
      {"Close",
       bte::strategy::ConditionSource::barField,
       bte::indicators::NumericDomain::price,
       {}},
      {"SMA", bte::strategy::ConditionSource::indicator,
       bte::indicators::NumericDomain::price,
       bte::indicators::IndicatorKind::sma},
      {"EMA", bte::strategy::ConditionSource::indicator,
       bte::indicators::NumericDomain::price,
       bte::indicators::IndicatorKind::ema},
      {"WMA", bte::strategy::ConditionSource::indicator,
       bte::indicators::NumericDomain::price,
       bte::indicators::IndicatorKind::wma},
      {"RSI", bte::strategy::ConditionSource::indicator,
       bte::indicators::NumericDomain::percent,
       bte::indicators::IndicatorKind::rsi},
      {"MACD histogram", bte::strategy::ConditionSource::indicator,
       bte::indicators::NumericDomain::price,
       bte::indicators::IndicatorKind::macd,
       bte::indicators::IndicatorOutput::histogram},
      {"Bollinger upper", bte::strategy::ConditionSource::indicator,
       bte::indicators::NumericDomain::price,
       bte::indicators::IndicatorKind::bollingerBands,
       bte::indicators::IndicatorOutput::upper},
      {"ATR", bte::strategy::ConditionSource::indicator,
       bte::indicators::NumericDomain::price,
       bte::indicators::IndicatorKind::atr},
      {"ADX", bte::strategy::ConditionSource::indicator,
       bte::indicators::NumericDomain::percent,
       bte::indicators::IndicatorKind::adx},
      {"Stochastic %K", bte::strategy::ConditionSource::indicator,
       bte::indicators::NumericDomain::percent,
       bte::indicators::IndicatorKind::stochastic,
       bte::indicators::IndicatorOutput::percentK},
      {"Donchian upper", bte::strategy::ConditionSource::indicator,
       bte::indicators::NumericDomain::price,
       bte::indicators::IndicatorKind::donchian,
       bte::indicators::IndicatorOutput::upper},
      {"VWAP", bte::strategy::ConditionSource::indicator,
       bte::indicators::NumericDomain::price,
       bte::indicators::IndicatorKind::vwap},
      {"OBV", bte::strategy::ConditionSource::indicator,
       bte::indicators::NumericDomain::volume,
       bte::indicators::IndicatorKind::obv},
      {"ROC", bte::strategy::ConditionSource::indicator,
       bte::indicators::NumericDomain::percent,
       bte::indicators::IndicatorKind::roc},
      {"Momentum", bte::strategy::ConditionSource::indicator,
       bte::indicators::NumericDomain::price,
       bte::indicators::IndicatorKind::momentum},
      {"True range", bte::strategy::ConditionSource::indicator,
       bte::indicators::NumericDomain::price,
       bte::indicators::IndicatorKind::trueRange},
      {"Volume",
       bte::strategy::ConditionSource::barField,
       bte::indicators::NumericDomain::volume,
       {}},
  };

  std::mutex captureMutex;
  std::optional<bte::bindings::BacktestConfiguration> captured;
  std::atomic_int runCount = 0;
  bte::frontend::BacktestTab tab{
      [&captureMutex, &captured,
       &runCount](bte::bindings::BacktestConfiguration configuration,
                  bte::core::CancellationToken) {
        const std::scoped_lock lock{captureMutex};
        captured = std::move(configuration);
        runCount.fetch_add(1);
        return bte::core::Result<bte::bindings::BacktestSnapshot>{
            filledSnapshot()};
      }};
  auto *strategy = tab.findChild<QComboBox *>("backtestStrategyCombo");
  auto *metric = tab.findChild<QComboBox *>("backtestBuyMetricCombo");
  auto *period = tab.findChild<QSpinBox *>("backtestBuyPeriodSpinBox");
  auto *run = tab.findChild<QPushButton *>("backtestRunButton");
  const auto rows = std::array{
      std::tuple{"backtestBuyMetricCombo", "backtestBuyComparisonCombo",
                 "backtestBuyThresholdSpinBox", "backtestBuyPeriodSpinBox"},
      std::tuple{"backtestBuySecondMetricCombo",
                 "backtestBuySecondComparisonCombo",
                 "backtestBuySecondThresholdSpinBox",
                 "backtestBuySecondPeriodSpinBox"},
      std::tuple{"backtestSellMetricCombo", "backtestSellComparisonCombo",
                 "backtestSellThresholdSpinBox", "backtestSellPeriodSpinBox"},
      std::tuple{"backtestSellSecondMetricCombo",
                 "backtestSellSecondComparisonCombo",
                 "backtestSellSecondThresholdSpinBox",
                 "backtestSellSecondPeriodSpinBox"},
  };
  auto *buySecondEnabled =
      tab.findChild<QCheckBox *>("backtestBuySecondEnabledCheckBox");
  auto *sellSecondEnabled =
      tab.findChild<QCheckBox *>("backtestSellSecondEnabledCheckBox");
  QVERIFY(strategy != nullptr);
  QVERIFY(metric != nullptr);
  QVERIFY(period != nullptr);
  QVERIFY(run != nullptr);
  QVERIFY(buySecondEnabled != nullptr);
  QVERIFY(sellSecondEnabled != nullptr);

  strategy->setCurrentText("Selectable conditions");
  buySecondEnabled->setChecked(true);
  sellSecondEnabled->setChecked(true);
  const auto conditionsEqual = [](const bte::strategy::Condition &left,
                                  const bte::strategy::Condition &right) {
    return left.source == right.source && left.comparison == right.comparison &&
           left.threshold == right.threshold &&
           left.thresholdDomain == right.thresholdDomain &&
           left.barField == right.barField &&
           left.indicator.kind == right.indicator.kind &&
           left.indicator.period == right.indicator.period &&
           left.indicator.secondaryPeriod == right.indicator.secondaryPeriod &&
           left.indicator.signalPeriod == right.indicator.signalPeriod &&
           left.indicator.output == right.indicator.output &&
           left.indicator.field == right.indicator.field &&
           left.lookbackPeriod == right.lookbackPeriod;
  };
  for (std::size_t index = 0; index < metricCases.size(); ++index) {
    const auto &metricCase = metricCases[index];
    for (const auto &[metricName, comparisonName, thresholdName, periodName] :
         rows) {
      auto *rowMetric = tab.findChild<QComboBox *>(metricName);
      auto *rowComparison = tab.findChild<QComboBox *>(comparisonName);
      auto *rowThreshold = tab.findChild<QDoubleSpinBox *>(thresholdName);
      auto *rowPeriod = tab.findChild<QSpinBox *>(periodName);
      QVERIFY(rowMetric != nullptr);
      QVERIFY(rowComparison != nullptr);
      QVERIFY(rowThreshold != nullptr);
      QVERIFY(rowPeriod != nullptr);
      rowPeriod->setValue(18);
      rowMetric->setCurrentText(metricCase.label);
      rowComparison->setCurrentIndex(0);
      rowThreshold->setValue(5.0);
    }
    QTest::mouseClick(run, Qt::LeftButton);
    const auto expectedRuns = static_cast<int>(index + 1U);
    QVERIFY(bte::test::waitUntil([&runCount, expectedRuns, &run] {
      return runCount.load() == expectedRuns && run->isEnabled();
    }));

    const std::scoped_lock lock{captureMutex};
    QVERIFY(captured.has_value());
    QVERIFY(captured->selectableStrategy.has_value());
    const auto &plan = *captured->selectableStrategy;
    QCOMPARE(plan.buy.conditions.size(), std::size_t{2});
    QCOMPARE(plan.sell.conditions.size(), std::size_t{2});
    const auto &condition = plan.buy.conditions[0];
    QCOMPARE(condition.source, metricCase.source);
    QCOMPARE(condition.thresholdDomain, metricCase.domain);
    if (metricCase.expectedLookbackPeriod > 0) {
      QCOMPARE(condition.lookbackPeriod, metricCase.expectedLookbackPeriod);
      QCOMPARE(period->value(), metricCase.expectedLookbackPeriod);
      QCOMPARE(condition.indicator.period, 14);
      QVERIFY(metric->toolTip().contains("CSV/UTC data days"));
      QVERIFY(period->toolTip().contains("CSV/UTC dates"));
      if (metricCase.source ==
              bte::strategy::ConditionSource::breakPeriodHigh ||
          metricCase.source == bte::strategy::ConditionSource::breakPeriodLow) {
        QCOMPARE(condition.comparison, bte::strategy::Comparison::greaterThan);
        QCOMPARE(condition.threshold, 0.0);
      } else {
        QCOMPARE(condition.comparison,
                 bte::strategy::Comparison::greaterThanOrEqual);
        QCOMPARE(condition.threshold, 5.0);
      }
    }
    if (metricCase.label == "MACD histogram") {
      QCOMPARE(condition.indicator.period, 9);
      QCOMPARE(condition.indicator.secondaryPeriod, 18);
      QCOMPARE(condition.indicator.signalPeriod, 6);
    } else if (metricCase.expectedLookbackPeriod == 0) {
      QCOMPARE(condition.indicator.period, 18);
    }
    if (metricCase.indicatorKind.has_value()) {
      QCOMPARE(condition.indicator.kind, metricCase.indicatorKind.value());
      QCOMPARE(condition.indicator.output, metricCase.indicatorOutput);
    }
    const auto equivalentRows =
        std::array{&plan.buy.conditions[1], &plan.sell.conditions[0],
                   &plan.sell.conditions[1]};
    for (std::size_t rowIndex = 0; rowIndex < equivalentRows.size();
         ++rowIndex) {
      QVERIFY2(
          conditionsEqual(condition, *equivalentRows[rowIndex]),
          qPrintable(metricCase.label + " row " + QString::number(rowIndex)));
    }
    const auto equivalentPlan = bte::strategy::SelectableStrategyPlan{
        .buy = {.logic = plan.buy.logic, .conditions = {condition, condition}},
        .sell = {.logic = plan.sell.logic,
                 .conditions = {condition, condition}},
    };
    QCOMPARE(bte::strategy::canonicalStrategyHash(captured->selectableStrategy),
             bte::strategy::canonicalStrategyHash(equivalentPlan));
  }
}

void BacktestTabTest::selectableConditionRowsPreserveTypedPlansAndIdentity() {
  std::mutex captureMutex;
  std::optional<bte::bindings::BacktestConfiguration> captured;
  std::atomic_int runCount = 0;
  bte::frontend::BacktestTab tab{
      [&captureMutex, &captured,
       &runCount](bte::bindings::BacktestConfiguration configuration,
                  bte::core::CancellationToken) {
        const std::scoped_lock lock{captureMutex};
        captured = std::move(configuration);
        ++runCount;
        return bte::core::Result<bte::bindings::BacktestSnapshot>{
            filledSnapshot()};
      }};
  auto *strategy = tab.findChild<QComboBox *>("backtestStrategyCombo");
  auto *run = tab.findChild<QPushButton *>("backtestRunButton");
  QVERIFY(strategy != nullptr);
  QVERIFY(run != nullptr);
  strategy->setCurrentText("Selectable conditions");

  struct RowNames final {
    const char *metric;
    const char *comparison;
    const char *threshold;
    const char *period;
    const char *secondEnabled;
    const char *secondMetric;
    const char *secondComparison;
    const char *secondThreshold;
    const char *secondPeriod;
  };
  const auto rows = std::array{
      RowNames{"backtestBuyMetricCombo", "backtestBuyComparisonCombo",
               "backtestBuyThresholdSpinBox", "backtestBuyPeriodSpinBox",
               "backtestBuySecondEnabledCheckBox",
               "backtestBuySecondMetricCombo",
               "backtestBuySecondComparisonCombo",
               "backtestBuySecondThresholdSpinBox",
               "backtestBuySecondPeriodSpinBox"},
      RowNames{"backtestSellMetricCombo", "backtestSellComparisonCombo",
               "backtestSellThresholdSpinBox", "backtestSellPeriodSpinBox",
               "backtestSellSecondEnabledCheckBox",
               "backtestSellSecondMetricCombo",
               "backtestSellSecondComparisonCombo",
               "backtestSellSecondThresholdSpinBox",
               "backtestSellSecondPeriodSpinBox"},
  };
  for (const auto &row : rows) {
    for (const auto &[metricName, comparisonName, thresholdName, periodName] :
         std::array{
             std::tuple{row.metric, row.comparison, row.threshold, row.period},
             std::tuple{row.secondMetric, row.secondComparison,
                        row.secondThreshold, row.secondPeriod}}) {
      auto *metric = tab.findChild<QComboBox *>(metricName);
      auto *comparison = tab.findChild<QComboBox *>(comparisonName);
      auto *threshold = tab.findChild<QDoubleSpinBox *>(thresholdName);
      auto *period = tab.findChild<QSpinBox *>(periodName);
      QVERIFY(metric != nullptr);
      QVERIFY(comparison != nullptr);
      QVERIFY(threshold != nullptr);
      QVERIFY(period != nullptr);
      metric->setCurrentText("RSI");
      comparison->setCurrentText("is at least");
      threshold->setValue(42.5);
      period->setValue(9);
    }
    auto *secondEnabled = tab.findChild<QCheckBox *>(row.secondEnabled);
    QVERIFY(secondEnabled != nullptr);
    secondEnabled->setChecked(true);
  }

  const auto expectedCondition = bte::strategy::Condition{
      .source = bte::strategy::ConditionSource::indicator,
      .comparison = bte::strategy::Comparison::greaterThanOrEqual,
      .threshold = 42.5,
      .thresholdDomain = bte::indicators::NumericDomain::percent,
      .indicator = {.kind = bte::indicators::IndicatorKind::rsi, .period = 9},
  };
  const auto conditionMatches = [&expectedCondition](
                                    const bte::strategy::Condition &condition) {
    return condition.source == expectedCondition.source &&
           condition.comparison == expectedCondition.comparison &&
           condition.threshold == expectedCondition.threshold &&
           condition.thresholdDomain == expectedCondition.thresholdDomain &&
           condition.indicator.kind == expectedCondition.indicator.kind &&
           condition.indicator.period == expectedCondition.indicator.period &&
           condition.indicator.output == expectedCondition.indicator.output;
  };

  QTest::mouseClick(run, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil(
      [&runCount, run] { return runCount.load() == 1 && run->isEnabled(); }));
  auto expectedPlan = bte::strategy::SelectableStrategyPlan{
      .buy = {.logic = bte::strategy::ConditionLogic::all,
              .conditions = {expectedCondition, expectedCondition}},
      .sell = {.logic = bte::strategy::ConditionLogic::all,
               .conditions = {expectedCondition, expectedCondition}},
  };
  {
    const std::scoped_lock lock{captureMutex};
    QVERIFY(captured.has_value());
    QVERIFY(captured->selectableStrategy.has_value());
    const auto &plan = *captured->selectableStrategy;
    QCOMPARE(plan.buy.conditions.size(), std::size_t{2});
    QCOMPARE(plan.sell.conditions.size(), std::size_t{2});
    for (const auto &condition : plan.buy.conditions) {
      QVERIFY(conditionMatches(condition));
    }
    for (const auto &condition : plan.sell.conditions) {
      QVERIFY(conditionMatches(condition));
    }
    QCOMPARE(bte::strategy::canonicalStrategyHash(captured->selectableStrategy),
             bte::strategy::canonicalStrategyHash(expectedPlan));
  }

  for (const auto &row : rows) {
    auto *secondEnabled = tab.findChild<QCheckBox *>(row.secondEnabled);
    auto *secondMetric = tab.findChild<QComboBox *>(row.secondMetric);
    auto *secondThreshold =
        tab.findChild<QDoubleSpinBox *>(row.secondThreshold);
    QVERIFY(secondEnabled != nullptr);
    QVERIFY(secondMetric != nullptr);
    QVERIFY(secondThreshold != nullptr);
    secondEnabled->setChecked(false);
    secondMetric->setCurrentText("Volume");
    secondThreshold->setValue(99.0);
  }
  QTest::mouseClick(run, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil(
      [&runCount, run] { return runCount.load() == 2 && run->isEnabled(); }));
  expectedPlan.buy.conditions.resize(1);
  expectedPlan.sell.conditions.resize(1);
  {
    const std::scoped_lock lock{captureMutex};
    QVERIFY(captured.has_value());
    QVERIFY(captured->selectableStrategy.has_value());
    const auto &plan = *captured->selectableStrategy;
    QCOMPARE(plan.buy.conditions.size(), std::size_t{1});
    QCOMPARE(plan.sell.conditions.size(), std::size_t{1});
    QVERIFY(conditionMatches(plan.buy.conditions.front()));
    QVERIFY(conditionMatches(plan.sell.conditions.front()));
    QCOMPARE(bte::strategy::canonicalStrategyHash(captured->selectableStrategy),
             bte::strategy::canonicalStrategyHash(expectedPlan));
  }
}

void BacktestTabTest::
    selectableConditionFieldsFollowKeyboardOrderWhenEnabled() {
  bte::frontend::BacktestTab tab{[](bte::bindings::BacktestConfiguration,
                                    bte::core::CancellationToken) {
    return bte::core::Result<bte::bindings::BacktestSnapshot>{filledSnapshot()};
  }};
  tab.resize(1440, 900);
  tab.show();
  QVERIFY(QTest::qWaitForWindowExposed(&tab));
  auto *strategy = tab.findChild<QComboBox *>("backtestStrategyCombo");
  QVERIFY(strategy != nullptr);
  strategy->setCurrentText("Selectable conditions");

  const auto expectedOrder = std::array<QWidget *, 12>{
      tab.findChild<QComboBox *>("backtestBuyLogicCombo"),
      tab.findChild<QComboBox *>("backtestBuyMetricCombo"),
      tab.findChild<QComboBox *>("backtestBuyComparisonCombo"),
      tab.findChild<QDoubleSpinBox *>("backtestBuyThresholdSpinBox"),
      tab.findChild<QSpinBox *>("backtestBuyPeriodSpinBox"),
      tab.findChild<QCheckBox *>("backtestBuySecondEnabledCheckBox"),
      tab.findChild<QComboBox *>("backtestSellLogicCombo"),
      tab.findChild<QComboBox *>("backtestSellMetricCombo"),
      tab.findChild<QComboBox *>("backtestSellComparisonCombo"),
      tab.findChild<QDoubleSpinBox *>("backtestSellThresholdSpinBox"),
      tab.findChild<QSpinBox *>("backtestSellPeriodSpinBox"),
      tab.findChild<QCheckBox *>("backtestSellSecondEnabledCheckBox"),
  };
  QVERIFY(std::ranges::all_of(
      expectedOrder, [](const QWidget *widget) { return widget != nullptr; }));
  auto *buySecondEnabled = expectedOrder[5];
  auto *buySecondMetric =
      tab.findChild<QComboBox *>("backtestBuySecondMetricCombo");
  auto *buySecondComparison =
      tab.findChild<QComboBox *>("backtestBuySecondComparisonCombo");
  auto *buySecondThreshold =
      tab.findChild<QDoubleSpinBox *>("backtestBuySecondThresholdSpinBox");
  auto *buySecondPeriod =
      tab.findChild<QSpinBox *>("backtestBuySecondPeriodSpinBox");
  QVERIFY(buySecondMetric != nullptr);
  QVERIFY(buySecondComparison != nullptr);
  QVERIFY(buySecondThreshold != nullptr);
  QVERIFY(buySecondPeriod != nullptr);
  QVERIFY(!buySecondMetric->isEnabled());
  QVERIFY(!buySecondComparison->isEnabled());
  QVERIFY(!buySecondThreshold->isEnabled());
  QVERIFY(!buySecondPeriod->isEnabled());

  const auto focusBelongsTo = [](QWidget *focus, QWidget *expected) {
    while (focus != nullptr && focus != expected) {
      focus = focus->parentWidget();
    }
    return focus == expected;
  };
  expectedOrder.front()->setFocus();
  auto *focus = QApplication::focusWidget();
  QVERIFY(focusBelongsTo(focus, expectedOrder.front()));
  for (std::size_t index = 1; index < expectedOrder.size(); ++index) {
    QTest::keyClick(focus, Qt::Key_Tab);
    focus = QApplication::focusWidget();
    QVERIFY(focus != nullptr);
    QVERIFY2(
        focusBelongsTo(focus, expectedOrder[index]),
        qPrintable(QString{"Unexpected focus after condition field %1"}.arg(
            index - 1)));
  }

  buySecondEnabled->setFocus();
  QTest::keyClick(buySecondEnabled, Qt::Key_Space);
  QVERIFY(buySecondMetric->isEnabled());
  focus = buySecondEnabled;
  const auto secondRowOrder = std::array<QWidget *, 5>{
      buySecondMetric, buySecondComparison, buySecondThreshold, buySecondPeriod,
      expectedOrder[6]};
  for (auto *expected : secondRowOrder) {
    QTest::keyClick(focus, Qt::Key_Tab);
    focus = QApplication::focusWidget();
    QVERIFY(focus != nullptr);
    QVERIFY(focusBelongsTo(focus, expected));
  }
}

void BacktestTabTest::
    previousDataDayCloseMetricUsesPositiveDownUpAndExplainsUtcSource() {
  QVERIFY(thread() == QCoreApplication::instance()->thread());
  std::mutex captureMutex;
  std::optional<bte::bindings::BacktestConfiguration> captured;
  std::atomic_int runCount = 0;
  bte::frontend::BacktestTab tab{
      [&captureMutex, &captured,
       &runCount](bte::bindings::BacktestConfiguration configuration,
                  const bte::core::CancellationToken &) {
        const std::scoped_lock lock{captureMutex};
        captured = std::move(configuration);
        runCount.fetch_add(1);
        return bte::core::Result<bte::bindings::BacktestSnapshot>{
            filledSnapshot()};
      }};
  const auto controls = previousDataDayControls(tab);
  QVERIFY(previousDataDayControlsArePresent(controls));
  controls.strategy->setCurrentText("Selectable conditions");
  controls.metric->setCurrentText("Previous data-day close change %");
  QVERIFY(previousDataDayUiContractIsVisible(controls));
  controls.threshold->setValue(0.0);
  QCOMPARE(controls.threshold->value(), 0.0001);

  controls.threshold->setValue(5.0);
  controls.comparison->setCurrentText("Down at least");
  QVERIFY(runBacktestAndWait(controls.run, runCount, 1));
  QVERIFY(capturedPreviousDataDayConditionMatches(
      captureMutex, captured, bte::strategy::Comparison::lessThanOrEqual,
      -5.0));

  controls.threshold->setValue(2.5);
  controls.comparison->setCurrentText("Up at least");
  QVERIFY(runBacktestAndWait(controls.run, runCount, 2));
  QVERIFY(capturedPreviousDataDayConditionMatches(
      captureMutex, captured, bte::strategy::Comparison::greaterThanOrEqual,
      2.5));

  controls.metric->setCurrentText("Close change %");
  QVERIFY(legacyConditionEditorIsRestored(controls));
}

void BacktestTabTest::selectableMetricUnitsDescribeEveryConditionRow() {
  bte::frontend::BacktestTab tab{[](bte::bindings::BacktestConfiguration,
                                    bte::core::CancellationToken) {
    return bte::core::Result<bte::bindings::BacktestSnapshot>{filledSnapshot()};
  }};
  auto *strategy = tab.findChild<QComboBox *>("backtestStrategyCombo");
  QVERIFY(strategy != nullptr);
  strategy->setCurrentText("Selectable conditions");
  auto *buySecondEnabled =
      tab.findChild<QCheckBox *>("backtestBuySecondEnabledCheckBox");
  auto *sellSecondEnabled =
      tab.findChild<QCheckBox *>("backtestSellSecondEnabledCheckBox");
  QVERIFY(buySecondEnabled != nullptr);
  QVERIFY(sellSecondEnabled != nullptr);
  buySecondEnabled->setChecked(true);
  sellSecondEnabled->setChecked(true);

  struct MetricDisplayCase {
    QString label;
    QString suffix;
    bool usesPeriod;
    QString meaning;
    QString example;
  };
  const auto metrics = std::array{
      MetricDisplayCase{"Close change %", " %", false,
                        "previous actual bar close in percent points",
                        "5 means a 5% rise; -5 means a 5% fall"},
      MetricDisplayCase{"Close", " USD", false, "Current close price in USD",
                        "100 means $100 per share"},
      MetricDisplayCase{"SMA", " USD", true, "Indicator price in USD",
                        "100 means $100 per share"},
      MetricDisplayCase{"EMA", " USD", true, "Indicator price in USD",
                        "100 means $100 per share"},
      MetricDisplayCase{"WMA", " USD", true, "Indicator price in USD",
                        "100 means $100 per share"},
      MetricDisplayCase{"RSI", " level", true,
                        "level from 0 to 100, not a price change",
                        "30 means oscillator level 30, not a 30% price drop"},
      MetricDisplayCase{"MACD histogram", " USD", true,
                        "Signed price difference in USD, not a percentage",
                        "-2 means a $2 negative difference"},
      MetricDisplayCase{"Bollinger upper", " USD", true,
                        "Indicator price in USD", "100 means $100 per share"},
      MetricDisplayCase{"ATR", " USD", true,
                        "Average price range in USD, not a percentage",
                        "2 means a $2 range"},
      MetricDisplayCase{"ADX", " level", true,
                        "level from 0 to 100, not a price change",
                        "30 means oscillator level 30, not a 30% price drop"},
      MetricDisplayCase{"Stochastic %K", " level", true,
                        "level from 0 to 100, not a price change",
                        "30 means oscillator level 30, not a 30% price drop"},
      MetricDisplayCase{"Donchian upper", " USD", true,
                        "Indicator price in USD", "100 means $100 per share"},
      MetricDisplayCase{"VWAP", " USD", true, "Indicator price in USD",
                        "100 means $100 per share"},
      MetricDisplayCase{"OBV", " shares", false,
                        "on-balance volume in shares, not dollars",
                        "-100 means net negative 100 shares"},
      MetricDisplayCase{"ROC", " %", true,
                        "selected bar lookback in percent points",
                        "5 means a 5% rise, not 0.05%"},
      MetricDisplayCase{"Momentum", " USD", true,
                        "Signed price difference in USD, not a percentage",
                        "-2 means a $2 negative difference"},
      MetricDisplayCase{"True range", " USD", false,
                        "Current bar true range in USD, not a percentage",
                        "2 means a $2 range"},
      MetricDisplayCase{"Volume", " shares", false,
                        "Current bar trading volume in shares",
                        "100 means 100 shares"},
  };
  const auto rows = std::array{
      std::tuple{"backtestBuyMetricCombo", "backtestBuyThresholdSpinBox",
                 "backtestBuyPeriodSpinBox"},
      std::tuple{"backtestBuySecondMetricCombo",
                 "backtestBuySecondThresholdSpinBox",
                 "backtestBuySecondPeriodSpinBox"},
      std::tuple{"backtestSellMetricCombo", "backtestSellThresholdSpinBox",
                 "backtestSellPeriodSpinBox"},
      std::tuple{"backtestSellSecondMetricCombo",
                 "backtestSellSecondThresholdSpinBox",
                 "backtestSellSecondPeriodSpinBox"},
  };
  for (const auto &[metricName, thresholdName, periodName] : rows) {
    auto *metric = tab.findChild<QComboBox *>(metricName);
    auto *threshold = tab.findChild<QDoubleSpinBox *>(thresholdName);
    auto *period = tab.findChild<QSpinBox *>(periodName);
    QVERIFY(metric != nullptr);
    QVERIFY(threshold != nullptr);
    QVERIFY(period != nullptr);
    threshold->setValue(5.0);
    for (const auto &expected : metrics) {
      metric->setCurrentText(expected.label);
      QCOMPARE(threshold->suffix(), expected.suffix);
      QCOMPARE(threshold->value(), 5.0);
      const auto descriptions =
          std::array{metric->toolTip(), metric->accessibleDescription(),
                     threshold->toolTip(), threshold->accessibleDescription()};
      for (const auto &description : descriptions) {
        QVERIFY(description.contains(expected.label));
        QVERIFY(description.contains(expected.meaning));
        QVERIFY(description.contains(expected.example));
      }
      QVERIFY(period->isEnabled());
      if (expected.usesPeriod) {
        QVERIFY(period->toolTip().contains("bars"));
        QVERIFY(period->toolTip().contains("warm-up"));
        QVERIFY(period->accessibleDescription().contains("bars"));
        QVERIFY(period->accessibleDescription().contains("warm-up"));
      } else {
        QVERIFY(period->toolTip().contains("does not use a period"));
        QVERIFY(
            period->accessibleDescription().contains("does not use a period"));
        QVERIFY(period->toolTip().contains("strategy identity"));
        QVERIFY(period->accessibleDescription().contains("strategy identity"));
      }
    }
  }
  buySecondEnabled->setChecked(false);
  sellSecondEnabled->setChecked(false);
  for (const auto &periodName : std::array{"backtestBuySecondPeriodSpinBox",
                                           "backtestSellSecondPeriodSpinBox"}) {
    auto *period = tab.findChild<QSpinBox *>(periodName);
    QVERIFY(period != nullptr);
    QVERIFY(!period->isEnabled());
  }
}

void BacktestTabTest::metricLabelsDoNotRescaleSignedOrZeroThresholds() {
  std::mutex captureMutex;
  std::optional<bte::bindings::BacktestConfiguration> captured;
  std::atomic_int runCount = 0;
  bte::frontend::BacktestTab tab{
      [&captureMutex, &captured,
       &runCount](bte::bindings::BacktestConfiguration configuration,
                  bte::core::CancellationToken) {
        const std::scoped_lock lock{captureMutex};
        captured = std::move(configuration);
        ++runCount;
        return bte::core::Result<bte::bindings::BacktestSnapshot>{
            filledSnapshot()};
      }};
  auto *strategy = tab.findChild<QComboBox *>("backtestStrategyCombo");
  auto *logic = tab.findChild<QComboBox *>("backtestBuyLogicCombo");
  auto *metric = tab.findChild<QComboBox *>("backtestBuyMetricCombo");
  auto *threshold =
      tab.findChild<QDoubleSpinBox *>("backtestBuyThresholdSpinBox");
  auto *secondEnabled =
      tab.findChild<QCheckBox *>("backtestBuySecondEnabledCheckBox");
  auto *secondMetric =
      tab.findChild<QComboBox *>("backtestBuySecondMetricCombo");
  auto *secondThreshold =
      tab.findChild<QDoubleSpinBox *>("backtestBuySecondThresholdSpinBox");
  auto *run = tab.findChild<QPushButton *>("backtestRunButton");
  QVERIFY(strategy != nullptr);
  QVERIFY(logic != nullptr);
  QVERIFY(metric != nullptr);
  QVERIFY(threshold != nullptr);
  QVERIFY(secondEnabled != nullptr);
  QVERIFY(secondMetric != nullptr);
  QVERIFY(secondThreshold != nullptr);
  QVERIFY(run != nullptr);
  strategy->setCurrentText("Selectable conditions");
  secondEnabled->setChecked(true);
  logic->setCurrentText("Match ANY (OR)");
  metric->setCurrentText("Close change %");
  threshold->setValue(5.0);
  secondMetric->setCurrentText("ROC");
  secondThreshold->setValue(0.05);
  QTest::mouseClick(run, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil(
      [&] { return runCount.load() == 1 && run->isEnabled(); }));
  {
    const std::scoped_lock lock{captureMutex};
    QVERIFY(captured->selectableStrategy.has_value());
    const auto &buy = captured->selectableStrategy->buy;
    QCOMPARE(buy.logic, bte::strategy::ConditionLogic::any);
    QCOMPARE(buy.conditions.size(), std::size_t{2});
    QCOMPARE(buy.conditions[0].threshold, 5.0);
    QCOMPARE(buy.conditions[1].threshold, 0.05);
  }
  logic->setCurrentText("Match ALL (AND)");
  metric->setCurrentText("Momentum");
  threshold->setValue(-5.0);
  secondMetric->setCurrentText("OBV");
  secondThreshold->setValue(0.0);
  QTest::mouseClick(run, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil(
      [&] { return runCount.load() == 2 && run->isEnabled(); }));
  {
    const std::scoped_lock lock{captureMutex};
    QVERIFY(captured->selectableStrategy.has_value());
    const auto &buy = captured->selectableStrategy->buy;
    QCOMPARE(buy.logic, bte::strategy::ConditionLogic::all);
    QCOMPARE(buy.conditions[0].threshold, -5.0);
    QCOMPARE(buy.conditions[1].threshold, 0.0);
  }
}

void BacktestTabTest::selectableConditionStatusNamesItsSelectedStrategy() {
  bte::frontend::BacktestTab tab{[](bte::bindings::BacktestConfiguration,
                                    bte::core::CancellationToken) {
    return bte::core::Result<bte::bindings::BacktestSnapshot>{filledSnapshot()};
  }};
  auto *strategy = tab.findChild<QComboBox *>("backtestStrategyCombo");
  auto *run = tab.findChild<QPushButton *>("backtestRunButton");
  auto *status = tab.findChild<QLabel *>("backtestStatusLabel");
  QVERIFY(strategy != nullptr);
  QVERIFY(run != nullptr);
  QVERIFY(status != nullptr);

  strategy->setCurrentText("Selectable conditions");
  QTest::mouseClick(run, Qt::LeftButton);

  QVERIFY(bte::test::waitUntil(
      [&status] { return status->text().contains("selectable strategy"); }));
  QVERIFY(!status->text().contains("starter order"));
}

void BacktestTabTest::selectableControlsPresentNoSignalAndSellFill() {
  std::atomic_int invocation = 0;
  std::mutex captureMutex;
  std::optional<bte::bindings::BacktestConfiguration> captured;
  bte::frontend::BacktestTab tab{
      [&captureMutex, &captured,
       &invocation](bte::bindings::BacktestConfiguration configuration,
                    bte::core::CancellationToken) {
        {
          const std::scoped_lock lock{captureMutex};
          captured = std::move(configuration);
        }
        if (invocation.fetch_add(1) == 0) {
          return bte::core::Result<bte::bindings::BacktestSnapshot>{
              noFillSnapshot(
                  bte::bindings::BacktestOutcome::completedNoSignal)};
        }
        auto snapshot = filledSnapshot();
        snapshot.fills.front().side = bte::bindings::BacktestFillSide::sell;
        return bte::core::Result<bte::bindings::BacktestSnapshot>{snapshot};
      }};
  auto *strategy = tab.findChild<QComboBox *>("backtestStrategyCombo");
  auto *sellSecond =
      tab.findChild<QCheckBox *>("backtestSellSecondEnabledCheckBox");
  auto *sellLogic = tab.findChild<QComboBox *>("backtestSellLogicCombo");
  auto *sellMetric = tab.findChild<QComboBox *>("backtestSellMetricCombo");
  auto *sellThreshold =
      tab.findChild<QDoubleSpinBox *>("backtestSellThresholdSpinBox");
  auto *sellSecondMetric =
      tab.findChild<QComboBox *>("backtestSellSecondMetricCombo");
  auto *sellSecondThreshold =
      tab.findChild<QDoubleSpinBox *>("backtestSellSecondThresholdSpinBox");
  auto *run = tab.findChild<QPushButton *>("backtestRunButton");
  auto *status = tab.findChild<QLabel *>("backtestStatusLabel");
  auto *trades = tab.findChild<QTableView *>("backtestTradeLogTable");
  QVERIFY(strategy != nullptr);
  QVERIFY(sellSecond != nullptr);
  QVERIFY(sellLogic != nullptr);
  QVERIFY(sellMetric != nullptr);
  QVERIFY(sellThreshold != nullptr);
  QVERIFY(sellSecondMetric != nullptr);
  QVERIFY(sellSecondThreshold != nullptr);
  QVERIFY(run != nullptr);
  QVERIFY(status != nullptr);
  QVERIFY(trades != nullptr);

  strategy->setCurrentText("Selectable conditions");
  const auto sellAnyIndex = sellLogic->findText("Match ANY (OR)");
  QVERIFY(sellAnyIndex >= 0);
  sellLogic->setCurrentIndex(sellAnyIndex);
  sellMetric->setCurrentText("ROC");
  sellThreshold->setValue(-2.0);
  QVERIFY(!sellSecondMetric->isEnabled());
  QTest::mouseClick(sellSecond, Qt::LeftButton);
  sellSecondMetric->setCurrentText("Stochastic %K");
  sellSecondThreshold->setValue(20.0);
  QVERIFY(sellSecondMetric->isEnabled());
  QTest::mouseClick(run, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil([&status] {
    return status->text().contains("no selectable condition");
  }));
  {
    const std::scoped_lock lock{captureMutex};
    QVERIFY(captured.has_value());
    QVERIFY(captured->selectableStrategy.has_value());
    const auto &sell = captured->selectableStrategy->sell;
    QCOMPARE(sell.logic, bte::strategy::ConditionLogic::any);
    QCOMPARE(sell.conditions.size(), 2U);
    QCOMPARE(sell.conditions[0].indicator.kind,
             bte::indicators::IndicatorKind::roc);
    QCOMPARE(sell.conditions[0].threshold, -2.0);
    QCOMPARE(sell.conditions[1].indicator.kind,
             bte::indicators::IndicatorKind::stochastic);
    QCOMPARE(sell.conditions[1].indicator.output,
             bte::indicators::IndicatorOutput::percentK);
    QCOMPARE(sell.conditions[1].threshold, 20.0);
  }

  QTest::mouseClick(run, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil(
      [&trades] { return trades->model()->rowCount() == 1; }));
  QCOMPARE(trades->model()->rowCount(), 1);
  QCOMPARE(trades->model()->index(0, 1).data().toString(), QString{"Sell"});
}

void BacktestTabTest::
    backtestIdlePresentationIsCompactAndActionsHaveEmphasis() {
  bte::frontend::BacktestTab tab;
  auto *run = tab.findChild<QPushButton *>("backtestRunButton");
  auto *cancel = tab.findChild<QPushButton *>("backtestCancelOperationButton");
  auto *save = tab.findChild<QPushButton *>("backtestSaveResultButton");
  auto *saveAndReplay =
      tab.findChild<QPushButton *>("backtestSaveAndReplayButton");
  auto *summary = tab.findChild<QGroupBox *>("backtestSummaryBox");
  auto *diagnosticsBox = tab.findChild<QGroupBox *>("backtestDiagnosticsBox");
  auto *emptyState = tab.findChild<QLabel *>("backtestTradeLogEmptyStateLabel");
  auto *tradeLog = tab.findChild<QTableView *>("backtestTradeLogTable");
  QVERIFY(run != nullptr);
  QVERIFY(cancel != nullptr);
  QVERIFY(save != nullptr);
  QVERIFY(saveAndReplay != nullptr);
  QVERIFY(summary != nullptr);
  QVERIFY(diagnosticsBox != nullptr);
  QVERIFY(emptyState != nullptr);
  QVERIFY(tradeLog != nullptr);

  QCOMPARE(run->property("actionEmphasis").toString(), QString{"primary"});
  QCOMPARE(cancel->property("actionEmphasis").toString(), QString{"secondary"});
  QCOMPARE(save->property("actionEmphasis").toString(), QString{"secondary"});
  QCOMPARE(saveAndReplay->property("actionEmphasis").toString(),
           QString{"secondary"});
  QVERIFY(!save->isEnabled());
  QVERIFY(!saveAndReplay->isEnabled());
  QVERIFY(summary->isHidden());
  QVERIFY(diagnosticsBox->isHidden());
  QVERIFY(!emptyState->isHidden());
  QVERIFY(tradeLog->isHidden());
  QVERIFY(tab.styleSheet().contains("QPushButton:disabled"));
}

void BacktestTabTest::backtestRunningStateEmphasizesCancellation() {
  std::atomic_bool started = false;
  bte::frontend::BacktestTab tab{
      [&started](bte::bindings::BacktestConfiguration,
                 bte::core::CancellationToken token) {
        started.store(true);
        while (!token.isCancellationRequested()) {
          QThread::msleep(1);
        }
        return bte::core::Result<bte::bindings::BacktestSnapshot>{
            bte::core::makeError(bte::core::ErrorCode::cancelled,
                                 "backtest was cancelled")};
      }};
  auto *run = tab.findChild<QPushButton *>("backtestRunButton");
  auto *cancel = tab.findChild<QPushButton *>("backtestCancelOperationButton");
  auto *emptyState = tab.findChild<QLabel *>("backtestTradeLogEmptyStateLabel");
  auto *tradeLog = tab.findChild<QTableView *>("backtestTradeLogTable");
  QVERIFY(run != nullptr);
  QVERIFY(cancel != nullptr);
  QVERIFY(emptyState != nullptr);
  QVERIFY(tradeLog != nullptr);

  QTest::mouseClick(run, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil([&started] { return started.load(); }));
  QCOMPARE(run->property("actionEmphasis").toString(), QString{"secondary"});
  QCOMPARE(cancel->property("actionEmphasis").toString(), QString{"primary"});
  QVERIFY(cancel->isEnabled());
  QVERIFY(!emptyState->isHidden());
  QVERIFY(emptyState->text().contains("fill activity"));
  QVERIFY(tradeLog->isHidden());

  QTest::mouseClick(cancel, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil([run] { return run->isEnabled(); }));
  QCOMPARE(run->property("actionEmphasis").toString(), QString{"primary"});
  QCOMPARE(cancel->property("actionEmphasis").toString(), QString{"secondary"});
}

void BacktestTabTest::failedBacktestRevealsCompactDiagnostics() {
  bte::frontend::BacktestTab tab{
      [](bte::bindings::BacktestConfiguration, bte::core::CancellationToken) {
        return bte::core::Result<bte::bindings::BacktestSnapshot>{
            bte::core::makeError(bte::core::ErrorCode::invalidArgument,
                                 "selected data is unavailable")};
      }};
  auto *run = tab.findChild<QPushButton *>("backtestRunButton");
  auto *status = tab.findChild<QLabel *>("backtestStatusLabel");
  auto *diagnosticsBox = tab.findChild<QGroupBox *>("backtestDiagnosticsBox");
  auto *diagnostics =
      tab.findChild<QPlainTextEdit *>("backtestStrategyDiagnostics");
  auto *summary = tab.findChild<QGroupBox *>("backtestSummaryBox");
  auto *emptyState = tab.findChild<QLabel *>("backtestTradeLogEmptyStateLabel");
  auto *tradeLog = tab.findChild<QTableView *>("backtestTradeLogTable");
  QVERIFY(run != nullptr);
  QVERIFY(status != nullptr);
  QVERIFY(diagnosticsBox != nullptr);
  QVERIFY(diagnostics != nullptr);
  QVERIFY(summary != nullptr);
  QVERIFY(emptyState != nullptr);
  QVERIFY(tradeLog != nullptr);
  tab.show();
  QTest::mouseClick(run, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil([run] { return run->isEnabled(); }));
  QVERIFY(status->text().contains("selected data is unavailable"));
  QVERIFY(diagnosticsBox->isVisibleTo(&tab));
  QVERIFY(!diagnosticsBox->isChecked());
  QVERIFY(diagnostics->isHidden());
  QVERIFY(summary->isHidden());
  QVERIFY(!emptyState->isHidden());
  QVERIFY(emptyState->text().contains("did not complete"));
  QVERIFY(tradeLog->isHidden());
  QCOMPARE(run->property("actionEmphasis").toString(), QString{"primary"});

  diagnosticsBox->setFocus();
  QVERIFY(diagnosticsBox->hasFocus());
  QTest::keyClick(diagnosticsBox, Qt::Key_Space);
  QVERIFY(diagnosticsBox->isChecked());
  QCoreApplication::processEvents();
  QVERIFY(diagnostics->isVisibleTo(&tab));
  QVERIFY(diagnostics->toPlainText().contains("selected data is unavailable"));
  QVERIFY(
      diagnostics->textInteractionFlags().testFlag(Qt::TextSelectableByMouse));
}

void BacktestTabTest::completedBacktestEmphasizesResultAndFinancialSummary() {
  auto snapshot = filledSnapshot();
  snapshot.resultId = "backtest-ui-result";
  snapshot.strategyDiagnostics = {"Review the rejected order note."};
  bte::frontend::BacktestTab tab{
      [snapshot](bte::bindings::BacktestConfiguration,
                 bte::core::CancellationToken) {
        return bte::core::Result<bte::bindings::BacktestSnapshot>{snapshot};
      }};
  auto *run = tab.findChild<QPushButton *>("backtestRunButton");
  auto *save = tab.findChild<QPushButton *>("backtestSaveResultButton");
  auto *saveAndReplay =
      tab.findChild<QPushButton *>("backtestSaveAndReplayButton");
  auto *summary = tab.findChild<QGroupBox *>("backtestSummaryBox");
  auto *equity = tab.findChild<QLabel *>("backtestEquityLabel");
  auto *pnl = tab.findChild<QLabel *>("backtestPnlLabel");
  auto *cash = tab.findChild<QLabel *>("backtestCashLabel");
  auto *position = tab.findChild<QLabel *>("backtestPositionLabel");
  auto *market = tab.findChild<QLabel *>("backtestMarketValueLabel");
  auto *bars = tab.findChild<QLabel *>("backtestBarsLabel");
  auto *diagnosticsBox = tab.findChild<QGroupBox *>("backtestDiagnosticsBox");
  auto *diagnostics =
      tab.findChild<QPlainTextEdit *>("backtestStrategyDiagnostics");
  auto *emptyState = tab.findChild<QLabel *>("backtestTradeLogEmptyStateLabel");
  auto *tradeLog = tab.findChild<QTableView *>("backtestTradeLogTable");
  QVERIFY(run != nullptr);
  QVERIFY(save != nullptr);
  QVERIFY(saveAndReplay != nullptr);
  QVERIFY(summary != nullptr);
  QVERIFY(equity != nullptr);
  QVERIFY(pnl != nullptr);
  QVERIFY(cash != nullptr);
  QVERIFY(position != nullptr);
  QVERIFY(market != nullptr);
  QVERIFY(bars != nullptr);
  QVERIFY(diagnosticsBox != nullptr);
  QVERIFY(diagnostics != nullptr);
  QVERIFY(emptyState != nullptr);
  QVERIFY(tradeLog != nullptr);
  tab.show();

  QTest::mouseClick(run, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil(
      [saveAndReplay] { return saveAndReplay->isEnabled(); }));
  QCOMPARE(run->property("actionEmphasis").toString(), QString{"secondary"});
  QCOMPARE(save->property("actionEmphasis").toString(), QString{"secondary"});
  QCOMPARE(saveAndReplay->property("actionEmphasis").toString(),
           QString{"primary"});
  QVERIFY(summary->isVisibleTo(&tab));
  QCOMPARE(equity->property("summaryEmphasis").toString(), QString{"primary"});
  QCOMPARE(pnl->property("summaryEmphasis").toString(), QString{"primary"});
  QCOMPARE(cash->property("summaryEmphasis").toString(), QString{"secondary"});
  QVERIFY(equity->accessibleDescription().contains("Primary result metric"));
  QVERIFY(cash->accessibleDescription().contains("Secondary result metric"));
  auto *summaryLayout = qobject_cast<QGridLayout *>(summary->layout());
  QVERIFY(summaryLayout != nullptr);
  auto rowFor = [summaryLayout](QWidget *widget) {
    int row = -1;
    int column = -1;
    int rowSpan = -1;
    int columnSpan = -1;
    summaryLayout->getItemPosition(summaryLayout->indexOf(widget), &row,
                                   &column, &rowSpan, &columnSpan);
    return row;
  };
  QCOMPARE(rowFor(equity), 0);
  QCOMPARE(rowFor(pnl), 0);
  QCOMPARE(rowFor(cash), 1);
  QCOMPARE(rowFor(position), 1);
  QCOMPARE(rowFor(market), 1);
  QCOMPARE(rowFor(bars), 2);
  QVERIFY(diagnosticsBox->isVisibleTo(&tab));
  QVERIFY(!diagnosticsBox->isChecked());
  QVERIFY(diagnostics->isHidden());
  QVERIFY(emptyState->isHidden());
  QVERIFY(tradeLog->isVisibleTo(&tab));

  diagnosticsBox->setFocus();
  QVERIFY(diagnosticsBox->hasFocus());
  QTest::keyClick(diagnosticsBox, Qt::Key_Space);
  QVERIFY(diagnosticsBox->isChecked());
  QCoreApplication::processEvents();
  QVERIFY(diagnostics->isVisibleTo(&tab));
  QVERIFY(diagnostics->toPlainText().contains("rejected order note"));
}

void BacktestTabTest::completedBacktestWithoutFillsShowsCompactEmptyState() {
  const auto snapshot =
      noFillSnapshot(bte::bindings::BacktestOutcome::completedNoSignal);
  bte::frontend::BacktestTab tab{
      [snapshot](bte::bindings::BacktestConfiguration,
                 bte::core::CancellationToken) {
        return bte::core::Result<bte::bindings::BacktestSnapshot>{snapshot};
      }};
  auto *run = tab.findChild<QPushButton *>("backtestRunButton");
  auto *save = tab.findChild<QPushButton *>("backtestSaveResultButton");
  auto *saveAndReplay =
      tab.findChild<QPushButton *>("backtestSaveAndReplayButton");
  auto *summary = tab.findChild<QGroupBox *>("backtestSummaryBox");
  auto *diagnosticsBox = tab.findChild<QGroupBox *>("backtestDiagnosticsBox");
  auto *emptyState = tab.findChild<QLabel *>("backtestTradeLogEmptyStateLabel");
  auto *tradeLog = tab.findChild<QTableView *>("backtestTradeLogTable");
  QVERIFY(run != nullptr);
  QVERIFY(save != nullptr);
  QVERIFY(saveAndReplay != nullptr);
  QVERIFY(summary != nullptr);
  QVERIFY(diagnosticsBox != nullptr);
  QVERIFY(emptyState != nullptr);
  QVERIFY(tradeLog != nullptr);
  tab.show();

  QTest::mouseClick(run, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil([run] {
    return run->isEnabled() &&
           run->property("actionEmphasis").toString() == QString{"primary"};
  }));

  QVERIFY(summary->isVisibleTo(&tab));
  QVERIFY(diagnosticsBox->isHidden());
  QVERIFY(!emptyState->isHidden());
  QVERIFY(emptyState->text().contains("No fills were generated"));
  QVERIFY(tradeLog->isHidden());
  QVERIFY(!save->isEnabled());
  QVERIFY(!saveAndReplay->isEnabled());
  QCOMPARE(run->property("actionEmphasis").toString(), QString{"primary"});
}

void BacktestTabTest::managedPythonRunCanBeSavedAndReplayedThroughTheGui() {
#if !defined(BTE_TEST_MANAGED_RUNTIME_PROFILE_PATH) ||                         \
    !defined(BTE_PYTHON_WORKER_BOOTSTRAP_PATH)
  QSKIP("Managed Python runtime is only available in the managed profile.");
#else
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto root = std::filesystem::path{directory.path().toStdString()};
  const auto resourcesRoot = root / "Resources";
  const auto profileRoot =
      std::filesystem::path{BTE_TEST_MANAGED_RUNTIME_PROFILE_PATH};
  const auto runtimeProfiles = resourcesRoot / "RuntimeProfiles";
  std::filesystem::create_directories(runtimeProfiles);
  std::error_code symlinkError;
  std::filesystem::create_directory_symlink(
      profileRoot, runtimeProfiles / profileRoot.filename(), symlinkError);
  QVERIFY2(!symlinkError, symlinkError.message().c_str());

  const auto bootstrapDirectory = resourcesRoot / "Python";
  std::filesystem::create_directories(bootstrapDirectory);
  const auto packagedBootstrap = bootstrapDirectory / "worker_bootstrap.py";
  std::filesystem::copy_file(BTE_PYTHON_WORKER_BOOTSTRAP_PATH,
                             packagedBootstrap);
  ScopedEnvironmentRestore resourcesOverride{"BTE_PYTHON_RESOURCES_ROOT"};
  ScopedEnvironmentRestore bootstrapOverride{"BTE_PYTHON_WORKER_BOOTSTRAP"};
  QVERIFY(qputenv("BTE_PYTHON_RESOURCES_ROOT",
                  QByteArray::fromStdString(resourcesRoot.string())));
  QVERIFY(qputenv("BTE_PYTHON_WORKER_BOOTSTRAP", QByteArray{}));

  const auto sourceDirectory = root / "Source";
  std::filesystem::create_directories(sourceDirectory);
  std::ofstream sourceFile{sourceDirectory / "AAPL.csv"};
  sourceFile
      << "symbol,ts,open,high,low,close,volume,schemaName\n"
         "AAPL,2024-01-02 00:00:00+00:00,100,101,99,100,1200,ohlcv-1h\n"
         "AAPL,2024-01-02 01:00:00+00:00,101,102,100,101,1200,ohlcv-1h\n"
         "AAPL,2024-01-02 02:00:00+00:00,102,103,101,102,1200,ohlcv-1h\n";
  sourceFile.close();
  const auto built = bte::data::buildReleaseSnapshot({
      .sourceDirectory = sourceDirectory,
      .storeDirectory = root / "Data",
      .symbols = {"AAPL"},
      .rowsPerSegment = 2,
      .calendarHash = std::string(64, 'a'),
      .splitManifestHash = std::string(64, 'b'),
  });
  QVERIFY2(built.ok(), built.error().message.c_str());

  const auto storage = bte::bindings::PersistedBacktestStorage{
      .resultStore = root / "Results",
      .dataStore = root / "Data",
      .snapshotId = built.value().snapshotId,
      .strategyHash = {},
  };
  const std::string source = R"python(import stockbt

STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"

class Example:
    max_history_bars = 1
    indicators = {}

    def on_market(self, ctx):
        if ctx.bar.close == 100.0:
            ctx.orders.buy_market(ctx.symbol, quantity=2)

def create_strategy(params):
    return Example()
)python";
  const auto runPersisted =
      [storage](const bte::bindings::BacktestConfiguration &configuration,
                const bte::core::CancellationToken &cancellation) {
        return bte::bindings::runPersistedBacktestConfiguration(
            configuration, storage, cancellation);
      };
  const auto publish =
      [storage](const std::string &resultId, const std::string &displayName,
                const bte::core::CancellationToken &cancellation) {
        return bte::bindings::publishBacktestDraft(storage, resultId,
                                                   displayName, cancellation);
      };
  bte::frontend::BacktestTab tab{runPersisted, publish};
  tab.setConsentProvider([](const std::string &) { return true; });
  tab.setPythonStrategyDraft(
      QString::fromStdString(source),
      QString::fromLatin1(
          R"json({"fast_period":1,"quantity":2,"slow_period":2})json"));
  auto *start = tab.findChild<QDateEdit *>("backtestStartDateEdit");
  auto *end = tab.findChild<QDateEdit *>("backtestEndDateEdit");
  auto *run = tab.findChild<QPushButton *>("backtestRunButton");
  auto *saveAndReplay =
      tab.findChild<QPushButton *>("backtestSaveAndReplayButton");
  auto *trades = tab.findChild<QTableView *>("backtestTradeLogTable");
  auto *status = tab.findChild<QLabel *>("backtestStatusLabel");
  QVERIFY(start != nullptr);
  QVERIFY(end != nullptr);
  QVERIFY(run != nullptr);
  QVERIFY(saveAndReplay != nullptr);
  QVERIFY(trades != nullptr);
  QVERIFY(status != nullptr);
  start->setDate(QDate{2024, 1, 2});
  end->setDate(QDate{2024, 1, 2});
  QSignalSpy opened{&tab, &bte::frontend::BacktestTab::openResultInReplay};
  std::unique_ptr<bte::bindings::ResultReplay> replay;
  QString replayError;
  QObject::connect(
      &tab, &bte::frontend::BacktestTab::openResultInReplay, &tab,
      [&](const QString &resultId) {
        auto openedReplay = bte::bindings::ResultReplay::open(
            storage.resultStore, storage.dataStore, resultId.toStdString(),
            bte::bindings::ResultReplayTimeframe::hourly);
        if (!openedReplay.ok()) {
          replayError = QString::fromStdString(openedReplay.error().message);
          return;
        }
        replay = std::move(openedReplay).value();
      });

  QTest::mouseClick(run, Qt::LeftButton);
  // Managed runtime startup has four separately enforced phases; leave time
  // for a bundled worker to reach a terminal UI state before timing it out.
  QVERIFY2(bte::test::waitUntil(
               [saveAndReplay, status] {
                 return saveAndReplay->isEnabled() ||
                        !status->text().contains("Running");
               },
               std::chrono::milliseconds{75'000}),
           qPrintable(status->text()));
  QVERIFY2(saveAndReplay->isEnabled(), qPrintable(status->text()));
  QVERIFY2(bte::test::waitUntil(
               [trades] { return trades->model()->rowCount() == 1; },
               std::chrono::milliseconds{5'000}),
           qPrintable(status->text()));
  QCOMPARE(trades->model()->index(0, 1).data().toString(), QString{"Buy"});
  QTest::mouseClick(saveAndReplay, Qt::LeftButton);
  QVERIFY2(bte::test::waitUntil([&opened] { return opened.count() == 1; },
                                std::chrono::milliseconds{10'000}),
           qPrintable(status->text()));
  QVERIFY2(replay != nullptr, qPrintable(replayError));
  QCOMPARE(replay->resultId(), opened.first().first().toString().toStdString());
  QCOMPARE(replay->totalFrames(), 3U);
  QVERIFY(replay->seek(1));
  QVERIFY(replay->current() != nullptr);
  QCOMPARE(replay->current()->fills.size(), 1U);
  QVERIFY(replay->current()->fills.front().isBuy);
  QCOMPARE(replay->current()->fills.front().quantityShares, 2);
#endif
}

} // namespace

QTEST_MAIN(BacktestTabTest)

#include "UnitTest_BacktestTab.moc"

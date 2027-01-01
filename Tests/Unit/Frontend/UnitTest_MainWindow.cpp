#include "MainWindow.h"
#include "MarketUpdateController.h"

#include "Bte/Bindings/ResultReplay.h"
#include "Bte/Bindings/TradingStart.h"
#include "Bte/Data/ReleaseSnapshot.h"
#include "Bte/Frontend/BacktestTab.h"
#include "Bte/Frontend/ExecutionSlot.h"
#include "Bte/Frontend/MarketMonitorTab.h"
#include "Bte/Frontend/QtChartsCandlestickView.h"
#include "Bte/Frontend/ReplayTab.h"
#include "Bte/Frontend/ResultsTab.h"
#include "Bte/Frontend/StrategyTab.h"
#include "Bte/Frontend/TradingTab.h"
#include "Bte/Results/ResultStore.h"

#include "ColorContrastTest.h"
#include "ResultStoreTestHooks.h"
#include "WaitUntil.h"

#include <QAction>
#include <QByteArray>
#include <QChartView>
#include <QComboBox>
#include <QCoreApplication>
#include <QDateEdit>
#include <QDialog>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFile>
#include <QGroupBox>
#include <QLabel>
#include <QLineEdit>
#include <QLineSeries>
#include <QLockFile>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScopeGuard>
#include <QScrollArea>
#include <QSemaphore>
#include <QSettings>
#include <QSignalSpy>
#include <QSpinBox>
#include <QSplitter>
#include <QStandardPaths>
#include <QStatusBar>
#include <QTabWidget>
#include <QTableView>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QThreadPool>
#include <QTimer>
#include <QToolButton>
#include <QWidget>
#include <QtConcurrentRun>

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <memory>
#include <tuple>
#include <variant>

namespace {

bool writeFakeMarketUpdater(const QString &root, const QByteArray &body) {
  QDir directory{root};
  if (!directory.mkpath("DataFetcher")) {
    return false;
  }
  QFile package{directory.filePath("DataFetcher/__init__.py")};
  if (!package.open(QIODevice::WriteOnly)) {
    return false;
  }
  package.close();
  QFile module{directory.filePath("DataFetcher/YahooMarketUpdate.py")};
  if (!module.open(QIODevice::WriteOnly)) {
    return false;
  }
  return module.write(body) == body.size();
}

class MainWindowTest final : public QObject {
  Q_OBJECT

private slots:
  void initTestCase();
  void mountsBacktestAsTheSelectedApplicationPage();
  void backtestConfigurationAndStatusFitAt1024By768WindowSize();
  void backtestControlsStayClusteredInTallApplicationWindow();
  void strategyPrimaryActionMeetsContrastTargetsInsideAppShell();
  void exposesOnlyApprovedApplicationPages();
  void tradingPageExposesStartAndPlaybackControls();
  void tradingShowsProtectiveFillAndReopensBlindHistory();
  void tradingStartsAtSelectedBarAndRevealsOneBarPerStep();
  void tradingRecoversCommittedCheckpointAfterWriteFailure();
  void tradingWorkspaceKeepsChartDominantAtCompactDesktopSize();
  void shellShowsOnlyActionableMenuAndNoStaticStatus();
  void applicationQuitUsesCloseGuard();
  void libraryPagesExplainCurrentDeliveryStatus();
  void strategyHandoffSelectsBacktestAndPageChangesSaveDraft();
  void strategyRunStaysOnPageAndReportsExecutionState();
  void strategyMarketSelectionMatchesBacktest();
  void windowStaysOpenWhenStrategyDraftCannotBeSaved();
  void staleStrategyDraftOffersExplicitDiscardOnClose();
  void unrecoverableDraftDoesNotSilentlyCloseWithNewEdits();
  void resultNavigationSelectsReplayAndPassesExactId();
  void buildInformationShowsLauncherIdentity();
  void marketMonitorTabMountsIdleAndStopsOnClose();
  void marketUpdateControllerPublishesOnlyValidSnapshotEvents();
  void marketUpdateAdoptsPublishedSnapshot();
  void stoppingMarketUpdaterBeforeEventLoopPreventsStart();
  void marketUpdaterRejectsMalformedEventsAndReportsFailures();
  void marketUpdaterStopsAnUnresponsiveProcess();
  void marketUpdaterRejectsOversizedOutput();
  void marketUpdaterRejectsUnterminatedOversizedOutput();
  void marketUpdaterReportsMissingExecutable();
  void restoresMarketUpdateConfigurationForDirectAppLaunch();

private:
  std::unique_ptr<QTemporaryDir> settingsDirectory_;
};

void MainWindowTest::strategyMarketSelectionMatchesBacktest() {
  bte::app::MainWindow window;
  auto *strategySymbol =
      window.findChild<QComboBox *>("pythonStrategySymbolCombo");
  auto *backtestSymbol = window.findChild<QComboBox *>("backtestSymbolCombo");
  auto *strategyStart =
      window.findChild<QDateEdit *>("pythonStrategyStartDateEdit");
  auto *strategyEnd =
      window.findChild<QDateEdit *>("pythonStrategyEndDateEdit");
  auto *backtestStart = window.findChild<QDateEdit *>("backtestStartDateEdit");
  auto *backtestEnd = window.findChild<QDateEdit *>("backtestEndDateEdit");
  QVERIFY(strategySymbol && backtestSymbol && strategyStart && strategyEnd &&
          backtestStart && backtestEnd);
  QCOMPARE(strategyStart->date(), backtestStart->date());
  QCOMPARE(strategyEnd->date(), backtestEnd->date());
  backtestSymbol->addItem("TEST_SYNC_A");
  backtestSymbol->addItem("TEST_SYNC_B");
  backtestSymbol->setCurrentText("TEST_SYNC_A");
  QCOMPARE(strategySymbol->currentText(), QString{"TEST_SYNC_A"});
  QVERIFY(strategySymbol->isEditable());
  strategySymbol->setEditText("test_sync_b");
  QVERIFY(
      QMetaObject::invokeMethod(strategySymbol->lineEdit(), "editingFinished"));
  QCOMPARE(backtestSymbol->currentText(), QString{"TEST_SYNC_B"});
  QVERIFY(backtestSymbol->isEditable());
  backtestSymbol->setEditText("test_sync_a");
  QVERIFY(
      QMetaObject::invokeMethod(backtestSymbol->lineEdit(), "editingFinished"));
  QCOMPARE(strategySymbol->currentText(), QString{"TEST_SYNC_A"});
  backtestSymbol->setCurrentIndex(backtestSymbol->findText("TEST_SYNC_B"));
  backtestStart->setDate(QDate(2024, 1, 2));
  QCOMPARE(strategyStart->date(), QDate(2024, 1, 2));
  strategyEnd->setDate(QDate(2024, 1, 31));
  QCOMPARE(backtestEnd->date(), QDate(2024, 1, 31));
  auto *strategy = window.findChild<bte::frontend::StrategyTab *>();
  auto *run = strategy->findChild<QPushButton *>("pythonStrategyRunButton");
  auto *status = strategy->findChild<QLabel *>("pythonStrategyStatusLabel");
  strategy->findChild<QPlainTextEdit *>("pythonStrategySourceEditor")
      ->setPlainText("# smoke test");
  strategySymbol->setEditText("NOT_IN_SNAPSHOT");
  run->click();
  QCOMPARE(status->text(),
           QString{"Select a symbol available in the data snapshot."});
  QCOMPARE(backtestSymbol->currentText(), QString{"TEST_SYNC_B"});
}

void MainWindowTest::strategyRunStaysOnPageAndReportsExecutionState() {
  bte::app::MainWindow window;
  auto *tabs = window.findChild<QTabWidget *>("mainTabWidget");
  auto *strategy = window.findChild<bte::frontend::StrategyTab *>();
  QVERIFY(tabs != nullptr);
  QVERIFY(strategy != nullptr);
  tabs->setCurrentWidget(strategy);
  auto *run = strategy->findChild<QPushButton *>("pythonStrategyRunButton");
  auto *status = strategy->findChild<QLabel *>("pythonStrategyStatusLabel");
  auto *editor =
      strategy->findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
  QVERIFY(run != nullptr);
  QVERIFY(status != nullptr);
  QVERIFY(editor != nullptr);
  editor->setPlainText("def create_strategy(params):\n    return None\n");
  const auto previous = status->text();
  QTest::mouseClick(run, Qt::LeftButton);
  QCOMPARE(tabs->currentWidget(), strategy);
  QVERIFY(status->text() != previous);
}

void MainWindowTest::marketUpdateControllerPublishesOnlyValidSnapshotEvents() {
  QTemporaryDir temporary;
  QVERIFY(temporary.isValid());
  const QByteArray script =
      "import json\n"
      "print(json.dumps({'type':'snapshot','snapshot_id':'bad'}), flush=True)\n"
      "print(json.dumps({'type':'snapshot','snapshot_id':'a'*64}), "
      "flush=True)\n"
      "print(json.dumps({'type':'progress','symbol':'AAPL','historical_"
      "unverified':['old','last'],"
      "'outside_recent_window':['last','cutoff'],'unresolved_ranges':[['begin',"
      "'end']]}), flush=True)\n"
      "print(json.dumps({'type':'finished','symbols':1,'inserted':0,'"
      "unresolved_symbols':0}), flush=True)\n";
  QVERIFY(writeFakeMarketUpdater(temporary.path(), script));
  bte::app::MarketUpdateController controller{
      QString::fromUtf8(BTE_TEST_PYTHON_EXECUTABLE), temporary.path(),
      "unused-db", "unused-store", "unused-builder"};
  QSignalSpy snapshots(&controller,
                       &bte::app::MarketUpdateController::snapshotReady);
  QSignalSpy progress(&controller,
                      &bte::app::MarketUpdateController::symbolProgress);
  controller.start();
  QVERIFY(bte::test::waitUntil([&snapshots, &progress] {
    return snapshots.count() == 1 && progress.count() == 1;
  }));
  QCOMPARE(snapshots.first().at(0).toString(), QString(64, 'a'));
  QCOMPARE(progress.first().at(0).toString(), QString{"AAPL"});
  QVERIFY(progress.first().at(1).toString().contains("old"));
  QVERIFY(progress.first().at(2).toString().contains("begin"));
  controller.stop();
}

void MainWindowTest::marketUpdateAdoptsPublishedSnapshot() {
  QTemporaryDir temporary;
  QVERIFY(temporary.isValid());
  const auto root = std::filesystem::path{temporary.path().toStdString()};
  const auto source = root / "Source";
  const auto store = root / "Data";
  std::filesystem::create_directories(source);
  const auto make = [&](const char *symbol) {
    std::ofstream output{source / (std::string{symbol} + ".csv")};
    output << "symbol,ts,open,high,low,close,volume,schemaName\n"
           << symbol << ",2024-01-02 14:00:00+00:00,10,12,9,11,100,ohlcv-1h\n";
    output.close();
    return bte::data::buildReleaseSnapshot(
        {.sourceDirectory = source,
         .storeDirectory = store,
         .symbols = {symbol},
         .rowsPerSegment = 2,
         .calendarHash = std::string(64, 'a'),
         .splitManifestHash = std::string(64, 'b')});
  };
  const auto first = make("OLD");
  const auto second = make("NEW");
  QVERIFY(first.ok() && second.ok());
  const auto executable = QString::fromUtf8(BTE_TEST_PYTHON_EXECUTABLE);
  const auto script =
      QByteArray{
          "import json\nprint(json.dumps({'type':'snapshot','snapshot_id':'"} +
      QByteArray::fromStdString(second.value().snapshotId) +
      "'}), flush=True)\nprint(json.dumps({'type':'progress','symbol':'NEW',"
      "'historical_unverified':['old','last'],'unresolved_ranges':[['begin','"
      "end']]}), flush=True)\n";
  QVERIFY(writeFakeMarketUpdater(temporary.path(), script));
  const auto database = temporary.filePath("market.duckdb");
  QFile dummyDatabase{database};
  QVERIFY(dummyDatabase.open(QIODevice::WriteOnly));
  dummyDatabase.close();
  const std::array names{"BTE_RESULT_STORE",         "BTE_DATA_STORE",
                         "BTE_DATA_SNAPSHOT_ID",     "BTE_MARKET_UPDATE_PYTHON",
                         "BTE_MARKET_UPDATE_ROOT",   "BTE_MARKET_UPDATE_DB",
                         "BTE_MARKET_UPDATE_BUILDER"};
  std::array<QByteArray, 7> values{};
  std::array<bool, 7> had{};
  for (std::size_t i = 0; i < names.size(); ++i) {
    had[i] = qEnvironmentVariableIsSet(names[i]);
    values[i] = qgetenv(names[i]);
  }
  const auto restore = qScopeGuard([&] {
    for (std::size_t i = 0; i < names.size(); ++i) {
      if (had[i])
        qputenv(names[i], values[i]);
      else
        qunsetenv(names[i]);
    }
  });
  qputenv("BTE_RESULT_STORE",
          QByteArray::fromStdString((root / "Results").string()));
  qputenv("BTE_DATA_STORE", QByteArray::fromStdString(store.string()));
  qputenv("BTE_DATA_SNAPSHOT_ID",
          QByteArray::fromStdString(first.value().snapshotId));
  qputenv("BTE_MARKET_UPDATE_PYTHON", executable.toUtf8());
  qputenv("BTE_MARKET_UPDATE_ROOT", temporary.path().toUtf8());
  qputenv("BTE_MARKET_UPDATE_DB", database.toUtf8());
  qputenv("BTE_MARKET_UPDATE_BUILDER", executable.toUtf8());
  bte::app::MainWindow window;
  auto *symbol = window.findChild<QComboBox *>("backtestSymbolCombo");
  QVERIFY(symbol);
  QVERIFY(
      bte::test::waitUntil([symbol] { return symbol->currentText() == "NEW"; },
                           std::chrono::milliseconds{10000}));
  auto *trading = window.findChild<bte::frontend::TradingTab *>("tradingTab");
  QVERIFY(trading);
  auto *gaps = window.findChild<QTableWidget *>("marketDataGapsTable");
  auto *showGaps = window.findChild<QPushButton *>("marketDataGapsButton");
  QVERIFY(gaps && showGaps);
  QVERIFY(bte::test::waitUntil([gaps] { return gaps->rowCount() == 1; }));
  QCOMPARE(gaps->item(0, 0)->text(), QString{"NEW"});
  QVERIFY(gaps->item(0, 1)->text().contains("old"));
  QVERIFY(gaps->item(0, 2)->text().contains("begin"));
  auto *updater = window.findChild<bte::app::MarketUpdateController *>();
  auto *updateStatus = window.findChild<QLabel *>("marketUpdateStatusLabel");
  QVERIFY(updater && updateStatus);
  updater->symbolProgress("NEW", "updated history", "updated gap");
  QCOMPARE(gaps->rowCount(), 1);
  QCOMPARE(gaps->item(0, 1)->text(), QString{"updated history"});
  updater->snapshotReady(QString(64, 'f'));
  QVERIFY(bte::test::waitUntil(
      [updateStatus] {
        return updateStatus->text().contains("could not be opened");
      },
      std::chrono::milliseconds{10000}));
  QCOMPARE(symbol->currentText(), QString{"NEW"});
  QTest::qWait(350);
  window.close();
}

void MainWindowTest::stoppingMarketUpdaterBeforeEventLoopPreventsStart() {
  QTemporaryDir temporary;
  QVERIFY(temporary.isValid());
  const auto markerPath = temporary.filePath("DataFetcher/started");
  QVERIFY(writeFakeMarketUpdater(
      temporary.path(), "from pathlib import "
                        "Path\nPath(__file__).with_name('started').touch()\n"));
  bte::app::MarketUpdateController controller{
      QString::fromUtf8(BTE_TEST_PYTHON_EXECUTABLE), temporary.path(), "db",
      "store", "builder"};
  QSignalSpy status(&controller,
                    &bte::app::MarketUpdateController::statusChanged);
  controller.start();
  controller.stop();
  QTest::qWait(150);
  QCOMPARE(status.count(), 0);
  QVERIFY(!QFile::exists(markerPath));
}

void MainWindowTest::marketUpdaterRejectsMalformedEventsAndReportsFailures() {
  QTemporaryDir temporary;
  QVERIFY(temporary.isValid());
  QVERIFY(writeFakeMarketUpdater(
      temporary.path(),
      "import json, sys\n"
      "print('not json', flush=True)\n"
      "for event in [{'type':'progress','symbol':'bad symbol'}, "
      "{'type':'progress','symbol':'AAPL','historical_unverified':['x'*81,'y'],"
      "'unresolved_ranges':[['a'],['b','c']]}, {'type':'error'}]:\n"
      " print(json.dumps(event), flush=True)\n"
      "sys.exit(1)\n"));
  bte::app::MarketUpdateController controller{
      QString::fromUtf8(BTE_TEST_PYTHON_EXECUTABLE), temporary.path(), "db",
      "store", "builder"};
  QSignalSpy progress(&controller,
                      &bte::app::MarketUpdateController::symbolProgress);
  QSignalSpy status(&controller,
                    &bte::app::MarketUpdateController::statusChanged);
  controller.start();
  controller.start();
  QVERIFY(bte::test::waitUntil([&status] {
    for (const auto &event : status) {
      if (event.at(0).toString().contains("stopped before completion"))
        return true;
    }
    return false;
  }));
  QCOMPARE(progress.count(), 1);
  QCOMPARE(progress.first().at(0).toString(), QString{"AAPL"});
  QVERIFY(progress.first().at(1).toString().isEmpty());
  QCOMPARE(progress.first().at(2).toString(), QString{"b to c"});
}

void MainWindowTest::marketUpdaterStopsAnUnresponsiveProcess() {
  QTemporaryDir temporary;
  QVERIFY(temporary.isValid());
  QVERIFY(writeFakeMarketUpdater(
      temporary.path(), "import signal, time\n"
                        "signal.signal(signal.SIGTERM, signal.SIG_IGN)\n"
                        "print('{\"type\":\"snapshot\",\"snapshot_id\":\"' + "
                        "'a'*64 + '\"}', flush=True)\n"
                        "time.sleep(30)\n"));
  bte::app::MarketUpdateController controller{
      QString::fromUtf8(BTE_TEST_PYTHON_EXECUTABLE), temporary.path(), "db",
      "store", "builder"};
  QSignalSpy snapshots(&controller,
                       &bte::app::MarketUpdateController::snapshotReady);
  controller.start();
  QVERIFY(
      bte::test::waitUntil([&snapshots] { return snapshots.count() == 1; }));
  controller.stop();
  QCOMPARE(snapshots.count(), 1);
}

void MainWindowTest::marketUpdaterRejectsOversizedOutput() {
  QTemporaryDir temporary;
  QVERIFY(temporary.isValid());
  QVERIFY(writeFakeMarketUpdater(temporary.path(),
                                 "print('x'*262145, flush=True)\n"));
  bte::app::MarketUpdateController controller{
      QString::fromUtf8(BTE_TEST_PYTHON_EXECUTABLE), temporary.path(), "db",
      "store", "builder"};
  QSignalSpy status(&controller,
                    &bte::app::MarketUpdateController::statusChanged);
  controller.start();
  QVERIFY(bte::test::waitUntil([&status] {
    for (const auto &event : status) {
      if (event.at(0).toString().contains("output exceeded its limit"))
        return true;
    }
    return false;
  }));
}

void MainWindowTest::marketUpdaterReportsMissingExecutable() {
  QTemporaryDir temporary;
  QVERIFY(temporary.isValid());
  bte::app::MarketUpdateController controller{
      temporary.filePath("missing-executable"), temporary.path(), "db", "store",
      "builder"};
  QSignalSpy status(&controller,
                    &bte::app::MarketUpdateController::statusChanged);
  controller.start();
  QVERIFY(bte::test::waitUntil([&status] {
    for (const auto &event : status) {
      if (event.at(0).toString().contains("process failed"))
        return true;
    }
    return false;
  }));
}

void MainWindowTest::marketUpdaterRejectsUnterminatedOversizedOutput() {
  QTemporaryDir temporary;
  QVERIFY(temporary.isValid());
  QVERIFY(writeFakeMarketUpdater(temporary.path(),
                                 "import sys, "
                                 "time\nsys.stdout.write('x'*262145)\nsys."
                                 "stdout.flush()\ntime.sleep(30)\n"));
  bte::app::MarketUpdateController controller{
      QString::fromUtf8(BTE_TEST_PYTHON_EXECUTABLE), temporary.path(), "db",
      "store", "builder"};
  QSignalSpy status(&controller,
                    &bte::app::MarketUpdateController::statusChanged);
  controller.start();
  QVERIFY(bte::test::waitUntil([&status] {
    for (const auto &event : status)
      if (event.at(0).toString().contains("output exceeded its limit"))
        return true;
    return false;
  }));
}

void MainWindowTest::restoresMarketUpdateConfigurationForDirectAppLaunch() {
  QTemporaryDir temporary;
  QVERIFY(temporary.isValid());
  const auto root = std::filesystem::path{temporary.path().toStdString()};
  const auto source = root / "Source";
  const auto store = root / "Data";
  std::filesystem::create_directories(source);
  std::ofstream file{source / "RESTORED.csv"};
  file << "symbol,ts,open,high,low,close,volume,schemaName\n"
          "RESTORED,2024-01-02 14:00:00+00:00,10,12,9,11,100,ohlcv-1h\n";
  file.close();
  const auto built = bte::data::buildReleaseSnapshot(
      {.sourceDirectory = source,
       .storeDirectory = store,
       .symbols = {"RESTORED"},
       .rowsPerSegment = 2,
       .calendarHash = std::string(64, 'a'),
       .splitManifestHash = std::string(64, 'b')});
  QVERIFY(built.ok());
  std::ofstream pointer{store / "CurrentMixedSnapshot"};
  pointer << built.value().snapshotId << '\n';
  pointer.close();
  const auto executable = QString::fromUtf8(BTE_TEST_PYTHON_EXECUTABLE);
  QVERIFY(writeFakeMarketUpdater(temporary.path(), "pass\n"));
  const auto database = temporary.filePath("market.duckdb");
  QFile dummyDatabase{database};
  QVERIFY(dummyDatabase.open(QIODevice::WriteOnly));
  dummyDatabase.close();
  const std::array names{
      "BTE_RESULT_STORE",          "BTE_DATA_STORE",
      "BTE_DATA_SNAPSHOT_ID",      "BTE_MARKET_UPDATE_PYTHON",
      "BTE_MARKET_UPDATE_ROOT",    "BTE_MARKET_UPDATE_DB",
      "BTE_MARKET_UPDATE_BUILDER", "BTE_MARKET_UPDATE_MODE",
      "BTE_MARKET_UPDATE_PERSIST"};
  std::array<QByteArray, 9> values{};
  std::array<bool, 9> had{};
  for (std::size_t i = 0; i < names.size(); ++i) {
    had[i] = qEnvironmentVariableIsSet(names[i]);
    values[i] = qgetenv(names[i]);
    qunsetenv(names[i]);
  }
  const auto restore = qScopeGuard([&] {
    QSettings{}.remove("MarketDataUpdate");
    for (std::size_t i = 0; i < names.size(); ++i) {
      if (had[i])
        qputenv(names[i], values[i]);
      else
        qunsetenv(names[i]);
    }
  });
  QSettings settings;
  settings.setValue("MarketDataUpdate/python", executable);
  settings.setValue("MarketDataUpdate/root", temporary.path());
  settings.setValue("MarketDataUpdate/database", database);
  settings.setValue("MarketDataUpdate/builder", executable);
  settings.setValue("MarketDataUpdate/store",
                    QString::fromStdString(store.string()));
  bte::app::MainWindow window;
  auto *symbol = window.findChild<QComboBox *>("backtestSymbolCombo");
  QVERIFY(symbol);
  QVERIFY(bte::test::waitUntil(
      [symbol] { return symbol->currentText() == "RESTORED"; }));
  QVERIFY(window.findChild<QLabel *>("marketUpdateStatusLabel"));
  window.close();
  const auto clearUpdaterEnvironment = [] {
    for (const auto *name :
         {"BTE_MARKET_UPDATE_PYTHON", "BTE_MARKET_UPDATE_ROOT",
          "BTE_MARKET_UPDATE_DB", "BTE_MARKET_UPDATE_BUILDER"})
      qunsetenv(name);
  };
  clearUpdaterEnvironment();
  QVERIFY(qputenv("BTE_DATA_STORE",
                  QString::fromStdString(store.string()).toUtf8()));
  {
    bte::app::MainWindow suppliedStore;
    QCOMPARE(qEnvironmentVariable("BTE_MARKET_UPDATE_DB"), database);
    suppliedStore.close();
  }
  clearUpdaterEnvironment();
  qunsetenv("BTE_DATA_STORE");
  qunsetenv("BTE_DATA_SNAPSHOT_ID");
  std::filesystem::remove(store / "CurrentMixedSnapshot");
  {
    bte::app::MainWindow missingPointer;
    QVERIFY(qEnvironmentVariable("BTE_DATA_SNAPSHOT_ID").isEmpty());
    missingPointer.close();
  }
  clearUpdaterEnvironment();
  qunsetenv("BTE_DATA_STORE");
  std::ofstream invalidPointer{store / "CurrentMixedSnapshot"};
  invalidPointer << "invalid\n";
  invalidPointer.close();
  {
    bte::app::MainWindow invalidSnapshot;
    QVERIFY(qEnvironmentVariable("BTE_DATA_SNAPSHOT_ID").isEmpty());
    invalidSnapshot.close();
  }
  QVERIFY(qputenv("BTE_MARKET_UPDATE_PYTHON", executable.toUtf8()));
  QVERIFY(qputenv("BTE_MARKET_UPDATE_ROOT", temporary.path().toUtf8()));
  QVERIFY(qputenv("BTE_MARKET_UPDATE_DB", database.toUtf8()));
  QVERIFY(qputenv("BTE_MARKET_UPDATE_BUILDER", executable.toUtf8()));
  QVERIFY(qputenv("BTE_DATA_STORE",
                  QString::fromStdString(store.string()).toUtf8()));
  QVERIFY(qputenv("BTE_MARKET_UPDATE_PERSIST", "1"));
  QSettings{}.remove("MarketDataUpdate");
  {
    bte::app::MainWindow configured;
    QCOMPARE(QSettings{}.value("MarketDataUpdate/database").toString(),
             database);
    configured.close();
  }
  QVERIFY(qputenv("BTE_MARKET_UPDATE_PERSIST", "0"));
  QSettings{}.remove("MarketDataUpdate");
  {
    bte::app::MainWindow notPersisted;
    QVERIFY(!QSettings{}.contains("MarketDataUpdate/database"));
    notPersisted.close();
  }
  QVERIFY(qputenv("BTE_MARKET_UPDATE_MODE", "disabled"));
  QSettings{}.remove("MarketDataUpdate");
  {
    bte::app::MainWindow disabled;
    QVERIFY(!QSettings{}.contains("MarketDataUpdate/database"));
    disabled.close();
  }
  QVERIFY(qunsetenv("BTE_MARKET_UPDATE_MODE"));
  QVERIFY(qputenv("BTE_MARKET_UPDATE_PYTHON", "/missing/python"));
  {
    bte::app::MainWindow unavailable;
    auto *status = unavailable.findChild<QLabel *>("marketUpdateStatusLabel");
    QVERIFY(status);
    QVERIFY(status->text().contains("unavailable"));
    unavailable.close();
  }
}

void MainWindowTest::initTestCase() {
  QStandardPaths::setTestModeEnabled(true);
  QCoreApplication::setOrganizationName("StockBacktesterTests");
  settingsDirectory_ = std::make_unique<QTemporaryDir>();
  QVERIFY(settingsDirectory_->isValid());
  QSettings::setDefaultFormat(QSettings::IniFormat);
  QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                     settingsDirectory_->path());
}

void MainWindowTest::mountsBacktestAsTheSelectedApplicationPage() {
  const bte::app::MainWindow window;

  const auto *tabs = window.findChild<QTabWidget *>("mainTabWidget");
  QVERIFY(tabs != nullptr);
  const auto backtestIndex = [&]() {
    for (auto index = 0; index < tabs->count(); ++index) {
      if (tabs->tabText(index) == "Backtest") {
        return index;
      }
    }
    return -1;
  }();

  QVERIFY(backtestIndex >= 0);
  QVERIFY(dynamic_cast<bte::frontend::BacktestTab *>(
              tabs->widget(backtestIndex)) != nullptr);
  QCOMPARE(tabs->currentIndex(), backtestIndex);
}

void MainWindowTest::backtestConfigurationAndStatusFitAt1024By768WindowSize() {
  bte::app::MainWindow window;
  window.resize(1024, 768);
  auto *tabs = window.findChild<QTabWidget *>("mainTabWidget");
  QVERIFY(tabs != nullptr);
  auto *backtest = qobject_cast<bte::frontend::BacktestTab *>(tabs->widget(1));
  QVERIFY(backtest != nullptr);
  tabs->setCurrentWidget(backtest);

  auto *strategy = backtest->findChild<QComboBox *>("backtestStrategyCombo");
  auto *configuration =
      backtest->findChild<QGroupBox *>("backtestConfigurationBox");
  auto *conditionEditor =
      backtest->findChild<QGroupBox *>("backtestConditionEditorBox");
  auto *status = backtest->findChild<QLabel *>("backtestStatusLabel");
  auto *run = backtest->findChild<QPushButton *>("backtestRunButton");
  QVERIFY(strategy != nullptr);
  QVERIFY(configuration != nullptr);
  QVERIFY(conditionEditor != nullptr);
  QVERIFY(status != nullptr);
  QVERIFY(run != nullptr);
  strategy->setCurrentIndex(1);
  window.show();
  QCoreApplication::processEvents();

  QCOMPARE(window.width(), 1024);
  QVERIFY(configuration->isVisibleTo(backtest));
  QVERIFY(conditionEditor->isVisibleTo(backtest));
  QVERIFY(run->isVisibleTo(backtest));
  QVERIFY(status->isVisibleTo(backtest));
  const auto visibleWithinPage = [backtest](const QWidget *widget) {
    const auto bottomRight =
        widget->mapTo(backtest, widget->rect().bottomRight());
    return bottomRight.x() < backtest->width() &&
           bottomRight.y() < backtest->height();
  };
  const auto configurationItems = std::array{
      "backtestSymbolCombo",           "backtestStrategyCombo",
      "backtestInitialCapitalSpinBox", "backtestStartDateEdit",
      "backtestEndDateEdit",           "backtestQuantitySpinBox",
  };
  for (const auto *objectName : configurationItems) {
    const auto *widget = backtest->findChild<QWidget *>(objectName);
    QVERIFY(widget != nullptr);
    QVERIFY(widget->isVisibleTo(backtest));
    QVERIFY(visibleWithinPage(widget));
  }
  QVERIFY(visibleWithinPage(configuration));
  QVERIFY(visibleWithinPage(run));
  QVERIFY(visibleWithinPage(status));
}

void MainWindowTest::backtestControlsStayClusteredInTallApplicationWindow() {
  bte::app::MainWindow window;
  window.resize(1440, 900);
  window.show();
  QVERIFY(QTest::qWaitForWindowExposed(&window));
  QCoreApplication::processEvents();

  auto *scroll = window.findChild<QScrollArea *>("backtestScrollArea");
  auto *title = window.findChild<QLabel *>("backtestTitleLabel");
  auto *scope = window.findChild<QLabel *>("backtestScopeLabel");
  auto *configuration =
      window.findChild<QGroupBox *>("backtestConfigurationBox");
  auto *sourceStatus = window.findChild<QLabel *>("backtestSourceStatusLabel");
  auto *status = window.findChild<QLabel *>("backtestStatusLabel");
  auto *saveActions = window.findChild<QWidget *>("backtestSaveActions");
  auto *unsavedRuns = window.findChild<QGroupBox *>("backtestUnsavedRunsBox");
  QVERIFY(scroll != nullptr);
  QVERIFY(title != nullptr);
  QVERIFY(scope != nullptr);
  QVERIFY(configuration != nullptr);
  QVERIFY(sourceStatus != nullptr);
  QVERIFY(status != nullptr);
  QVERIFY(saveActions != nullptr);
  QVERIFY(unsavedRuns != nullptr);

  QVERIFY2(scroll->widget()->height() <=
               scroll->widget()->sizeHint().height() + 8,
           qPrintable(QString{"Backtest content expanded to %1 px (hint %2 px)"}
                          .arg(scroll->widget()->height())
                          .arg(scroll->widget()->sizeHint().height())));

  const auto y = [scroll](const QWidget *widget) {
    return widget->mapTo(scroll->widget(), QPoint{}).y();
  };
  const auto gap = [&y](const QWidget *before, const QWidget *after) {
    return y(after) - y(before) - before->height();
  };
  QVERIFY2(title->height() <= title->sizeHint().height() + 4,
           qPrintable(QString{"Backtest title expanded to %1 px (hint %2 px)"}
                          .arg(title->height())
                          .arg(title->sizeHint().height())));
  QVERIFY2(scope->height() <= scope->sizeHint().height() + 4,
           qPrintable(QString{"Backtest scope expanded to %1 px (hint %2 px)"}
                          .arg(scope->height())
                          .arg(scope->sizeHint().height())));
  const auto titleToScopeGap = gap(title, scope);
  QVERIFY2(
      titleToScopeGap >= 0 && titleToScopeGap <= 24,
      qPrintable(QString{"Title-to-scope gap is %1 px"}.arg(titleToScopeGap)));
  const auto scopeToConfigurationGap = gap(scope, configuration);
  QVERIFY2(scopeToConfigurationGap >= 0 && scopeToConfigurationGap <= 24,
           qPrintable(QString{"Scope-to-configuration gap is %1 px"}.arg(
               scopeToConfigurationGap)));
  QVERIFY2(configuration->height() <= configuration->sizeHint().height() + 8,
           qPrintable(QString{"Configuration expanded to %1 px (hint %2 px)"}
                          .arg(configuration->height())
                          .arg(configuration->sizeHint().height())));
  const auto configurationToStatusGap = gap(configuration, status);
  QVERIFY2(configurationToStatusGap >= 0 && configurationToStatusGap <= 24,
           qPrintable(QString{"Configuration-to-status gap is %1 px"}.arg(
               configurationToStatusGap)));
  const auto statusToSaveGap = gap(status, saveActions);
  QVERIFY2(
      statusToSaveGap >= 0 && statusToSaveGap <= 32,
      qPrintable(QString{"Status-to-save gap is %1 px"}.arg(statusToSaveGap)));
  const auto saveToUnsavedRunsGap = gap(saveActions, unsavedRuns);
  QVERIFY2(saveToUnsavedRunsGap >= 0 && saveToUnsavedRunsGap <= 32,
           qPrintable(QString{"Save-to-unsaved-runs gap is %1 px"}.arg(
               saveToUnsavedRunsGap)));
}

void MainWindowTest::strategyPrimaryActionMeetsContrastTargetsInsideAppShell() {
  bte::app::MainWindow window;
  window.resize(1440, 900);
  auto *tabs = window.findChild<QTabWidget *>("mainTabWidget");
  auto *useInBacktest =
      window.findChild<QPushButton *>("pythonStrategyUseInBacktestButton");
  QVERIFY(tabs != nullptr);
  QVERIFY(useInBacktest != nullptr);
  tabs->setCurrentIndex(0);
  useInBacktest->setEnabled(true);

  window.show();
  QVERIFY(QTest::qWaitForWindowExposed(&window));
  QCoreApplication::processEvents();

  const auto capture = [useInBacktest] {
    return useInBacktest->grab().toImage().convertToFormat(
        QImage::Format_RGB32);
  };
  const auto normalImage = capture();
  QVERIFY(!normalImage.isNull());
  const auto normalContrast = bte::test::contrast::ratio(
      bte::test::contrast::brightestInteriorColor(normalImage),
      bte::test::contrast::dominantInteriorColor(normalImage));
  QVERIFY2(normalContrast >= 4.5,
           qPrintable(QString{"Strategy handoff text contrast is %1:1"}.arg(
               normalContrast)));

  QTest::mouseMove(useInBacktest, useInBacktest->rect().center());
  QCoreApplication::processEvents();
  const auto hoverImage = capture();
  QVERIFY(!hoverImage.isNull());
  const auto hoverContrast = bte::test::contrast::ratio(
      bte::test::contrast::brightestInteriorColor(hoverImage),
      bte::test::contrast::dominantInteriorColor(hoverImage));
  QVERIFY2(
      hoverContrast >= 4.5,
      qPrintable(QString{"Hovered Strategy handoff text contrast is %1:1"}.arg(
          hoverContrast)));

  useInBacktest->setFocus(Qt::OtherFocusReason);
  QVERIFY(bte::test::waitUntil(
      [&] { return QApplication::focusWidget() == useInBacktest; }));
  QCoreApplication::processEvents();
  const auto focusImage = capture();
  QVERIFY(!focusImage.isNull());
  const auto fillColor = bte::test::contrast::dominantInteriorColor(focusImage);
  const auto focusBorderColor =
      bte::test::contrast::mostContrastingVerticalEdgeColor(focusImage,
                                                            fillColor);
  const auto focusContrast =
      bte::test::contrast::ratio(focusBorderColor, fillColor);
  QVERIFY2(focusContrast >= 3.0,
           qPrintable(QString{"Strategy handoff focus contrast is %1:1"}.arg(
               focusContrast)));
}

void MainWindowTest::exposesOnlyApprovedApplicationPages() {
  const bte::app::MainWindow window;

  const auto *tabs = window.findChild<QTabWidget *>("mainTabWidget");
  QVERIFY(tabs != nullptr);
  const auto expectedTabs = std::array{
      QString{"Script"},  QString{"Backtest"}, QString{"Trading"},
      QString{"Results"}, QString{"Replay"},   QString{"Market Monitor"}};

  QCOMPARE(tabs->count(), static_cast<int>(expectedTabs.size()));
  for (auto index = 0; index < tabs->count(); ++index) {
    QCOMPARE(tabs->tabText(index),
             expectedTabs.at(static_cast<std::size_t>(index)));
  }
}

void MainWindowTest::tradingPageExposesStartAndPlaybackControls() {
  const bte::app::MainWindow window;
  const auto *tabs = window.findChild<QTabWidget *>("mainTabWidget");
  QVERIFY(tabs != nullptr);
  auto *tradingTab =
      window.findChild<bte::frontend::TradingTab *>("tradingTab");
  QVERIFY(tradingTab != nullptr);
  QVERIFY(tabs->indexOf(tradingTab) >= 0);
  const auto *title = tradingTab->findChild<QLabel *>("tradingPageTitle");
  QVERIFY(title != nullptr);
  QCOMPARE(title->text(), QString{"Simulated Trading"});
  auto *tradingSymbol =
      tradingTab->findChild<QComboBox *>("tradingSymbolCombo");
  auto *backtestSymbol = window.findChild<QComboBox *>("backtestSymbolCombo");
  QVERIFY(tradingSymbol != nullptr);
  QVERIFY(backtestSymbol != nullptr);
  QCOMPARE(tradingSymbol->model(), backtestSymbol->model());
  backtestSymbol->addItem("TEST_TRADING_SYMBOL");
  QVERIFY(tradingSymbol->findText("TEST_TRADING_SYMBOL") >= 0);
  QVERIFY(tradingTab->findChild<QDateEdit *>("tradingStartDateEdit") !=
          nullptr);
  QVERIFY(tradingTab->findChild<QPushButton *>("tradingSelectDateButton") !=
          nullptr);
  QVERIFY(tradingTab->findChild<QPushButton *>("tradingRandomDayButton") !=
          nullptr);
  QVERIFY(tradingTab->findChild<QPushButton *>("tradingSessionsButton") !=
          nullptr);
  QVERIFY(tradingTab->findChild<QPushButton *>("tradingNewSessionButton") !=
          nullptr);
  QVERIFY(tradingTab->findChild<QPushButton *>("tradingSaveSessionButton") !=
          nullptr);
  QVERIFY(tradingTab->findChild<QPushButton *>("tradingDiscardSessionButton") !=
          nullptr);
  QVERIFY(tradingTab->findChild<QPushButton *>("tradingRevealDateButton") !=
          nullptr);
  QVERIFY(tradingTab->findChild<QPushButton *>("tradingEndSessionButton") !=
          nullptr);
  const auto *indicators =
      tradingTab->findChild<QToolButton *>("tradingIndicatorsButton");
  QVERIFY(indicators != nullptr);
  QVERIFY(indicators->menu() != nullptr);
  const auto indicatorActions = indicators->menu()->actions();
  QCOMPARE(indicatorActions.size(), 7);
  QVERIFY(
      std::all_of(indicatorActions.begin(), indicatorActions.end(),
                  [](const auto *action) { return action->isCheckable(); }));
  QVERIFY(tradingTab->findChild<QDoubleSpinBox *>("tradingCapitalSpinBox") !=
          nullptr);
  QVERIFY(tradingTab->findChild<QSpinBox *>("tradingQuantitySpinBox") !=
          nullptr);
  QVERIFY(tradingTab->findChild<QComboBox *>("tradingSizeModeCombo") !=
          nullptr);
  QVERIFY(tradingTab->findChild<QDoubleSpinBox *>(
              "tradingCashPercentSpinBox") != nullptr);
  QVERIFY(tradingTab->findChild<QPushButton *>("tradingBuyButton") != nullptr);
  QVERIFY(tradingTab->findChild<QPushButton *>("tradingCloseButton") !=
          nullptr);
  QVERIFY(tradingTab->findChild<QPushButton *>("tradingCancelOrderButton") !=
          nullptr);
  QVERIFY(tradingTab->findChild<QDoubleSpinBox *>("tradingStopLossSpinBox") !=
          nullptr);
  QVERIFY(tradingTab->findChild<QDoubleSpinBox *>("tradingTakeProfitSpinBox") !=
          nullptr);
  QVERIFY(tradingTab->findChild<QPushButton *>("tradingSetProtectionButton") !=
          nullptr);
  QVERIFY(tradingTab->findChild<QLabel *>("tradingAccountSummary") != nullptr);
  QVERIFY(tradingTab->findChild<QTabWidget *>("tradingHistoryTabs") != nullptr);
  QVERIFY(tradingTab->findChild<QTableWidget *>("tradingOrdersTable") !=
          nullptr);
  QVERIFY(tradingTab->findChild<QTableWidget *>("tradingFillsTable") !=
          nullptr);
  QVERIFY(tradingTab->findChild<QTableWidget *>("tradingClosedTradesTable") !=
          nullptr);
  QVERIFY(tradingTab->findChild<QTableWidget *>("tradingEquityCurveTable") !=
          nullptr);
  const auto *play = tradingTab->findChild<QPushButton *>("tradingPlayButton");
  const auto *step = tradingTab->findChild<QPushButton *>("tradingStepButton");
  QVERIFY(play != nullptr);
  QVERIFY(step != nullptr);
  QVERIFY(!play->isEnabled());
  QVERIFY(!step->isEnabled());
}

void MainWindowTest::tradingStartsAtSelectedBarAndRevealsOneBarPerStep() {
  QTemporaryDir storage;
  QVERIFY(storage.isValid());
  const auto root = std::filesystem::path{storage.path().toStdString()};
  QVERIFY(std::filesystem::create_directories(root / "Source"));
  {
    std::ofstream source{root / "Source" / "SYN.csv"};
    source << "symbol,ts,open,high,low,close,volume,schemaName\n"
              "SYN,2024-01-01 00:00:00+00:00,10,11,9,10,100,ohlcv-1h\n"
              "SYN,2024-01-01 01:00:00+00:00,10,11,9,10,100,ohlcv-1h\n"
              "SYN,2024-01-02 00:00:00+00:00,10,11,9,10,100,ohlcv-1h\n"
              "SYN,2024-01-02 01:00:00+00:00,10,11,9,10,100,ohlcv-1h\n"
              "SYN,2024-01-02 02:00:00+00:00,10,11,9,10,100,ohlcv-1h\n";
    QVERIFY(source.good());
  }
  const auto snapshot = bte::data::buildReleaseSnapshot({
      .sourceDirectory = root / "Source",
      .storeDirectory = root / "Data",
      .symbols = {"SYN"},
      .rowsPerSegment = 2,
      .calendarHash = std::string(64, 'a'),
      .splitManifestHash = std::string(64, 'b'),
  });
  QVERIFY(snapshot.ok());
  QComboBox symbols;
  symbols.addItem("SYN");
  bte::frontend::TradingTab tab{root / "Results", root / "Data",
                                snapshot.value().snapshotId};
  tab.setSymbolModel(symbols.model());
  tab.setSelectedSymbol("SYN");
  auto *indicators = tab.findChild<QToolButton *>("tradingIndicatorsButton");
  QVERIFY(indicators && indicators->menu());
  auto *rsiPreference = indicators->menu()->actions().at(5);
  QVERIFY(!rsiPreference->isEnabled());
  rsiPreference->setChecked(true);
  QVERIFY(!rsiPreference->isChecked());
  auto *idleChart =
      tab.findChild<bte::frontend::QtChartsCandlestickView *>("tradingChart");
  QVERIFY(idleChart != nullptr);
  emit idleChart->protectionPriceDropped(true, 9.0);
  auto *date = tab.findChild<QDateEdit *>("tradingStartDateEdit");
  auto *start = tab.findChild<QPushButton *>("tradingSelectDateButton");
  auto *step = tab.findChild<QPushButton *>("tradingStepButton");
  auto *chart =
      tab.findChild<bte::frontend::QtChartsCandlestickView *>("tradingChart");
  QVERIFY(date && start && step && chart);
  date->setDate(QDate{2024, 1, 2});
  start->click();
  QVERIFY(bte::test::waitUntil([step] { return step->isEnabled(); }));
  QCOMPARE(chart->candleCount(), 1U);
  step->click();
  QCOMPARE(chart->candleCount(), 2U);
  step->click();
  QCOMPARE(chart->candleCount(), 3U);
  QVERIFY(!step->isEnabled());
}

void MainWindowTest::tradingShowsProtectiveFillAndReopensBlindHistory() {
  QTemporaryDir storage;
  QVERIFY(storage.isValid());
  const auto root = std::filesystem::path{storage.path().toStdString()};
  const auto sourceDirectory = root / "Source";
  const auto dataStore = root / "Data";
  const auto resultStore = root / "Results";
  QVERIFY(std::filesystem::create_directories(sourceDirectory));
  {
    std::ofstream source{sourceDirectory / "SYN.csv"};
    source << "symbol,ts,open,high,low,close,volume,schemaName\n"
              "SYN,2024-01-01 00:00:00+00:00,100,101,99,100,1000,ohlcv-1h\n"
              "SYN,2024-01-01 01:00:00+00:00,100,101,99,100,1000,ohlcv-1h\n"
              "SYN,2024-01-01 02:00:00+00:00,100,101,94,99,1000,ohlcv-1h\n"
              "SYN,2024-01-01 03:00:00+00:00,99,100,98,99,1000,ohlcv-1h\n";
    for (int hour = 4; hour < 24; ++hour) {
      source << "SYN,2024-01-01 " << std::setw(2) << std::setfill('0') << hour
             << ":00:00+00:00,100,101,99,100,1000,ohlcv-1h\n";
    }
    QVERIFY(source.good());
  }
  const auto snapshot = bte::data::buildReleaseSnapshot({
      .sourceDirectory = sourceDirectory,
      .storeDirectory = dataStore,
      .symbols = {"SYN"},
      .rowsPerSegment = 2,
      .calendarHash = std::string(64, 'a'),
      .splitManifestHash = std::string(64, 'b'),
  });
  QVERIFY(snapshot.ok());
  {
    const auto oldResult = qgetenv("BTE_RESULT_STORE");
    const auto oldData = qgetenv("BTE_DATA_STORE");
    const auto oldSnapshot = qgetenv("BTE_DATA_SNAPSHOT_ID");
    const bool hadResult = qEnvironmentVariableIsSet("BTE_RESULT_STORE");
    const bool hadData = qEnvironmentVariableIsSet("BTE_DATA_STORE");
    const bool hadSnapshot = qEnvironmentVariableIsSet("BTE_DATA_SNAPSHOT_ID");
    const auto restore = qScopeGuard([&] {
      const auto reset = [](const char *name, bool hadValue,
                            const QByteArray &value) {
        if (hadValue) {
          qputenv(name, value);
        } else {
          qunsetenv(name);
        }
      };
      reset("BTE_RESULT_STORE", hadResult, oldResult);
      reset("BTE_DATA_STORE", hadData, oldData);
      reset("BTE_DATA_SNAPSHOT_ID", hadSnapshot, oldSnapshot);
    });
    qputenv("BTE_RESULT_STORE",
            QByteArray::fromStdString((root / "WindowResults").string()));
    qputenv("BTE_DATA_STORE", QByteArray::fromStdString(dataStore.string()));
    qputenv("BTE_DATA_SNAPSHOT_ID",
            QByteArray::fromStdString(snapshot.value().snapshotId));
    bte::app::MainWindow window;
    auto *trading = window.findChild<bte::frontend::TradingTab *>("tradingTab");
    auto *sharedSymbols = window.findChild<QComboBox *>("backtestSymbolCombo");
    QVERIFY(trading && sharedSymbols);
    if (sharedSymbols->findText("SYN") < 0) {
      sharedSymbols->addItem("SYN");
    }
    sharedSymbols->setCurrentText("SYN");
    auto *windowStart =
        trading->findChild<QPushButton *>("tradingRandomDayButton");
    auto *windowStep = trading->findChild<QPushButton *>("tradingStepButton");
    QVERIFY(windowStart && windowStep);
    window.show();
    windowStart->click();
    QVERIFY(
        bte::test::waitUntil([windowStep] { return windowStep->isEnabled(); }));
    const auto chooseClose = [&window](const QString &choice) {
      QTimer::singleShot(0, &window, [choice] {
        auto *dialog =
            qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        if (dialog == nullptr) {
          return;
        }
        for (auto *candidate : dialog->buttons()) {
          if (candidate->text() == choice) {
            candidate->click();
            return;
          }
        }
        dialog->reject();
      });
      return window.close();
    };
    QVERIFY(!chooseClose("Keep Editing"));
    QVERIFY(window.isVisible());
    QVERIFY(windowStep->isEnabled());
    QVERIFY(chooseClose("End and Discard"));
    QVERIFY(!window.isVisible());
  }
  QComboBox symbols;
  bte::frontend::TradingTab tradingTab{resultStore, dataStore,
                                       snapshot.value().snapshotId};
  const auto slot = std::make_shared<bte::frontend::ExecutionSlot>();
  tradingTab.setExecutionSlot(slot);
  QVERIFY(!slot->tryAcquire(nullptr));
  QVERIFY(slot->tryAcquire(&symbols));
  tradingTab.setSymbolModel(symbols.model());
  const auto button = [&tradingTab](const char *name) {
    return tradingTab.findChild<QPushButton *>(name);
  };
  auto *start = button("tradingRandomDayButton");
  auto *step = button("tradingStepButton");
  auto *buy = button("tradingBuyButton");
  auto *close = button("tradingCloseButton");
  auto *protect = button("tradingSetProtectionButton");
  auto *end = button("tradingEndSessionButton");
  auto *save = button("tradingSaveSessionButton");
  auto *stop = tradingTab.findChild<QDoubleSpinBox *>("tradingStopLossSpinBox");
  auto *target =
      tradingTab.findChild<QDoubleSpinBox *>("tradingTakeProfitSpinBox");
  auto *orders = tradingTab.findChild<QTableWidget *>("tradingOrdersTable");
  auto *status = tradingTab.findChild<QLabel *>("tradingStatusLabel");
  auto *summary = tradingTab.findChild<QLabel *>("tradingAccountSummary");
  QVERIFY(start && step && buy && close && protect && end && save && stop &&
          target && orders && status && summary);
  QVERIFY(!start->isEnabled());
  QVERIFY(status->text().startsWith("Waiting for verified snapshot symbols"));
  symbols.addItem("SYN");
  tradingTab.setSelectedSymbol("SYN");
  QVERIFY(start->isEnabled());
  QCOMPARE(status->text(), QString{"Choose a symbol and start date."});
  symbols.removeItem(0);
  QVERIFY(!start->isEnabled());
  QVERIFY(status->text().startsWith("Waiting for verified snapshot symbols"));
  symbols.addItem("SYN");
  tradingTab.setSelectedSymbol("SYN");
  QVERIFY(start->isEnabled());
  tradingTab.openSavedSession({});
  QCOMPARE(status->text(), QString{"Choose a symbol and start date."});
  {
    auto *pool = QThreadPool::globalInstance();
    const auto oldMaximum = pool->maxThreadCount();
    pool->setMaxThreadCount(1);
    QSemaphore started;
    QSemaphore resume;
    auto blocker = QtConcurrent::run([&] {
      started.release();
      resume.acquire();
    });
    const auto cleanup = qScopeGuard([&] {
      resume.release();
      blocker.waitForFinished();
      pool->setMaxThreadCount(oldMaximum);
    });
    QVERIFY(started.tryAcquire(1, 5000));
    start->click();
    tradingTab.openSavedSession("00000000000000000000000000000000");
    QCOMPARE(status->text(),
             QString{"Wait for the session to finish loading."});
  }
  QVERIFY(bte::test::waitUntil(
      [status] { return status->text().startsWith("Another Backtest"); }));
  QVERIFY(!step->isEnabled());
  slot->release(&symbols);
  start->click();
  QVERIFY(bte::test::waitUntil([step] { return step->isEnabled(); }));
  QVERIFY(status->text().startsWith("Blind practice"));
  QVERIFY(!status->text().contains("2024"));
  symbols.addItem("OTHER");
  QVERIFY(!start->isEnabled());
  tradingTab.setSelectedSymbol("OTHER");
  QCOMPARE(
      tradingTab.findChild<QComboBox *>("tradingSymbolCombo")->currentText(),
      QString{"SYN"});
  buy->click();
  QCOMPARE(orders->rowCount(), 1);
  emit buy->clicked();
  emit close->clicked();
  QCOMPARE(orders->rowCount(), 1);
  step->click();
  QVERIFY(close->isEnabled());
  QCOMPARE(orders->item(0, 4)->text(), QString{"Filled"});
  stop->setValue(99.3);
  target->setValue(100.7);
  protect->click();
  QVERIFY(status->text().startsWith("Protection accepted"));
  stop->setValue(101.0);
  protect->click();
  QVERIFY(status->text().startsWith("Protection rejected"));
  QCOMPARE(stop->value(), 99.3);

  tradingTab.resize(1250, 850);
  tradingTab.show();
  QCoreApplication::processEvents();
  auto *price = tradingTab.findChild<QChartView *>("replayChartView");
  QVERIFY(price != nullptr);
  const auto dragProtection = [price](const char *id, double targetPrice) {
    auto *line = price->chart()->findChild<QLineSeries *>(id);
    QVERIFY(line != nullptr);
    QCOMPARE(line->count(), 2);
    const auto &points = line->points();
    const auto center = (points.front() + points.back()) / 2.0;
    const auto mapped = price->chart()->mapToPosition(center, line);
    const auto source = price->mapFromScene(price->chart()->mapToScene(mapped));
    const auto dropped =
        price->chart()->mapToPosition(QPointF{center.x(), targetPrice}, line);
    const auto destination =
        price->mapFromScene(price->chart()->mapToScene(dropped));
    QTest::mousePress(price->viewport(), Qt::LeftButton, {}, source);
    QTest::mouseMove(price->viewport(), destination);
    QTest::mouseRelease(price->viewport(), Qt::LeftButton, {}, destination);
  };
  dragProtection("tradingStopLossLine", 99.5);
  QVERIFY(stop->value() > 99.3 && stop->value() < 100.0);
  dragProtection("tradingTakeProfitLine", 100.5);
  QVERIFY(target->value() < 100.7 && target->value() > 100.0);
  const auto acceptedStop = stop->value();
  const auto acceptedTarget = target->value();
  dragProtection("tradingStopLossLine", 100.2);
  QVERIFY(status->text().startsWith("Protection edit rejected"));
  QCOMPARE(stop->value(), acceptedStop);
  QCOMPARE(target->value(), acceptedTarget);
  auto *remove = button("tradingRemoveProtectionButton");
  QVERIFY(remove && remove->isEnabled());
  remove->click();
  QCOMPARE(status->text(), QString{"Protection removed."});
  QCOMPARE(stop->value(), 0.0);
  QCOMPARE(target->value(), 0.0);
  stop->setValue(acceptedStop);
  target->setValue(acceptedTarget);
  protect->click();
  QVERIFY(status->text().startsWith("Protection accepted"));
  QCOMPARE(tradingTab.findChild<QPushButton *>("tradingPlayButton")->text(),
           QString{"Play"});
  close->click();
  auto *tradingChart =
      tradingTab.findChild<bte::frontend::QtChartsCandlestickView *>(
          "tradingChart");
  QVERIFY(tradingChart != nullptr);
  emit tradingChart->protectionPriceDropped(true, 98.0);
  QCOMPARE(stop->value(), acceptedStop);
  step->click();
  QCOMPARE(orders->rowCount(), 2);
  QCOMPARE(orders->item(1, 4)->text(), QString{"Canceled"});
  QCOMPARE(orders->item(1, 5)->text(),
           QString{"Protective exit took priority"});
  QVERIFY(orders->item(1, 0)->text().startsWith("Day 0"));
  QVERIFY(summary->text().contains("Position: 0 shares"));

  end->click();
  QVERIFY(save->isEnabled());
  bte::results::testing::failNext(
      bte::results::testing::FailurePoint::draftPromotionMove);
  save->click();
  bte::results::testing::clearFailure();
  QVERIFY(status->text().startsWith("Unable to save session"));
  QVERIFY(save->isEnabled());
  save->click();
  QCOMPARE(status->text(), QString{"Session saved to Results."});
  const auto sessions =
      bte::bindings::listTradingSessions(resultStore, dataStore);
  QVERIFY(sessions.ok());
  QCOMPARE(sessions.value().size(), 1U);
  QCOMPARE(sessions.value().front().summary.runRangeStartUtcMillis, 0);
  QCOMPARE(sessions.value().front().summary.runRangeEndUtcMillis, 0);
  QVERIFY(!sessions.value().front().isDraft);
  const auto resultId =
      QString::fromStdString(sessions.value().front().summary.resultId);
  {
    bte::frontend::ResultsTab results{resultStore, dataStore};
    auto *table = results.findChild<QTableView *>("resultsTable");
    auto *view = results.findChild<QPushButton *>("resultsViewDetailsButton");
    auto *open = results.findChild<QPushButton *>("resultsOpenReplayButton");
    auto *details =
        results.findChild<QPlainTextEdit *>("resultsDetailsTextEdit");
    QVERIFY(table && view && open && details);
    QVERIFY(bte::test::waitUntil(
        [table] { return table->model()->rowCount() == 1; }));
    table->selectRow(0);
    QVERIFY(view->isEnabled() && open->isEnabled());
    view->click();
    QVERIFY(details->toPlainText().contains("protected read-only review"));
    QSignalSpy protectedReview{&results,
                               &bte::frontend::ResultsTab::openTradingSession};
    QSignalSpy genericReview{&results,
                             &bte::frontend::ResultsTab::openResultInReplay};
    open->click();
    QCOMPARE(protectedReview.count(), 1);
    QCOMPARE(protectedReview.first().first().toString(), resultId);
    QVERIFY(genericReview.isEmpty());
  }
  const auto genericReplay = bte::bindings::ResultReplay::open(
      resultStore, dataStore, resultId.toStdString(),
      bte::bindings::ResultReplayTimeframe::hourly);
  QVERIFY(!genericReplay.ok());
  QCOMPARE(genericReplay.error().code, bte::core::ErrorCode::schemaMismatch);
  QVERIFY(genericReplay.error().message.find("protected session review") !=
          std::string::npos);
  const auto revealKey = QString{"Trading/RevealDate/"} + resultId;
  QSettings{}.remove(revealKey);
  QString savedType;
  QString availability;
  QTimer::singleShot(0, &tradingTab, [&] {
    auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
    if (dialog == nullptr) {
      return;
    }
    auto *table = dialog->findChild<QTableWidget *>("tradingSessionsTable");
    if (table != nullptr && table->rowCount() == 1) {
      savedType = table->item(0, 2)->text();
      availability = table->item(0, 3)->text();
      table->cellDoubleClicked(0, 0);
    }
    if (dialog->isVisible()) {
      dialog->reject();
    }
  });
  button("tradingSessionsButton")->click();
  QCOMPARE(savedType, QString{"Saved"});
  QCOMPARE(availability, QString{"Available"});
  QCOMPARE(status->text(),
           QString{"Blind session review · Read only · Dates are hidden"});
  auto *reveal = button("tradingRevealDateButton");
  QVERIFY(reveal->isEnabled());
  QVERIFY(!buy->isEnabled());
  for (int row = 0; row < orders->rowCount(); ++row) {
    QVERIFY(orders->item(row, 0)->text().startsWith("Day 0"));
  }
  const auto answerReveal = [&tradingTab,
                             reveal](QMessageBox::StandardButton choice) {
    QTimer::singleShot(0, &tradingTab, [choice] {
      auto *dialog =
          qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
      if (dialog != nullptr) {
        dialog->button(choice)->click();
      }
    });
    reveal->click();
  };
  answerReveal(QMessageBox::Cancel);
  QVERIFY(!QSettings{}.value(revealKey).toBool());
  QVERIFY(orders->item(0, 0)->text().startsWith("Day 0"));
  answerReveal(QMessageBox::Yes);
  QVERIFY(QSettings{}.value(revealKey).toBool());
  QCOMPARE(status->text(),
           QString{"Blind session review · Read only · Date revealed"});
  tradingTab.openSavedSession(resultId);
  QVERIFY(orders->item(0, 0)->text().startsWith("2024-01-01"));
  QSettings{}.remove(revealKey);

  button("tradingNewSessionButton")->click();
  auto *selectedDate = button("tradingSelectDateButton");
  auto *date = tradingTab.findChild<QDateEdit *>("tradingStartDateEdit");
  auto *mode = tradingTab.findChild<QComboBox *>("tradingSizeModeCombo");
  auto *quantity = tradingTab.findChild<QSpinBox *>("tradingQuantitySpinBox");
  auto *percent =
      tradingTab.findChild<QDoubleSpinBox *>("tradingCashPercentSpinBox");
  auto *cancel = button("tradingCancelOrderButton");
  auto *discard = button("tradingDiscardSessionButton");
  QVERIFY(selectedDate && date && mode && quantity && percent && cancel &&
          discard);
  QCOMPARE(orders->rowCount(), 0);
  date->setDate(QDate{2024, 1, 2});
  selectedDate->click();
  QVERIFY(bte::test::waitUntil(
      [status] { return status->text().startsWith("No eligible start"); }));
  QVERIFY(!step->isEnabled());

  date->setDate(QDate{2024, 1, 1});
  tradingTab.setSelectedSymbol("OTHER");
  selectedDate->click();
  QVERIFY(bte::test::waitUntil(
      [status] { return status->text().startsWith("Unable to load"); }));
  QVERIFY(!step->isEnabled());
  tradingTab.setSelectedSymbol("SYN");
  selectedDate->click();
  QVERIFY(bte::test::waitUntil([step] { return step->isEnabled(); }));
  QVERIFY(status->text().contains("2024-01-01T00:00:00Z"));
  QVERIFY(quantity->isEnabled());
  QTest::keyClick(mode, Qt::Key_Down);
  QCOMPARE(mode->currentIndex(), 1);
  QVERIFY(percent->isVisible());
  QVERIFY(percent->isEnabled());
  QVERIFY(!quantity->isEnabled());
  QTest::keyClick(mode, Qt::Key_Up);
  QCOMPARE(mode->currentIndex(), 0);
  QVERIFY(quantity->isEnabled());
  QVERIFY(!percent->isEnabled());
  QTest::keyClick(mode, Qt::Key_Down);
  percent->setValue(20.0);
  buy->click();
  QCOMPARE(orders->item(0, 4)->text(), QString{"Working"});
  QVERIFY(!percent->isEnabled());
  QVERIFY(cancel->isEnabled());
  cancel->click();
  QCOMPARE(orders->item(0, 4)->text(), QString{"Canceled"});
  emit cancel->clicked();
  QCOMPARE(orders->item(0, 4)->text(), QString{"Canceled"});
  step->click();
  QVERIFY(summary->text().contains("Position: 0 shares"));

  auto *play = button("tradingPlayButton");
  auto *speed = tradingTab.findChild<QComboBox *>("tradingSpeedCombo");
  auto *indicatorButton =
      tradingTab.findChild<QToolButton *>("tradingIndicatorsButton");
  QVERIFY(play && speed && indicatorButton && indicatorButton->menu());
  const auto actions = indicatorButton->menu()->actions();
  QCOMPARE(actions.size(), 7);
  for (auto *action : actions) {
    QVERIFY(action->isEnabled());
    action->setChecked(true);
    QVERIFY(action->isChecked());
  }
  auto *rsi = tradingTab.findChild<QWidget *>("tradingIndicatorPaneRSI");
  QVERIFY(rsi != nullptr);
  speed->setCurrentIndex(2);
  play->click();
  QCOMPARE(play->text(), QString{"Pause"});
  speed->setCurrentIndex(1);
  const auto beforePlayback = status->text();
  QVERIFY(bte::test::waitUntil(
      [status, beforePlayback] { return status->text() != beforePlayback; }));
  actions.at(5)->setChecked(false);
  QCOMPARE(play->text(), QString{"Play"});
  QVERIFY(tradingTab.findChild<QWidget *>("tradingIndicatorPaneRSI") ==
          nullptr);
  actions.at(5)->setChecked(true);
  for (int bar = 0;
       bar < 24 && !status->text().contains("2024-01-01T20:00:00Z") &&
       step->isEnabled();
       ++bar) {
    step->click();
  }
  QVERIFY(status->text().contains("2024-01-01T20:00:00Z"));
  for (auto *action : actions) {
    action->setChecked(false);
    action->setChecked(true);
    QVERIFY(action->isChecked());
    action->setChecked(false);
  }
  actions.at(5)->setChecked(true);
  buy->click();
  QCOMPARE(orders->rowCount(), 2);
  QCOMPARE(orders->item(1, 4)->text(), QString{"Working"});
  end->click();
  QCOMPARE(orders->item(1, 4)->text(), QString{"Canceled"});
  QCOMPARE(orders->item(1, 5)->text(),
           QString{"Session ended before execution"});
  QVERIFY(discard->isEnabled());
  bte::results::testing::failNext(
      bte::results::testing::FailurePoint::draftDiscardRemoval);
  discard->click();
  bte::results::testing::clearFailure();
  QVERIFY(status->text().startsWith("Unable to discard session"));
  QVERIFY(discard->isEnabled());
  discard->click();
  QCOMPARE(status->text(), QString{"Session discarded."});
  const auto remaining =
      bte::bindings::listTradingSessions(resultStore, dataStore);
  QVERIFY(remaining.ok());
  QCOMPARE(remaining.value().size(), 1U);
  QCOMPARE(remaining.value().front().summary.resultId,
           sessions.value().front().summary.resultId);

  const auto chooseShutdown = [&tradingTab](const QString &choice) {
    QTimer::singleShot(0, &tradingTab, [choice] {
      auto *dialog =
          qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
      if (dialog == nullptr) {
        return;
      }
      for (auto *candidate : dialog->buttons()) {
        if (candidate->text() == choice) {
          candidate->click();
          return;
        }
      }
      dialog->reject();
    });
    return tradingTab.prepareForShutdown();
  };
  button("tradingNewSessionButton")->click();
  selectedDate->click();
  QVERIFY(bte::test::waitUntil([step] { return step->isEnabled(); }));
  QVERIFY(actions.at(5)->isChecked());
  QVERIFY(tradingTab.findChild<QWidget *>("tradingIndicatorPaneRSI") !=
          nullptr);
  actions.at(5)->setChecked(false);
  tradingTab.openSavedSession(resultId);
  QVERIFY(status->text().startsWith("End the current session"));
  QVERIFY(step->isEnabled());
  QVERIFY(!chooseShutdown("Keep Editing"));
  QVERIFY(step->isEnabled());
  QVERIFY(!chooseShutdown("Dismiss"));
  QVERIFY(step->isEnabled());
  QVERIFY(!slot->tryAcquire(&symbols));
  QVERIFY(chooseShutdown("End and Save"));
  QVERIFY(tradingTab.prepareForShutdown());
  const auto afterShutdown =
      bte::bindings::listTradingSessions(resultStore, dataStore);
  QVERIFY(afterShutdown.ok());
  QCOMPARE(afterShutdown.value().size(), 2U);
  QVERIFY(std::ranges::none_of(
      afterShutdown.value(), [](const auto &entry) { return entry.isDraft; }));

  {
    const auto savedReview = bte::bindings::openTradingSession(
        resultStore, dataStore, resultId.toStdString());
    QVERIFY(savedReview.ok());
    const auto &spans =
        savedReview.value().opened.result.descriptor.dataSelection.spans;
    QVERIFY(!spans.empty());
    const auto segment =
        dataStore / "Segments" / (spans.front().segmentId + ".btedata");
    const auto hiddenSegment = root / "HiddenSegment.btedata";
    std::filesystem::rename(segment, hiddenSegment);
    bte::frontend::TradingTab unavailable{resultStore, dataStore,
                                          snapshot.value().snapshotId};
    auto *unavailableStatus =
        unavailable.findChild<QLabel *>("tradingStatusLabel");
    auto *sessionsButton =
        unavailable.findChild<QPushButton *>("tradingSessionsButton");
    QVERIFY(unavailableStatus && sessionsButton);
    QString unavailableLabel;
    bool remainedOpen = false;
    QTimer::singleShot(0, &unavailable, [&] {
      auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
      if (dialog == nullptr) {
        return;
      }
      auto *table = dialog->findChild<QTableWidget *>("tradingSessionsTable");
      if (table != nullptr && table->rowCount() > 0) {
        unavailableLabel = table->item(0, 3)->text();
        table->cellDoubleClicked(0, 0);
        remainedOpen = dialog->isVisible();
      }
      dialog->reject();
    });
    sessionsButton->click();
    std::filesystem::rename(hiddenSegment, segment);
    QCOMPARE(unavailableLabel, QString{"Unavailable"});
    QVERIFY(remainedOpen);
    QVERIFY(unavailableStatus->text().startsWith("Unable to open session"));
  }

  {
    const auto sourceReview = bte::bindings::openTradingSession(
        resultStore, dataStore, resultId.toStdString());
    QVERIFY(sourceReview.ok());
    const auto statusStorePath = root / "StatusCases";
    auto statusStore =
        bte::results::ResultStore::open(statusStorePath, dataStore);
    QVERIFY(statusStore.ok());
    using bte::results::RunStatus;
    using bte::results::TradingTerminalReason;
    using bte::results::TradingTerminalRecord;
    for (const auto &[runStatus, reason, label] :
         {std::tuple{RunStatus::failed, TradingTerminalReason::failed,
                     "Failed"},
          std::tuple{RunStatus::canceled, TradingTerminalReason::canceled,
                     "Canceled"},
          std::tuple{RunStatus::interrupted, TradingTerminalReason::interrupted,
                     "Interrupted"}}) {
      auto records = sourceReview.value().opened.result.tradingRecords;
      std::get<TradingTerminalRecord>(records.back().payload).reason = reason;
      auto writer = statusStore.value()->begin(
          sourceReview.value().opened.result.descriptor);
      QVERIFY(writer.ok());
      QVERIFY(writer.value()->appendTradingRecords("ledger", records).ok());
      QVERIFY(writer.value()->finalizeAndPromote(runStatus, {}, label).ok());
    }
    bte::frontend::TradingTab statusTab{statusStorePath, dataStore,
                                        snapshot.value().snapshotId};
    QStringList statuses;
    QTimer::singleShot(0, &statusTab, [&] {
      auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
      if (dialog == nullptr) {
        return;
      }
      auto *table = dialog->findChild<QTableWidget *>("tradingSessionsTable");
      if (table != nullptr) {
        for (int row = 0; row < table->rowCount(); ++row) {
          statuses.push_back(table->item(row, 1)->text());
        }
      }
      dialog->reject();
    });
    auto *sessionsButton =
        statusTab.findChild<QPushButton *>("tradingSessionsButton");
    QVERIFY(sessionsButton != nullptr);
    sessionsButton->click();
    QVERIFY(statuses.contains("Failed"));
    QVERIFY(statuses.contains("Canceled"));
    QVERIFY(statuses.contains("Interrupted"));
  }

  {
    bte::frontend::TradingTab failedAdvance{root / "AdvanceFailure", dataStore,
                                            snapshot.value().snapshotId};
    failedAdvance.setSymbolModel(symbols.model());
    failedAdvance.setSelectedSymbol("SYN");
    auto *startButton =
        failedAdvance.findChild<QPushButton *>("tradingSelectDateButton");
    auto *stepButton =
        failedAdvance.findChild<QPushButton *>("tradingStepButton");
    auto *buyButton =
        failedAdvance.findChild<QPushButton *>("tradingBuyButton");
    auto *failedStatus =
        failedAdvance.findChild<QLabel *>("tradingStatusLabel");
    auto *failedSummary =
        failedAdvance.findChild<QLabel *>("tradingAccountSummary");
    QVERIFY(startButton && stepButton && buyButton && failedStatus &&
            failedSummary);
    startButton->click();
    QVERIFY(
        bte::test::waitUntil([stepButton] { return stepButton->isEnabled(); }));
    buyButton->click();
    bte::results::testing::failNext(
        bte::results::testing::FailurePoint::recordTransaction);
    stepButton->click();
    const auto consumed = !bte::results::testing::failurePending();
    bte::results::testing::clearFailure();
    QVERIFY(consumed);
    QVERIFY(failedStatus->text().startsWith("Unable to advance session"));
    QVERIFY(failedSummary->text().contains("Recording failed."));
    QVERIFY(!stepButton->isEnabled());
    QVERIFY(!buyButton->isEnabled());
  }

  {
    bte::frontend::TradingTab unavailable{
        sourceDirectory / "SYN.csv", dataStore, snapshot.value().snapshotId};
    unavailable.setSymbolModel(symbols.model());
    unavailable.setSelectedSymbol("SYN");
    const auto unavailableSlot =
        std::make_shared<bte::frontend::ExecutionSlot>();
    unavailable.setExecutionSlot(unavailableSlot);
    auto *unavailableStatus =
        unavailable.findChild<QLabel *>("tradingStatusLabel");
    auto *unavailableStart =
        unavailable.findChild<QPushButton *>("tradingSelectDateButton");
    auto *unavailableSessions =
        unavailable.findChild<QPushButton *>("tradingSessionsButton");
    QVERIFY(unavailableStatus && unavailableStart && unavailableSessions);
    unavailableSessions->click();
    QVERIFY(unavailableStatus->text().startsWith("Unable to load sessions"));
    unavailableStart->click();
    QVERIFY(bte::test::waitUntil([unavailableStatus] {
      return unavailableStatus->text().startsWith("Unable to start session");
    }));
    QVERIFY(unavailableSlot->tryAcquire(&symbols));
    unavailableSlot->release(&symbols);
  }

  {
    bte::frontend::TradingTab shortTab{root / "Short", dataStore,
                                       snapshot.value().snapshotId};
    shortTab.setSymbolModel(symbols.model());
    shortTab.setSelectedSymbol("SYN");
    const auto find = [&shortTab](const char *name) {
      return shortTab.findChild<QPushButton *>(name);
    };
    auto *shortStart = find("tradingSelectDateButton");
    auto *shortStep = find("tradingStepButton");
    auto *sellShort = find("tradingSellShortButton");
    auto *shortClose = find("tradingCloseButton");
    auto *shortProtect = find("tradingSetProtectionButton");
    auto *shortSummary = shortTab.findChild<QLabel *>("tradingAccountSummary");
    auto *shortStop =
        shortTab.findChild<QDoubleSpinBox *>("tradingStopLossSpinBox");
    auto *shortTarget =
        shortTab.findChild<QDoubleSpinBox *>("tradingTakeProfitSpinBox");
    QVERIFY(shortStart && shortStep && sellShort && shortClose &&
            shortProtect && shortSummary && shortStop && shortTarget);
    shortStart->click();
    QVERIFY(
        bte::test::waitUntil([shortStep] { return shortStep->isEnabled(); }));
    QVERIFY(sellShort->isEnabled());
    sellShort->click();
    shortStep->click();
    QVERIFY(shortSummary->text().contains("Position: -1 shares"));
    QVERIFY(shortClose->isEnabled());
    shortTab.resize(1250, 850);
    shortTab.show();
    QCoreApplication::processEvents();
    shortStop->setValue(100.7);
    shortTarget->setValue(99.3);
    shortProtect->click();
    auto *shortChart = shortTab.findChild<QChartView *>("replayChartView");
    QVERIFY(shortChart != nullptr);
    auto *stopLine =
        shortChart->chart()->findChild<QLineSeries *>("tradingStopLossLine");
    QVERIFY(stopLine != nullptr);
    QCOMPARE(stopLine->count(), 2);
    const auto midpoint =
        (stopLine->points().front() + stopLine->points().back()) / 2.0;
    const auto from = shortChart->mapFromScene(shortChart->chart()->mapToScene(
        shortChart->chart()->mapToPosition(midpoint, stopLine)));
    const auto to = shortChart->mapFromScene(
        shortChart->chart()->mapToScene(shortChart->chart()->mapToPosition(
            QPointF{midpoint.x(), 100.5}, stopLine)));
    QTest::mousePress(shortChart->viewport(), Qt::LeftButton, {}, from);
    QTest::mouseMove(shortChart->viewport(), to);
    QTest::mouseRelease(shortChart->viewport(), Qt::LeftButton, {}, to);
    QVERIFY(shortStop->value() < 100.7 && shortStop->value() > 100.0);
    shortStop->setValue(110.0);
    shortTarget->setValue(90.0);
    shortProtect->click();
    QVERIFY(shortSummary->text().contains("Stop Loss: $110.00"));
    shortClose->click();
    shortStep->click();
    QVERIFY(shortSummary->text().contains("Position: 0 shares"));
    QVERIFY(sellShort->isEnabled());
    auto *closedTrades =
        shortTab.findChild<QTableWidget *>("tradingClosedTradesTable");
    QVERIFY(closedTrades != nullptr);
    QCOMPARE(closedTrades->rowCount(), 1);
    auto *shortMode = shortTab.findChild<QComboBox *>("tradingSizeModeCombo");
    auto *shortPercent =
        shortTab.findChild<QDoubleSpinBox *>("tradingCashPercentSpinBox");
    QVERIFY(shortMode && shortPercent);
    shortMode->setCurrentIndex(1);
    QVERIFY(shortPercent->isEnabled());
    shortPercent->setValue(2.0);
    sellShort->click();
    shortStep->click();
    QVERIFY(shortSummary->text().contains("Position: -"));
    shortClose->click();
    shortStep->click();
    QVERIFY(shortSummary->text().contains("Position: 0 shares"));
    QCOMPARE(closedTrades->rowCount(), 2);
    find("tradingEndSessionButton")->click();
    find("tradingSaveSessionButton")->click();
    const auto savedShort =
        bte::bindings::listTradingSessions(root / "Short", dataStore);
    QVERIFY(savedShort.ok());
    QCOMPARE(savedShort.value().size(), 1U);
    shortTab.openSavedSession(
        QString::fromStdString(savedShort.value().front().summary.resultId));
    QCOMPARE(closedTrades->rowCount(), 2);
  }

  struct CommandFailure final {
    const char *button;
    const char *message;
    bool position = false;
    bool workingOrder = false;
    bool protection = false;
  };
  const std::array commands{
      CommandFailure{"tradingBuyButton", "Buy rejected"},
      CommandFailure{"tradingSellShortButton", "Short sale rejected"},
      CommandFailure{"tradingCancelOrderButton", "Order cancellation failed",
                     false, true},
      CommandFailure{"tradingCloseButton", "Close rejected", true},
      CommandFailure{"tradingSetProtectionButton", "Protection rejected", true},
      CommandFailure{"tradingRemoveProtectionButton",
                     "Protection removal rejected", true, false, true},
      CommandFailure{"tradingEndSessionButton", "Unable to end session", false,
                     true},
  };
  for (const auto &command : commands) {
    bte::frontend::TradingTab live{root / command.button, dataStore,
                                   snapshot.value().snapshotId};
    live.setSymbolModel(symbols.model());
    live.setSelectedSymbol("SYN");
    const auto find = [&live](const char *name) {
      return live.findChild<QPushButton *>(name);
    };
    auto *liveStart = find("tradingSelectDateButton");
    auto *liveStep = find("tradingStepButton");
    auto *liveBuy = find("tradingBuyButton");
    auto *action = find(command.button);
    auto *liveStatus = live.findChild<QLabel *>("tradingStatusLabel");
    auto *liveAccount = live.findChild<QLabel *>("tradingAccountSummary");
    QVERIFY(liveStart && liveStep && liveBuy && action && liveStatus &&
            liveAccount);
    liveStart->click();
    QVERIFY(bte::test::waitUntil([liveStep] { return liveStep->isEnabled(); }));
    if (command.position || command.workingOrder) {
      liveBuy->click();
    }
    if (command.position) {
      liveStep->click();
      auto *liveStop =
          live.findChild<QDoubleSpinBox *>("tradingStopLossSpinBox");
      QVERIFY(liveStop != nullptr);
      liveStop->setValue(95.0);
      if (command.protection) {
        find("tradingSetProtectionButton")->click();
      }
    }
    QVERIFY2(action->isEnabled(), command.button);
    const auto previousAccount = liveAccount->text();
    bte::results::testing::failNext(
        bte::results::testing::FailurePoint::recordTransaction);
    action->click();
    bte::results::testing::clearFailure();
    QVERIFY2(liveStatus->text().startsWith(command.message),
             qPrintable(liveStatus->text()));
    QVERIFY2(!liveStep->isEnabled(), command.button);
    QVERIFY(liveAccount->text().startsWith(previousAccount));
    QVERIFY(liveAccount->text().contains("Recording failed."));
  }

  bte::frontend::TradingTab practice{
      {}, dataStore, snapshot.value().snapshotId};
  practice.setSymbolModel(symbols.model());
  const auto practiceSlot = std::make_shared<bte::frontend::ExecutionSlot>();
  practice.setExecutionSlot(practiceSlot);
  auto *symbol = practice.findChild<QComboBox *>("tradingSymbolCombo");
  auto *practiceStart =
      practice.findChild<QPushButton *>("tradingSelectDateButton");
  auto *practiceStep = practice.findChild<QPushButton *>("tradingStepButton");
  auto *practicePlay = practice.findChild<QPushButton *>("tradingPlayButton");
  auto *practiceSave =
      practice.findChild<QPushButton *>("tradingSaveSessionButton");
  auto *practiceStatus = practice.findChild<QLabel *>("tradingStatusLabel");
  QVERIFY(symbol && practiceStart && practiceStep && practicePlay &&
          practiceSave && practiceStatus);
  symbol->setEditText("");
  practiceStart->click();
  QVERIFY(practiceStatus->text().startsWith("Select a stock"));
  QVERIFY(!practiceStep->isEnabled());
  practice.setSelectedSymbol("OTHER");
  practice.setSelectedSymbol("SYN");
  practiceStart->click();
  QVERIFY(bte::test::waitUntil(
      [practiceStep] { return practiceStep->isEnabled(); }));
  practicePlay->click();
  QCOMPARE(practicePlay->text(), QString{"Pause"});
  practicePlay->click();
  QCOMPARE(practicePlay->text(), QString{"Play"});
  for (int bar = 0; bar < 24 && practiceStep->isEnabled(); ++bar) {
    practiceStep->click();
  }
  QVERIFY(!practiceStep->isEnabled());
  QVERIFY(!practiceSave->isEnabled());
  QVERIFY(practiceStatus->text().startsWith("Session reached the end"));
  QVERIFY(practiceSlot->tryAcquire(&symbols));
  practiceSlot->release(&symbols);

  const auto shutdownStore = root / "ShutdownFailure";
  bte::frontend::TradingTab shutdown{shutdownStore, dataStore,
                                     snapshot.value().snapshotId};
  shutdown.setSymbolModel(symbols.model());
  shutdown.setSelectedSymbol("SYN");
  auto *shutdownStart =
      shutdown.findChild<QPushButton *>("tradingSelectDateButton");
  auto *shutdownStep = shutdown.findChild<QPushButton *>("tradingStepButton");
  QVERIFY(shutdownStart && shutdownStep);
  shutdownStart->click();
  QVERIFY(bte::test::waitUntil(
      [shutdownStep] { return shutdownStep->isEnabled(); }));
  QString discardError;
  QTimer respond;
  QObject::connect(&respond, &QTimer::timeout, &shutdown, [&] {
    auto *dialog =
        qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
    if (dialog == nullptr) {
      return;
    }
    if (dialog->icon() == QMessageBox::Critical) {
      discardError = dialog->text();
    }
    for (auto *candidate : dialog->buttons()) {
      if (dialog->buttonRole(candidate) == QMessageBox::DestructiveRole) {
        candidate->click();
        return;
      }
    }
    dialog->accept();
  });
  respond.start(10);
  bte::results::testing::failNext(
      bte::results::testing::FailurePoint::draftDiscardRemoval);
  const auto firstClose = shutdown.prepareForShutdown();
  bte::results::testing::clearFailure();
  respond.stop();
  QVERIFY(!firstClose);
  QVERIFY2(discardError.contains("Unable to discard Result draft"),
           qPrintable(discardError));
  respond.start();
  QVERIFY(shutdown.prepareForShutdown());
  respond.stop();
  const auto empty =
      bte::bindings::listTradingSessions(shutdownStore, dataStore);
  QVERIFY(empty.ok());
  QVERIFY(empty.value().empty());

  using bte::results::testing::FailurePoint;
  for (const bool reviewDraft : {false, true}) {
    for (const bool saveDraft : {false, true}) {
      const auto name = QString{"Retry-%1-%2"}
                            .arg(reviewDraft ? "review" : "live")
                            .arg(saveDraft ? "save" : "discard");
      const auto storePath = root / name.toStdString();
      bte::frontend::TradingTab retry{storePath, dataStore,
                                      snapshot.value().snapshotId};
      retry.setSymbolModel(symbols.model());
      retry.setSelectedSymbol("SYN");
      const auto find = [&retry](const char *objectName) {
        return retry.findChild<QPushButton *>(objectName);
      };
      auto *startButton = find("tradingSelectDateButton");
      auto *stepButton = find("tradingStepButton");
      auto *endButton = find("tradingEndSessionButton");
      auto *action = find(saveDraft ? "tradingSaveSessionButton"
                                    : "tradingDiscardSessionButton");
      auto *retryStatus = retry.findChild<QLabel *>("tradingStatusLabel");
      QVERIFY(startButton && stepButton && endButton && action && retryStatus);
      startButton->click();
      QVERIFY(bte::test::waitUntil(
          [stepButton] { return stepButton->isEnabled(); }));
      endButton->click();
      const auto drafts =
          bte::bindings::listTradingSessions(storePath, dataStore);
      QVERIFY(drafts.ok());
      QCOMPARE(drafts.value().size(), 1U);
      if (reviewDraft) {
        retry.openSavedSession(
            QString::fromStdString(drafts.value().front().summary.resultId));
      }
      QVERIFY(action->isEnabled());
      bte::results::testing::failNext(saveDraft
                                          ? FailurePoint::draftPromotionMove
                                          : FailurePoint::draftDiscardRemoval);
      action->click();
      const auto consumed = !bte::results::testing::failurePending();
      bte::results::testing::clearFailure();
      QVERIFY(consumed);
      QVERIFY(retryStatus->text().startsWith(
          saveDraft ? "Unable to save session" : "Unable to discard session"));
      QVERIFY(action->isEnabled());
      action->click();
      QCOMPARE(retryStatus->text(), saveDraft
                                        ? QString{"Session saved to Results."}
                                        : QString{"Session discarded."});
    }
  }

  for (const auto failure :
       {FailurePoint::recordTransaction, FailurePoint::draftPromotionMove}) {
    const auto storePath =
        root / (failure == FailurePoint::recordTransaction ? "ShutdownEnd"
                                                           : "ShutdownSave");
    bte::frontend::TradingTab failing{storePath, dataStore,
                                      snapshot.value().snapshotId};
    failing.setSymbolModel(symbols.model());
    failing.setSelectedSymbol("SYN");
    auto *startButton =
        failing.findChild<QPushButton *>("tradingSelectDateButton");
    auto *stepButton = failing.findChild<QPushButton *>("tradingStepButton");
    QVERIFY(startButton && stepButton);
    startButton->click();
    QVERIFY(
        bte::test::waitUntil([stepButton] { return stepButton->isEnabled(); }));
    bool sawCriticalError = false;
    QTimer answerDialog;
    QObject::connect(&answerDialog, &QTimer::timeout, &failing, [&] {
      auto *dialog =
          qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
      if (dialog == nullptr) {
        return;
      }
      for (auto *candidate : dialog->buttons()) {
        if (candidate->text() == "End and Save" ||
            candidate->text() == "Close and Recover") {
          candidate->click();
          return;
        }
      }
      if (dialog->icon() == QMessageBox::Critical) {
        sawCriticalError = true;
        dialog->accept();
      }
    });
    answerDialog.start(10);
    bte::results::testing::failNext(failure);
    const auto firstAttempt = failing.prepareForShutdown();
    const auto consumed = !bte::results::testing::failurePending();
    bte::results::testing::clearFailure();
    QVERIFY(!firstAttempt);
    QVERIFY(consumed);
    QVERIFY(sawCriticalError);
    QVERIFY(failing.prepareForShutdown());
    answerDialog.stop();
  }
}

void MainWindowTest::tradingRecoversCommittedCheckpointAfterWriteFailure() {
  using bte::results::testing::FailurePoint;
  QTemporaryDir storage;
  QVERIFY(storage.isValid());
  const std::filesystem::path root{storage.path().toStdString()};
  QVERIFY(std::filesystem::create_directory(root / "Source"));
  {
    std::ofstream source{root / "Source" / "SYN.csv"};
    source << "symbol,ts,open,high,low,close,volume,schemaName\n"
              "SYN,2024-01-01 00:00:00+00:00,100,101,99,100,1000,ohlcv-1h\n"
              "SYN,2024-01-01 01:00:00+00:00,102,103,101,102,1000,ohlcv-1h\n";
    QVERIFY(source.good());
  }
  const auto snapshot = bte::data::buildReleaseSnapshot({
      .sourceDirectory = root / "Source",
      .storeDirectory = root / "Data",
      .symbols = {"SYN"},
      .rowsPerSegment = 2,
      .calendarHash = std::string(64, 'a'),
      .splitManifestHash = std::string(64, 'b'),
  });
  QVERIFY(snapshot.ok());
  QComboBox symbols;
  symbols.addItem("SYN");
  {
    bte::frontend::TradingTab live{root / "Results", root / "Data",
                                   snapshot.value().snapshotId};
    live.setSymbolModel(symbols.model());
    const auto slot = std::make_shared<bte::frontend::ExecutionSlot>();
    live.setExecutionSlot(slot);
    auto *start = live.findChild<QPushButton *>("tradingSelectDateButton");
    auto *step = live.findChild<QPushButton *>("tradingStepButton");
    auto *buy = live.findChild<QPushButton *>("tradingBuyButton");
    auto *status = live.findChild<QLabel *>("tradingStatusLabel");
    auto *account = live.findChild<QLabel *>("tradingAccountSummary");
    auto *equity = live.findChild<QTableWidget *>("tradingEquityCurveTable");
    QVERIFY(start && step && buy && status && account && equity);
    bte::results::testing::failNext(FailurePoint::schemaCreation);
    start->click();
    const auto failed = bte::test::waitUntil([status] {
      return status->text().startsWith("Unable to start session");
    });
    bte::results::testing::clearFailure();
    QVERIFY(failed);
    QVERIFY(!step->isEnabled());
    QVERIFY(slot->tryAcquire(&symbols));
    slot->release(&symbols);
    start->click();
    QVERIFY(bte::test::waitUntil([step] { return step->isEnabled(); }));
    QCOMPARE(equity->rowCount(), 1);
    buy->click();
    QVERIFY(!buy->isEnabled());
    bte::results::testing::failNext(FailurePoint::recordTransaction);
    step->click();
    bte::results::testing::clearFailure();
    QVERIFY(status->text().startsWith("Unable to advance session"));
    QVERIFY(!step->isEnabled());
    QCOMPARE(equity->rowCount(), 1);
    QVERIFY(account->text().contains("Position: 0 shares"));
    QVERIFY(account->text().contains("Cash: $10000.00"));
    QVERIFY(account->text().contains("Recording failed."));
    QTimer::singleShot(0, &live, [] {
      auto *dialog =
          qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
      if (dialog == nullptr) {
        return;
      }
      for (auto *button : dialog->buttons()) {
        if (button->text() == "Close and Recover") {
          button->click();
          return;
        }
      }
      dialog->reject();
    });
    QVERIFY(live.prepareForShutdown());
  }

  const auto sessions =
      bte::bindings::listTradingSessions(root / "Results", root / "Data");
  QVERIFY(sessions.ok());
  QCOMPARE(sessions.value().size(), 1U);
  const auto &draft = sessions.value().front();
  QVERIFY(draft.isDraft);
  QCOMPARE(draft.summary.status, bte::results::RunStatus::interrupted);
  const auto id = QString::fromStdString(draft.summary.resultId);
  bte::frontend::TradingTab review{root / "Results", root / "Data",
                                   snapshot.value().snapshotId};
  review.setSymbolModel(symbols.model());
  review.openSavedSession(id);
  auto *save = review.findChild<QPushButton *>("tradingSaveSessionButton");
  auto *discard =
      review.findChild<QPushButton *>("tradingDiscardSessionButton");
  auto *startOver = review.findChild<QPushButton *>("tradingNewSessionButton");
  auto *orders = review.findChild<QTableWidget *>("tradingOrdersTable");
  auto *fills = review.findChild<QTableWidget *>("tradingFillsTable");
  auto *status = review.findChild<QLabel *>("tradingStatusLabel");
  QVERIFY(save && discard && startOver && orders && fills && status);
  QCOMPARE(orders->rowCount(), 1);
  QCOMPARE(orders->item(0, 4)->text(), QString{"Working"});
  QCOMPARE(fills->rowCount(), 0);
  startOver->click();
  QVERIFY(status->text().startsWith("Save or discard the reviewed draft"));
  QVERIFY(save->isEnabled());
  bte::results::testing::failNext(FailurePoint::draftDiscardRemoval);
  discard->click();
  bte::results::testing::clearFailure();
  QVERIFY(status->text().startsWith("Unable to discard session"));
  bte::results::testing::failNext(FailurePoint::draftPromotionMove);
  save->click();
  bte::results::testing::clearFailure();
  QVERIFY(status->text().startsWith("Unable to save session"));
  QVERIFY(save->isEnabled());
  save->click();
  QCOMPARE(status->text(), QString{"Session saved to Results."});
  const auto published =
      bte::bindings::listTradingSessions(root / "Results", root / "Data");
  QVERIFY(published.ok());
  QCOMPARE(published.value().size(), 1U);
  QVERIFY(!published.value().front().isDraft);
  QCOMPARE(published.value().front().summary.resultId, draft.summary.resultId);

  startOver->click();
  auto *capital = review.findChild<QDoubleSpinBox *>("tradingCapitalSpinBox");
  auto *quantity = review.findChild<QSpinBox *>("tradingQuantitySpinBox");
  auto *start = review.findChild<QPushButton *>("tradingSelectDateButton");
  auto *step = review.findChild<QPushButton *>("tradingStepButton");
  auto *buy = review.findChild<QPushButton *>("tradingBuyButton");
  QVERIFY(capital && quantity && start && step && buy);
  capital->setValue(100.01);
  start->click();
  QVERIFY(bte::test::waitUntil([step] { return step->isEnabled(); }));
  quantity->setValue(2);
  buy->click();
  QVERIFY(status->text().startsWith("Buy rejected"));
  QCOMPARE(orders->rowCount(), 0);
  quantity->setValue(1);
  buy->click();
  QCOMPARE(orders->rowCount(), 1);
  auto *play = review.findChild<QPushButton *>("tradingPlayButton");
  auto *speed = review.findChild<QComboBox *>("tradingSpeedCombo");
  QVERIFY(play && speed);
  speed->setCurrentIndex(2);
  play->click();
  QVERIFY(bte::test::waitUntil([step] { return !step->isEnabled(); }));
  QCOMPARE(play->text(), QString{"Play"});
  QTest::qWait(250);
  QCOMPARE(status->text(),
           QString{"Order rejected: available cash is insufficient."});
  QVERIFY(!step->isEnabled());
  QVERIFY(save->isEnabled());
  QCOMPARE(orders->item(0, 4)->text(), QString{"Rejected"});
  QCOMPARE(orders->item(0, 5)->text(),
           QString{"Insufficient cash at execution open"});
  QCOMPARE(fills->rowCount(), 0);
  startOver->click();
  QVERIFY(status->text().startsWith("Save or discard the finished session"));
  const auto allSessions =
      bte::bindings::listTradingSessions(root / "Results", root / "Data");
  QVERIFY(allSessions.ok());
  const auto rejectedDraft = std::ranges::find_if(
      allSessions.value(), [](const auto &entry) { return entry.isDraft; });
  QVERIFY(rejectedDraft != allSessions.value().end());
  review.openSavedSession(
      QString::fromStdString(rejectedDraft->summary.resultId));
  QVERIFY(discard->isEnabled());
  discard->click();
  QCOMPARE(status->text(), QString{"Session discarded."});
  const auto finalSessions =
      bte::bindings::listTradingSessions(root / "Results", root / "Data");
  QVERIFY(finalSessions.ok());
  QCOMPARE(finalSessions.value().size(), 1U);
  QCOMPARE(finalSessions.value().front().summary.resultId,
           draft.summary.resultId);
}

void MainWindowTest::tradingWorkspaceKeepsChartDominantAtCompactDesktopSize() {
  bte::frontend::TradingTab tradingTab{{}, {}};
  tradingTab.resize(1024, 768);
  tradingTab.show();
  QCoreApplication::processEvents();

  auto *splitter =
      tradingTab.findChild<QSplitter *>("tradingWorkspaceSplitter");
  QVERIFY(splitter != nullptr);
  QCOMPARE(splitter->orientation(), Qt::Vertical);
  QCOMPARE(splitter->sizes().size(), 2);
  QVERIFY(splitter->sizes().front() > splitter->sizes().back());
  auto *chart = tradingTab.findChild<QWidget *>("tradingChart");
  auto *history = tradingTab.findChild<QTabWidget *>("tradingHistoryTabs");
  QVERIFY(chart != nullptr);
  QVERIFY(history != nullptr);
  QVERIFY(chart->width() > history->width() / 2);
  QVERIFY(chart->height() > history->height());
}

void MainWindowTest::shellShowsOnlyActionableMenuAndNoStaticStatus() {
  const bte::app::MainWindow window;
  const auto *menuBar = window.findChild<QMenuBar *>();

  QVERIFY(menuBar != nullptr);
  QCOMPARE(menuBar->actions().size(), 1);
  QCOMPARE(menuBar->actions().front()->text(), QString{"&Help"});
  QVERIFY(window.findChild<QStatusBar *>() == nullptr);
}

void MainWindowTest::applicationQuitUsesCloseGuard() {
  const auto draftDirectory =
      std::filesystem::path{
          QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
              .toStdString()} /
      "Strategies" / "PythonDraft";
  std::error_code removeError;
  std::filesystem::remove_all(draftDirectory, removeError);
  QVERIFY2(!removeError, removeError.message().c_str());

  bte::app::MainWindow window;
  auto *const quitAction = window.findChild<QAction *>("applicationQuitAction");
  QVERIFY(quitAction != nullptr);
  QCOMPARE(quitAction->menuRole(), QAction::QuitRole);

  auto *tabs = window.findChild<QTabWidget *>("mainTabWidget");
  QVERIFY(tabs != nullptr);
  auto *strategies =
      qobject_cast<bte::frontend::StrategyTab *>(tabs->widget(0));
  QVERIFY(strategies != nullptr);
  auto *editor =
      strategies->findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
  QVERIFY(editor != nullptr);
  QVERIFY(strategies->saveDraft());
  editor->setPlainText("# unsaved quit draft\n");

  const auto currentPath = draftDirectory / "python-draft.json";
  QFile current{QString::fromStdString(currentPath.string())};
  QVERIFY(current.open(QIODevice::ReadOnly));
  const auto originalBytes = current.readAll();
  current.close();
  {
    QLockFile otherWindowLock{QString::fromStdString(
        (draftDirectory / "python-draft.lock").string())};
    QVERIFY(otherWindowLock.tryLock(0));

    bool closePromptWasShown = false;
    QTimer::singleShot(0, &window, [&closePromptWasShown] {
      auto *const dialog =
          qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
      if (dialog == nullptr) {
        return;
      }
      auto *const keepEditing = dialog->button(QMessageBox::Cancel);
      closePromptWasShown = keepEditing != nullptr;
      if (keepEditing != nullptr) {
        keepEditing->click();
      } else {
        dialog->accept();
      }
    });

    window.show();
    quitAction->trigger();
    QVERIFY(closePromptWasShown);
    QVERIFY(window.isVisible());
    QVERIFY(current.open(QIODevice::ReadOnly));
    QCOMPARE(current.readAll(), originalBytes);
    current.close();
  }
  QVERIFY(window.close());
}

void MainWindowTest::libraryPagesExplainCurrentDeliveryStatus() {
  const bte::app::MainWindow window;

  const auto *tabs = window.findChild<QTabWidget *>("mainTabWidget");
  QVERIFY(tabs != nullptr);

  const auto *strategies =
      qobject_cast<bte::frontend::StrategyTab *>(tabs->widget(0));
  const auto *results =
      qobject_cast<bte::frontend::ResultsTab *>(tabs->widget(3));

  QVERIFY(strategies != nullptr);
  QVERIFY(strategies->findChild<QPlainTextEdit *>(
              "pythonStrategySourceEditor") != nullptr);
  QVERIFY(results != nullptr);
}

void MainWindowTest::strategyHandoffSelectsBacktestAndPageChangesSaveDraft() {
  bte::app::MainWindow window;
  auto *tabs = window.findChild<QTabWidget *>("mainTabWidget");
  QVERIFY(tabs != nullptr);
  auto *strategies =
      qobject_cast<bte::frontend::StrategyTab *>(tabs->widget(0));
  auto *backtest = window.findChild<bte::frontend::BacktestTab *>();
  QVERIFY(strategies != nullptr);
  QVERIFY(backtest != nullptr);
  tabs->setCurrentWidget(strategies);

  auto *editor =
      strategies->findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
  auto *use =
      strategies->findChild<QPushButton *>("pythonStrategyUseInBacktestButton");
  auto *strategy = backtest->findChild<QComboBox *>("backtestStrategyCombo");
  auto *status = backtest->findChild<QLabel *>("backtestStatusLabel");
  QVERIFY(editor != nullptr);
  QVERIFY(use != nullptr);
  QVERIFY(strategy != nullptr);
  QVERIFY(status != nullptr);
  const auto source =
      QString{"def create_strategy(params):\n    return None\n"};
  editor->setPlainText(source);

  QTest::mouseClick(use, Qt::LeftButton);

  QCOMPARE(tabs->currentWidget(), backtest);
  QCOMPARE(strategy->currentIndex(), 2);
  QCOMPARE(status->text(), QString{"Python Script draft is ready to run"});

  const auto draftPath =
      std::filesystem::path{
          QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
              .toStdString()} /
      "Strategies" / "PythonDraft" / "python-draft.json";
  QFile savedDraft{QString::fromStdString(draftPath.string())};
  QVERIFY(savedDraft.open(QIODevice::ReadOnly));
  const auto saved = QString::fromUtf8(savedDraft.readAll());
  QVERIFY(saved.contains("def create_strategy(params):"));
  QVERIFY(saved.contains("\"fastPeriod\":5"));
}

void MainWindowTest::windowStaysOpenWhenStrategyDraftCannotBeSaved() {
  const auto draftDirectory =
      std::filesystem::path{
          QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
              .toStdString()} /
      "Strategies" / "PythonDraft";
  std::error_code removeError;
  std::filesystem::remove_all(draftDirectory, removeError);
  QVERIFY2(!removeError, removeError.message().c_str());

  bte::app::MainWindow window;
  auto *tabs = window.findChild<QTabWidget *>("mainTabWidget");
  QVERIFY(tabs != nullptr);
  auto *strategies =
      qobject_cast<bte::frontend::StrategyTab *>(tabs->widget(0));
  QVERIFY(strategies != nullptr);
  auto *editor =
      strategies->findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
  QVERIFY(editor != nullptr);
  QVERIFY(strategies->saveDraft());
  editor->setPlainText("# unsaved shutdown draft\n");

  const auto currentPath = draftDirectory / "python-draft.json";
  QFile current{QString::fromStdString(currentPath.string())};
  QVERIFY(current.open(QIODevice::ReadOnly));
  const auto originalBytes = current.readAll();
  current.close();

  {
    QLockFile otherWindowLock{QString::fromStdString(
        (draftDirectory / "python-draft.lock").string())};
    QVERIFY(otherWindowLock.tryLock(0));
    bool closeChoicesWereShown = false;
    QTimer::singleShot(0, &window, [&closeChoicesWereShown] {
      auto *const dialog =
          qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
      if (dialog == nullptr) {
        return;
      }
      auto *const keepEditing = dialog->button(QMessageBox::Cancel);
      auto *const closeWithoutSaving = dialog->button(QMessageBox::Discard);
      closeChoicesWereShown = keepEditing != nullptr &&
                              closeWithoutSaving != nullptr &&
                              dialog->text().contains("unsaved edits");
      if (keepEditing != nullptr) {
        keepEditing->click();
      } else {
        dialog->accept();
      }
    });

    window.show();
    QVERIFY(!window.close());
    QVERIFY(closeChoicesWereShown);
    QVERIFY(window.isVisible());
    QVERIFY(current.open(QIODevice::ReadOnly));
    QCOMPARE(current.readAll(), originalBytes);
    current.close();
  }
  QVERIFY(window.close());
  QVERIFY(current.open(QIODevice::ReadOnly));
  QVERIFY(current.readAll().contains("unsaved shutdown draft"));
}

void MainWindowTest::staleStrategyDraftOffersExplicitDiscardOnClose() {
  const auto draftDirectory =
      std::filesystem::path{
          QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
              .toStdString()} /
      "Strategies" / "PythonDraft";
  std::error_code removeError;
  std::filesystem::remove_all(draftDirectory, removeError);
  QVERIFY2(!removeError, removeError.message().c_str());

  auto window = std::make_unique<bte::app::MainWindow>();
  auto *tabs = window->findChild<QTabWidget *>("mainTabWidget");
  QVERIFY(tabs != nullptr);
  auto *strategies =
      qobject_cast<bte::frontend::StrategyTab *>(tabs->widget(0));
  QVERIFY(strategies != nullptr);
  auto *editor =
      strategies->findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
  QVERIFY(editor != nullptr);
  QVERIFY(strategies->saveDraft());
  editor->setPlainText("# local unsaved draft\n");

  bte::frontend::StrategyTab otherWindow{draftDirectory, {}};
  auto *otherEditor =
      otherWindow.findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
  QVERIFY(otherEditor != nullptr);
  otherEditor->setPlainText("# newer disk draft\n");
  QVERIFY(otherWindow.saveDraft());

  const auto currentPath = draftDirectory / "python-draft.json";
  QFile current{QString::fromStdString(currentPath.string())};
  QVERIFY(current.open(QIODevice::ReadOnly));
  const auto newerBytes = current.readAll();
  current.close();

  bool closeWithoutSavingWasChosen = false;
  QTimer::singleShot(0, window.get(), [&closeWithoutSavingWasChosen] {
    auto *const dialog =
        qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
    if (dialog == nullptr) {
      return;
    }
    auto *const keepEditing = dialog->button(QMessageBox::Cancel);
    auto *const closeWithoutSaving = dialog->button(QMessageBox::Discard);
    closeWithoutSavingWasChosen = keepEditing != nullptr &&
                                  closeWithoutSaving != nullptr &&
                                  dialog->text().contains("unsaved edits");
    if (closeWithoutSaving != nullptr) {
      closeWithoutSaving->click();
    } else {
      dialog->accept();
    }
  });

  window->show();
  QVERIFY(window->close());
  QVERIFY(closeWithoutSavingWasChosen);
  window.reset();
  QFile currentAfterDestruction{QString::fromStdString(currentPath.string())};
  QVERIFY(currentAfterDestruction.open(QIODevice::ReadOnly));
  QCOMPARE(currentAfterDestruction.readAll(), newerBytes);
}

void MainWindowTest::unrecoverableDraftDoesNotSilentlyCloseWithNewEdits() {
  const auto draftDirectory =
      std::filesystem::path{
          QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
              .toStdString()} /
      "Strategies" / "PythonDraft";
  std::error_code removeError;
  std::filesystem::remove_all(draftDirectory, removeError);
  QVERIFY2(!removeError, removeError.message().c_str());
  std::filesystem::create_directories(draftDirectory, removeError);
  QVERIFY2(!removeError, removeError.message().c_str());

  const auto currentPath = draftDirectory / "python-draft.json";
  const auto previousPath = draftDirectory / "python-draft.previous.json";
  QFile current{QString::fromStdString(currentPath.string())};
  QVERIFY(current.open(QIODevice::WriteOnly));
  QCOMPARE(current.write("{broken-current"), qint64{15});
  current.close();
  QFile previous{QString::fromStdString(previousPath.string())};
  QVERIFY(previous.open(QIODevice::WriteOnly));
  QCOMPARE(previous.write("{broken-previous"), qint64{16});
  previous.close();

  auto window = std::make_unique<bte::app::MainWindow>();
  auto *tabs = window->findChild<QTabWidget *>("mainTabWidget");
  QVERIFY(tabs != nullptr);
  auto *strategies =
      qobject_cast<bte::frontend::StrategyTab *>(tabs->widget(0));
  QVERIFY(strategies != nullptr);
  auto *editor =
      strategies->findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
  QVERIFY(editor != nullptr);
  editor->setPlainText("# new work after failed recovery\n");

  bool closeChoicesWereShown = false;
  QTimer::singleShot(0, window.get(), [&closeChoicesWereShown] {
    auto *const dialog =
        qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
    if (dialog == nullptr) {
      return;
    }
    auto *const keepEditing = dialog->button(QMessageBox::Cancel);
    closeChoicesWereShown = keepEditing != nullptr &&
                            dialog->button(QMessageBox::Discard) != nullptr &&
                            dialog->text().contains("unsaved edits");
    if (keepEditing != nullptr) {
      keepEditing->click();
    } else {
      dialog->accept();
    }
  });

  window->show();
  QVERIFY(!window->close());
  QVERIFY(closeChoicesWereShown);
  QVERIFY(window->isVisible());
  QVERIFY(current.open(QIODevice::ReadOnly));
  QCOMPARE(current.readAll(), QByteArray{"{broken-current"});
  current.close();
  QVERIFY(previous.open(QIODevice::ReadOnly));
  QCOMPARE(previous.readAll(), QByteArray{"{broken-previous"});
  previous.close();

  bool discardWasChosen = false;
  QTimer::singleShot(0, window.get(), [&discardWasChosen] {
    auto *const dialog =
        qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
    if (dialog == nullptr) {
      return;
    }
    auto *const discard = dialog->button(QMessageBox::Discard);
    discardWasChosen = discard != nullptr;
    if (discard != nullptr) {
      discard->click();
    } else {
      dialog->accept();
    }
  });
  QVERIFY(window->close());
  QVERIFY(discardWasChosen);
  window.reset();
  QVERIFY(current.open(QIODevice::ReadOnly));
  QCOMPARE(current.readAll(), QByteArray{"{broken-current"});
  current.close();
  QVERIFY(previous.open(QIODevice::ReadOnly));
  QCOMPARE(previous.readAll(), QByteArray{"{broken-previous"});
}

void MainWindowTest::resultNavigationSelectsReplayAndPassesExactId() {
  bte::app::MainWindow window;
  auto *tabs = window.findChild<QTabWidget *>("mainTabWidget");
  auto *backtest = window.findChild<bte::frontend::BacktestTab *>();
  auto *replay = window.findChild<bte::frontend::ReplayTab *>();
  auto *results = window.findChild<bte::frontend::ResultsTab *>();
  auto *tradingTab = window.findChild<bte::frontend::TradingTab *>();
  QVERIFY(tabs != nullptr);
  QVERIFY(backtest != nullptr);
  QVERIFY(replay != nullptr);
  QVERIFY(results != nullptr);
  QVERIFY(tradingTab != nullptr);

  const QString resultId{"fedcba9876543210fedcba9876543210"};
  emit backtest->openResultInReplay(resultId);

  QCOMPARE(tabs->currentWidget(), replay);
  auto *selector = replay->findChild<QComboBox *>("replayResultCombo");
  QVERIFY(selector != nullptr);
  QCOMPARE(selector->currentText(), resultId);

  tabs->setCurrentWidget(results);
  emit results->openResultInReplay(resultId);
  QCOMPARE(tabs->currentWidget(), replay);
  QCOMPARE(selector->currentText(), resultId);

  tabs->setCurrentWidget(results);
  emit results->openTradingSession(resultId);
  QCOMPARE(tabs->currentWidget(), tradingTab);
  QCOMPARE(selector->currentText(), resultId);
}

void MainWindowTest::buildInformationShowsLauncherIdentity() {
  qputenv("BTE_LAUNCH_CHECKOUT", "/tmp/stock checkout");
  qputenv("BTE_LAUNCH_BRANCH", "codex/identity-test");
  qputenv("BTE_LAUNCH_COMMIT", "1234567890abcdef");
  qputenv("BTE_LAUNCH_DIRTY", "yes");
  qputenv("BTE_LAUNCH_APP_SHA256", QByteArray(64, 'a'));
  qputenv("BTE_DATA_SNAPSHOT_ID", QByteArray(64, 'b'));

  bte::app::MainWindow window;
  auto *action = window.findChild<QAction *>("buildInformationAction");
  QVERIFY(action != nullptr);
  action->trigger();
  const auto *dialog =
      window.findChild<QMessageBox *>("buildInformationDialog");
  QVERIFY(dialog != nullptr);
  QVERIFY(dialog->isVisible());
  const auto information = dialog->text();
  QVERIFY(information.contains("/tmp/stock checkout"));
  QVERIFY(information.contains("codex/identity-test"));
  QVERIFY(information.contains("1234567890abcdef"));
  QVERIFY(information.contains("Dirty: yes"));
  QVERIFY(information.contains(QByteArray(64, 'a')));
  QVERIFY(information.contains(QByteArray(64, 'b')));

  qunsetenv("BTE_LAUNCH_CHECKOUT");
  qunsetenv("BTE_LAUNCH_BRANCH");
  qunsetenv("BTE_LAUNCH_COMMIT");
  qunsetenv("BTE_LAUNCH_DIRTY");
  qunsetenv("BTE_LAUNCH_APP_SHA256");
  qunsetenv("BTE_DATA_SNAPSHOT_ID");
}

void MainWindowTest::marketMonitorTabMountsIdleAndStopsOnClose() {
  bte::app::MainWindow window;
  auto *monitor =
      window.findChild<bte::frontend::MarketMonitorTab *>("marketMonitorTab");
  QVERIFY(monitor != nullptr);
  const auto *stop =
      monitor->findChild<QPushButton *>("marketMonitorStopButton");
  const auto *status = monitor->findChild<QLabel *>("marketMonitorStatusLabel");
  QVERIFY(stop != nullptr && status != nullptr);
  QVERIFY(!stop->isEnabled());
  QVERIFY(status->text().contains("Idle") ||
          status->text().contains("Windows"));
  QVERIFY(window.close());
}

} // namespace

QTEST_MAIN(MainWindowTest)

#include "UnitTest_MainWindow.moc"

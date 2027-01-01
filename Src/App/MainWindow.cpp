#include "MainWindow.h"
#include "MarketUpdateController.h"
#include <QDate> // IWYU pragma: keep

#include "Bte/Frontend/BacktestTab.h"
#include "Bte/Frontend/ExecutionSlot.h"
#include "Bte/Frontend/MarketMonitorTab.h"
#include "Bte/Frontend/ReplayTab.h"
#include "Bte/Frontend/ResultsTab.h"
#include "Bte/Frontend/StrategyTab.h"
#include "Bte/Frontend/TradingTab.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QByteArray>
#include <QByteArrayView>
#include <QCloseEvent>
#include <QComboBox>
#include <QDateEdit>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QHeaderView>
#include <QIODevice>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QMenuBar>
#include <QMessageBox>
#include <QObject>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QStatusBar>
#include <QString>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <QVariant>
#include <QtCore/Qt>
#include <QtCore/qtenvironmentvariables.h>
#include <QtGui/qaction.h>
#include <QtWidgets/qmenu.h>

#include <memory>
#include <string> // IWYU pragma: keep
#include <utility>

namespace bte::app {
namespace {

void restoreMarketUpdateConfiguration() {
  if (qEnvironmentVariable("BTE_MARKET_UPDATE_MODE") == "disabled") {
    return;
  }
  const auto python = qEnvironmentVariable("BTE_MARKET_UPDATE_PYTHON");
  const auto root = qEnvironmentVariable("BTE_MARKET_UPDATE_ROOT");
  const auto database = qEnvironmentVariable("BTE_MARKET_UPDATE_DB");
  const auto builder = qEnvironmentVariable("BTE_MARKET_UPDATE_BUILDER");
  const auto store = qEnvironmentVariable("BTE_DATA_STORE");
  const bool anyConfigured = !python.isEmpty() || !root.isEmpty() ||
                             !database.isEmpty() || !builder.isEmpty();
  if (anyConfigured) {
    if (qEnvironmentVariable("BTE_MARKET_UPDATE_PERSIST") == "1" &&
        !python.isEmpty() && !root.isEmpty() && !database.isEmpty() &&
        !builder.isEmpty() && !store.isEmpty()) {
      QSettings settings;
      settings.setValue("MarketDataUpdate/python", python);
      settings.setValue("MarketDataUpdate/root", root);
      settings.setValue("MarketDataUpdate/database", database);
      settings.setValue("MarketDataUpdate/builder", builder);
      settings.setValue("MarketDataUpdate/store", store);
    }
    return;
  }
  const QSettings settings;
  const auto savedPython = settings.value("MarketDataUpdate/python").toString();
  const auto savedRoot = settings.value("MarketDataUpdate/root").toString();
  const auto savedDatabase =
      settings.value("MarketDataUpdate/database").toString();
  const auto savedBuilder =
      settings.value("MarketDataUpdate/builder").toString();
  const auto savedStore = settings.value("MarketDataUpdate/store").toString();
  if (savedPython.isEmpty() || savedRoot.isEmpty() || savedDatabase.isEmpty() ||
      savedBuilder.isEmpty() || savedStore.isEmpty() ||
      (!store.isEmpty() && store != savedStore) ||
      !QFileInfo(savedPython).isExecutable() || !QFileInfo(savedRoot).isDir() ||
      !QFileInfo(savedDatabase).isFile() ||
      !QFileInfo(savedBuilder).isExecutable()) {
    return;
  }
  qputenv("BTE_MARKET_UPDATE_PYTHON", savedPython.toUtf8());
  qputenv("BTE_MARKET_UPDATE_ROOT", savedRoot.toUtf8());
  qputenv("BTE_MARKET_UPDATE_DB", savedDatabase.toUtf8());
  qputenv("BTE_MARKET_UPDATE_BUILDER", savedBuilder.toUtf8());
  if (store.isEmpty() &&
      qEnvironmentVariable("BTE_DATA_SNAPSHOT_ID").isEmpty()) {
    qputenv("BTE_DATA_STORE", savedStore.toUtf8());
    QFile pointer{QDir{savedStore}.filePath("CurrentMixedSnapshot")};
    if (pointer.open(QIODevice::ReadOnly)) {
      const auto snapshotId = QString::fromLatin1(pointer.read(128)).trimmed();
      static const QRegularExpression validId{"^[0-9a-f]{64}$"};
      if (validId.match(snapshotId).hasMatch() &&
          QFileInfo::exists(QDir{savedStore}.filePath(
              "Snapshots/" + snapshotId + "/Manifest.btesnapshot"))) {
        qputenv("BTE_DATA_SNAPSHOT_ID", snapshotId.toLatin1());
      }
    }
  }
}

QString launcherValue(const char *name) {
  const auto value = qEnvironmentVariable(name);
  return value.isEmpty() ? QString{"unavailable"} : value;
}

QString buildInformation() {
  return QString{"Checkout: %1\nBranch: %2\nCommit: %3\nDirty: %4\n"
                 "App SHA-256: %5\nSnapshot ID: %6"}
      .arg(launcherValue("BTE_LAUNCH_CHECKOUT"),
           launcherValue("BTE_LAUNCH_BRANCH"),
           launcherValue("BTE_LAUNCH_COMMIT"),
           launcherValue("BTE_LAUNCH_DIRTY"),
           launcherValue("BTE_LAUNCH_APP_SHA256"),
           launcherValue("BTE_DATA_SNAPSHOT_ID"));
} // GCOVR_EXCL_LINE: the compiler emits no executable instruction here.

} // namespace

MainWindow::MainWindow(QWidget *parent) : QMainWindow(parent) {
  restoreMarketUpdateConfiguration();
  setObjectName("mainWindow");
  setAccessibleName("Stock Backtester main window");
  setWindowTitle(tr("Stock Backtester"));
  resize(1440, 900);
  setStyleSheet(R"(
        QMainWindow {
            background: #07111b;
        }
        QPushButton, QToolButton {
            background: #0d1d2c;
            border: 1px solid #34536e;
            border-radius: 6px;
            color: #dce9f5;
            min-height: 30px;
            padding: 5px 12px;
        }
        QPushButton:hover:enabled, QToolButton:hover:enabled {
            background: #1a3145;
            border-color: #52728e;
        }
        QPushButton:disabled, QToolButton:disabled {
            background: #263747;
            border-color: #3b5062;
            color: #8394a4;
        }
        QPushButton:focus, QToolButton:focus, QComboBox:focus,
        QDateEdit:focus, QDoubleSpinBox:focus, QSpinBox:focus,
        QLineEdit:focus, QPlainTextEdit:focus, QTableWidget:focus {
            border: 2px solid #7ed6c3;
        }
        #pythonStrategyUseInBacktestButton:enabled {
            background: #1e91a0;
            border-color: #41b5bd;
            color: #ffffff;
        }
        #pythonStrategyUseInBacktestButton:hover:enabled {
            background: #27aaba;
        }
        QMenuBar {
            background: #07111b;
            border-bottom: 1px solid #22384f;
            color: #dce9f5;
            spacing: 4px;
        }
        QMenuBar::item {
            background: transparent;
            padding: 7px 13px;
        }
        QMenuBar::item:selected {
            background: #112235;
            border-radius: 4px;
        }
        QMenu {
            background: #0b1724;
            border: 1px solid #2b4663;
            color: #dce9f5;
        }
        QTabWidget::pane {
            border: 0;
            top: -1px;
        }
        QTabBar::tab {
            background: #0a1521;
            border: 1px solid #22384f;
            border-bottom: 0;
            color: #b7cbdd;
            min-width: 96px;
            padding: 9px 18px;
        }
        QTabBar::tab:selected {
            background: #07111b;
            color: #ffffff;
            border-top: 2px solid #27b6c7;
        }
        QTabBar::tab:hover:!selected {
            background: #0f2030;
            color: #dce9f5;
        }
    )");

  auto *helpMenu = menuBar()->addMenu(tr("&Help"));
  auto *quitAction = helpMenu->addAction(tr("Quit"));
  quitAction->setObjectName("applicationQuitAction");
  quitAction->setMenuRole(QAction::QuitRole);
  QObject::connect(quitAction, &QAction::triggered, this,
                   [] { QApplication::closeAllWindows(); });

  auto *buildInformationAction = helpMenu->addAction(tr("Build Information"));
  buildInformationAction->setObjectName("buildInformationAction");
  QObject::connect(buildInformationAction, &QAction::triggered, this, [this] {
    auto *dialog = std::make_unique<QMessageBox>(
                       QMessageBox::Information, tr("Build Information"),
                       buildInformation(), QMessageBox::Ok, this)
                       .release();
    dialog->setObjectName("buildInformationDialog");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->show();
  });

  tabs_ = std::make_unique<QTabWidget>(this).release();
  tabs_->setObjectName("mainTabWidget");
  tabs_->setAccessibleName("Main tabs");
  auto *strategies = std::make_unique<frontend::StrategyTab>(tabs_).release();
  tabs_->addTab(strategies, tr("Script"));
  auto backtestOwner =
      frontend::BacktestTab::createApplicationConfigured(tabs_);
  auto *backtest = backtestOwner.release();
  auto executionSlot = std::make_shared<frontend::ExecutionSlot>();
  backtest->setExecutionSlot(executionSlot);
  tabs_->addTab(backtest, tr("Backtest"));
  auto *backtestSymbol =
      backtest->findChild<QComboBox *>("backtestSymbolCombo");
  auto *strategySymbol =
      strategies->findChild<QComboBox *>("pythonStrategySymbolCombo");
  strategySymbol->setModel(backtestSymbol->model());
  strategySymbol->setCurrentIndex(backtestSymbol->currentIndex());
  QObject::connect(backtestSymbol, &QComboBox::currentIndexChanged,
                   strategySymbol, &QComboBox::setCurrentIndex);
  QObject::connect(strategySymbol, &QComboBox::currentIndexChanged,
                   backtestSymbol, &QComboBox::setCurrentIndex);
  const auto shareDate = [backtest, strategies](const char *backtestName,
                                                const char *strategyName) {
    auto *backtestDate = backtest->findChild<QDateEdit *>(backtestName);
    auto *strategyDate = strategies->findChild<QDateEdit *>(strategyName);
    strategyDate->setDateRange(backtestDate->minimumDate(),
                               backtestDate->maximumDate());
    strategyDate->setDate(backtestDate->date());
    QObject::connect(backtestDate, &QDateEdit::dateChanged, strategyDate,
                     &QDateEdit::setDate);
    QObject::connect(strategyDate, &QDateEdit::dateChanged, backtestDate,
                     &QDateEdit::setDate);
  };
  shareDate("backtestStartDateEdit", "pythonStrategyStartDateEdit");
  shareDate("backtestEndDateEdit", "pythonStrategyEndDateEdit");

  auto *results = std::make_unique<frontend::ResultsTab>(tabs_).release();
  const auto appData =
      QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
  auto *trading =
      std::make_unique<frontend::TradingTab>(
          qEnvironmentVariable("BTE_RESULT_STORE", appData + "/Results")
              .toStdU16String(),
          qEnvironmentVariable("BTE_DATA_STORE", appData + "/Data")
              .toStdU16String(),
          qEnvironmentVariable("BTE_DATA_SNAPSHOT_ID").toStdString(), tabs_)
          .release();
  trading->setExecutionSlot(executionSlot);
  trading->setSymbolModel(backtestSymbol->model());
  trading->setSelectedSymbol(backtestSymbol->currentText());
  QObject::connect(backtestSymbol, &QComboBox::currentTextChanged, trading,
                   &frontend::TradingTab::setSelectedSymbol);
  const auto tradingIndex = tabs_->addTab(trading, tr("Trading"));
  const auto resultsIndex = tabs_->addTab(results, tr("Results"));
  auto *replay = std::make_unique<frontend::ReplayTab>(tabs_).release();
  const auto replayIndex = tabs_->addTab(replay, tr("Replay"));
  auto *marketMonitor =
      std::make_unique<frontend::MarketMonitorTab>(tabs_).release();
  tabs_->addTab(marketMonitor, tr("Market Monitor"));
  QObject::connect(backtest, &frontend::BacktestTab::openResultInReplay, this,
                   [this, replay, replayIndex](const QString &resultId) {
                     replay->openResult(resultId);
                     tabs_->setCurrentIndex(replayIndex);
                   });
  QObject::connect(
      strategies, &frontend::StrategyTab::useInBacktest, backtest,
      [this, backtest](const QString &source, const QString &parameters) {
        backtest->setPythonStrategyDraft(source, parameters);
        tabs_->setCurrentWidget(backtest);
      });
  QObject::connect(strategies, &frontend::StrategyTab::runRequested, backtest,
                   &frontend::BacktestTab::runPythonStrategy);
  QObject::connect(strategies, &frontend::StrategyTab::cancelRunRequested,
                   backtest, &frontend::BacktestTab::cancelPythonRun);
  QObject::connect(backtest, &frontend::BacktestTab::pythonRunUpdated,
                   strategies, &frontend::StrategyTab::showRunUpdate);
  QObject::connect(results, &frontend::ResultsTab::openResultInReplay, this,
                   [this, replay, replayIndex](const QString &resultId) {
                     replay->openResult(resultId);
                     tabs_->setCurrentIndex(replayIndex);
                   });
  QObject::connect(results, &frontend::ResultsTab::openTradingSession, this,
                   [this, trading, tradingIndex](const QString &resultId) {
                     trading->openSavedSession(resultId);
                     tabs_->setCurrentIndex(tradingIndex);
                   });
  QObject::connect(results, &frontend::ResultsTab::resultMovedToTrash, replay,
                   &frontend::ReplayTab::closeResultIfId);
  QObject::connect(tabs_, &QTabWidget::currentChanged, results,
                   [results, resultsIndex](const int index) {
                     if (index == resultsIndex) {
                       results->refresh();
                     }
                   });
  QObject::connect(
      tabs_, &QTabWidget::currentChanged, strategies,
      [strategies](int) { static_cast<void>(strategies->autosaveDraft()); });
  tabs_->setCurrentIndex(1);
  setCentralWidget(tabs_);

  configureMarketUpdates(marketMonitor, backtest, trading, backtestSymbol,
                         executionSlot);
}

void MainWindow::configureGapView() {
  auto *gapDialog = std::make_unique<QDialog>(this).release();
  gapDialog->setWindowTitle(tr("Market Data Coverage"));
  gapDialog->resize(1100, 600);
  auto *gapLayout = std::make_unique<QVBoxLayout>(gapDialog).release();
  auto *gapExplanation =
      std::make_unique<QLabel>(
          tr("Unverified intervals can include closed markets or periods "
             "without trades. "
             "Yahoo availability and adjustment basis are not verified."),
          gapDialog)
          .release();
  gapExplanation->setWordWrap(true);
  gapLayout->addWidget(gapExplanation);
  auto *gapTable = std::make_unique<QTableWidget>(0, 3, gapDialog).release();
  gapTable->setObjectName("marketDataGapsTable");
  gapTable->setHorizontalHeaderLabels(
      {tr("Symbol"), tr("Historical coverage"), tr("Unverified intervals")});
  gapTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
  gapTable->horizontalHeader()->setStretchLastSection(true);
  gapTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
  gapLayout->addWidget(gapTable);
  auto *gapButton =
      std::make_unique<QPushButton>(tr("Data Gaps"), this).release();
  gapButton->setObjectName("marketDataGapsButton");
  statusBar()->addPermanentWidget(gapButton);
  QObject::connect(gapButton, &QPushButton::clicked, gapDialog, &QDialog::show);
  const auto gapRows = std::make_shared<QHash<QString, int>>();
  QObject::connect(
      marketUpdater_, &MarketUpdateController::symbolProgress, gapDialog,
      [gapTable, gapRows](const QString &symbol, const QString &history,
                          const QString &recent) {
        auto row = gapRows->value(symbol, -1);
        if (row < 0) {
          row = gapTable->rowCount();
          gapTable->insertRow(row);
          gapRows->insert(symbol, row);
          for (int column = 0; column < 3; ++column) {
            gapTable->setItem(row, column,
                              std::make_unique<QTableWidgetItem>().release());
          }
        }
        gapTable->item(row, 0)->setText(symbol);
        gapTable->item(row, 1)->setText(history);
        gapTable->item(row, 1)->setToolTip(history);
        gapTable->item(row, 2)->setText(recent);
        gapTable->item(row, 2)->setToolTip(recent);
      });
}

void MainWindow::configureSnapshotAdoption(
    const std::shared_ptr<frontend::ExecutionSlot> &executionSlot,
    frontend::BacktestTab *backtest, frontend::TradingTab *trading,
    QComboBox *backtestSymbol, QLabel *status) {
  struct PendingSnapshot final {
    QString pending;
    QString inFlight;
  };
  const auto pending = std::make_shared<PendingSnapshot>();
  auto *adoptionTimer = std::make_unique<QTimer>(this).release();
  adoptionTimer->setInterval(250);
  QObject::connect(marketUpdater_, &MarketUpdateController::snapshotReady, this,
                   [pending, adoptionTimer](const QString &snapshotId) {
                     pending->pending = snapshotId;
                     if (!adoptionTimer->isActive()) {
                       adoptionTimer->start();
                     }
                   });
  QObject::connect(
      adoptionTimer, &QTimer::timeout, this,
      [pending, adoptionTimer, executionSlot, backtest] {
        if (pending->pending.isEmpty() || !pending->inFlight.isEmpty()) {
          if (pending->pending.isEmpty() && pending->inFlight.isEmpty()) {
            adoptionTimer->stop();
          }
          return;
        }
        if (!executionSlot->tryAcquire(pending.get())) {
          return;
        }
        pending->inFlight = std::exchange(pending->pending, QString{});
        backtest->setDataSnapshot(pending->inFlight);
      });
  QObject::connect(
      backtest, &frontend::BacktestTab::dataSnapshotApplied, this,
      [pending, executionSlot, trading, backtestSymbol,
       status](const QString &snapshotId, bool success) {
        if (pending->inFlight != snapshotId) {
          return;
        }
        if (success) {
          trading->setDataSnapshot(snapshotId);
          trading->setSelectedSymbol(backtestSymbol->currentText());
        } else {
          status->setText(
              QObject::tr("Updated data snapshot could not be opened; "
                          "previous data remains available."));
        }
        pending->inFlight.clear();
        executionSlot->release(pending.get());
      });
}

void MainWindow::configureMarketUpdates(
    frontend::MarketMonitorTab *marketMonitor, frontend::BacktestTab *backtest,
    frontend::TradingTab *trading, QComboBox *backtestSymbol,
    const std::shared_ptr<frontend::ExecutionSlot> &executionSlot) {
  const auto updatePython = qEnvironmentVariable("BTE_MARKET_UPDATE_PYTHON");
  const auto updateRoot = qEnvironmentVariable("BTE_MARKET_UPDATE_ROOT");
  const auto updateDatabase = qEnvironmentVariable("BTE_MARKET_UPDATE_DB");
  const auto updateBuilder = qEnvironmentVariable("BTE_MARKET_UPDATE_BUILDER");
  const auto updateStore = qEnvironmentVariable("BTE_DATA_STORE");
  if (updatePython.isEmpty() || updateRoot.isEmpty() ||
      updateDatabase.isEmpty() || updateBuilder.isEmpty() ||
      updateStore.isEmpty()) {
    return;
  }
  marketMonitor->setPythonExecutablePath(updatePython);
  marketMonitor->setScriptPath(
      QDir{updateRoot}.filePath("DataFetcher/YahooDualTrackMonitor.py"));
  auto *monitorSymbols =
      marketMonitor->findChild<QLineEdit *>("marketMonitorSymbolsEdit");
  if (monitorSymbols != nullptr) {
    QObject::connect(backtestSymbol, &QComboBox::currentTextChanged,
                     monitorSymbols, [monitorSymbols](const QString &symbol) {
                       if (monitorSymbols->text().isEmpty()) {
                         monitorSymbols->setText(symbol);
                       }
                     });
    if (!backtestSymbol->currentText().isEmpty()) {
      monitorSymbols->setText(backtestSymbol->currentText());
    }
  }
  auto *status = std::make_unique<QLabel>(this).release();
  status->setObjectName("marketUpdateStatusLabel");
  statusBar()->addWidget(status, 1);
  marketUpdater_ = std::make_unique<MarketUpdateController>(
                       updatePython, updateRoot, updateDatabase, updateStore,
                       updateBuilder, this)
                       .release();
  QObject::connect(marketUpdater_, &MarketUpdateController::statusChanged,
                   status, &QLabel::setText);
  configureGapView();
  configureSnapshotAdoption(executionSlot, backtest, trading, backtestSymbol,
                            status);
  if (QFileInfo(updatePython).isExecutable() && QFileInfo(updateRoot).isDir() &&
      QFileInfo(updateDatabase).isFile() &&
      QFileInfo(updateBuilder).isExecutable()) {
    marketUpdater_->start();
  } else {
    status->setText(tr("Market update runtime or database is unavailable; "
                       "existing data remains available."));
  }
}

void MainWindow::closeEvent(QCloseEvent *event) {
  for (auto index = 0; index < tabs_->count(); ++index) {
    auto *const tradingTab =
        qobject_cast<frontend::TradingTab *>(tabs_->widget(index));
    if (tradingTab != nullptr && !tradingTab->prepareForShutdown()) {
      event->ignore();
      return;
    }
    auto *const strategyTab =
        qobject_cast<frontend::StrategyTab *>(tabs_->widget(index));
    if (strategyTab == nullptr || strategyTab->prepareForShutdown()) {
      continue;
    }
    QMessageBox dialog{
        QMessageBox::Warning, tr("Strategy draft not saved"),
        tr("Your Strategy draft could not be saved. Your unsaved edits remain "
           "in this window. Keep Editing to export the source or address the "
           "save issue, or choose Discard to close without saving."),
        QMessageBox::NoButton, this};
    auto *const keepEditing = dialog.addButton(QMessageBox::Cancel);
    keepEditing->setText(tr("Keep Editing"));
    auto *const discard = dialog.addButton(QMessageBox::Discard);
    discard->setText(tr("Discard"));
    dialog.setDefaultButton(keepEditing);
    dialog.setEscapeButton(keepEditing);
    dialog.exec();
    if (dialog.clickedButton() == discard) {
      strategyTab->discardDraftForShutdown();
      for (auto stopIndex = 0; stopIndex < tabs_->count(); ++stopIndex) {
        auto *const marketMonitorTab =
            qobject_cast<frontend::MarketMonitorTab *>(
                tabs_->widget(stopIndex));
        if (marketMonitorTab != nullptr) {
          static_cast<void>(marketMonitorTab->prepareForShutdown());
        }
      }
      if (marketUpdater_ != nullptr) {
        marketUpdater_->stop();
      }
      event->accept();
      return;
    }
    event->ignore();
    return;
  }
  for (auto stopIndex = 0; stopIndex < tabs_->count(); ++stopIndex) {
    auto *const marketMonitorTab =
        qobject_cast<frontend::MarketMonitorTab *>(tabs_->widget(stopIndex));
    if (marketMonitorTab != nullptr &&
        !marketMonitorTab->prepareForShutdown()) {
      event->ignore();
      return;
    }
  }
  if (marketUpdater_ != nullptr) {
    marketUpdater_->stop();
  }
  QMainWindow::closeEvent(event);
}

} // namespace bte::app

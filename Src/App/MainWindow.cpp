#include "MainWindow.h"
#include <QDate> // IWYU pragma: keep

#include "Bte/Frontend/BacktestTab.h"
#include "Bte/Frontend/ExecutionSlot.h"
#include "Bte/Frontend/MarketMonitorTab.h"
#include "Bte/Frontend/ReplayTab.h"
#include "Bte/Frontend/ResultsTab.h"
#include "Bte/Frontend/StrategyTab.h"
#include "Bte/Frontend/TradingTab.h"

#include <QApplication>
#include <QCloseEvent>
#include <QComboBox>
#include <QDateEdit>
#include <QMenuBar>
#include <QMessageBox>
#include <QObject>
#include <QPushButton>
#include <QStandardPaths>
#include <QString>
#include <QtCore/Qt>
#include <QtCore/qtenvironmentvariables.h>
#include <QtGui/qaction.h>
#include <QtWidgets/qmenu.h>

#include <memory>
#include <string> // IWYU pragma: keep

namespace bte::app {
namespace {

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
  QMainWindow::closeEvent(event);
}

} // namespace bte::app

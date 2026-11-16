#include "MainWindow.h"

#include "Bte/Frontend/BacktestTab.h"
#include "Bte/Frontend/ReplayTab.h"
#include "Bte/Frontend/ResultsTab.h"
#include "Bte/Frontend/StrategyTab.h"

#include <QAction>
#include <QByteArray>
#include <QComboBox>
#include <QFile>
#include <QLabel>
#include <QMenuBar>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QStandardPaths>
#include <QStatusBar>
#include <QTabWidget>
#include <QTest>

#include <array>
#include <filesystem>

namespace {

class MainWindowTest final : public QObject {
  Q_OBJECT

private slots:
  void initTestCase();
  void mountsBacktestAsTheSelectedApplicationPage();
  void exposesOnlyApprovedApplicationPages();
  void shellShowsOnlyActionableMenuAndNoStaticStatus();
  void libraryPagesExplainCurrentDeliveryStatus();
  void strategyHandoffSelectsBacktestAndPageChangesSaveDraft();
  void resultNavigationSelectsReplayAndPassesExactId();
  void buildInformationShowsLauncherIdentity();
};

void MainWindowTest::initTestCase() {
  QStandardPaths::setTestModeEnabled(true);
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

void MainWindowTest::exposesOnlyApprovedApplicationPages() {
  const bte::app::MainWindow window;

  const auto *tabs = window.findChild<QTabWidget *>("mainTabWidget");
  QVERIFY(tabs != nullptr);
  const auto expectedTabs =
      std::array{QString{"Strategies"}, QString{"Backtest"}, QString{"Results"},
                 QString{"Replay"}};

  QCOMPARE(tabs->count(), static_cast<int>(expectedTabs.size()));
  for (auto index = 0; index < tabs->count(); ++index) {
    QCOMPARE(tabs->tabText(index),
             expectedTabs.at(static_cast<std::size_t>(index)));
  }
}

void MainWindowTest::shellShowsOnlyActionableMenuAndNoStaticStatus() {
  const bte::app::MainWindow window;
  const auto *menuBar = window.findChild<QMenuBar *>();

  QVERIFY(menuBar != nullptr);
  QCOMPARE(menuBar->actions().size(), 1);
  QCOMPARE(menuBar->actions().front()->text(), QString{"&Help"});
  QVERIFY(window.findChild<QStatusBar *>() == nullptr);
}

void MainWindowTest::libraryPagesExplainCurrentDeliveryStatus() {
  const bte::app::MainWindow window;

  const auto *tabs = window.findChild<QTabWidget *>("mainTabWidget");
  QVERIFY(tabs != nullptr);

  const auto *strategies =
      qobject_cast<bte::frontend::StrategyTab *>(tabs->widget(0));
  const auto *results =
      qobject_cast<bte::frontend::ResultsTab *>(tabs->widget(2));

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
  QCOMPARE(status->text(), QString{"Python Strategy draft is ready to run"});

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

void MainWindowTest::resultNavigationSelectsReplayAndPassesExactId() {
  bte::app::MainWindow window;
  auto *tabs = window.findChild<QTabWidget *>("mainTabWidget");
  auto *backtest = window.findChild<bte::frontend::BacktestTab *>();
  auto *replay = window.findChild<bte::frontend::ReplayTab *>();
  auto *results = window.findChild<bte::frontend::ResultsTab *>();
  QVERIFY(tabs != nullptr);
  QVERIFY(backtest != nullptr);
  QVERIFY(replay != nullptr);
  QVERIFY(results != nullptr);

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

} // namespace

QTEST_MAIN(MainWindowTest)

#include "UnitTest_MainWindow.moc"

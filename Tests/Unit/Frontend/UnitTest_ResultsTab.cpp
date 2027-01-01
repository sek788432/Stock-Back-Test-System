#include "Bte/Frontend/ResultsTab.h"

#include "ResultCatalogModel.h"
#include "ResultLibraryRequestsTestHooks.h"
#include "WaitUntil.h"

#include "Bte/Bindings/BacktestSessionVm.h"
#include "Bte/Core/Time.h"
#include "Bte/Data/ReleaseSnapshot.h"
#include "Bte/Results/ResultStore.h"

#include <QAbstractButton>
#include <QAbstractItemModel>
#include <QAbstractItemView>
#include <QApplication>
#include <QByteArray>
#include <QComboBox>
#include <QDateEdit>
#include <QDateTime>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPoint>
#include <QPushButton>
#include <QScrollBar>
#include <QSignalSpy>
#include <QSize>
#include <QSortFilterProxyModel>
#include <QTableView>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextOption>
#include <QTimeZone>
#include <QTimer>
#include <QWidget>
#include <QtCore/qtenvironmentvariables.h>

#include <array>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

void selectResultRow(QTableView *table, const int row) {
  const auto index = table->model()->index(row, 0);
  table->setCurrentIndex(index);
  table->selectRow(row);
}

class ScopedEnvironment final {
public:
  ScopedEnvironment(QByteArray name, const QByteArray &value)
      : name_(std::move(name)),
        previous_(qEnvironmentVariableIsSet(name_.constData())
                      ? std::optional<QByteArray>{qgetenv(name_.constData())}
                      : std::nullopt) {
    qputenv(name_.constData(), value);
  }

  ~ScopedEnvironment() {
    if (previous_.has_value()) {
      qputenv(name_.constData(), *previous_);
    } else {
      qunsetenv(name_.constData());
    }
  }

  ScopedEnvironment(const ScopedEnvironment &) = delete;
  ScopedEnvironment &operator=(const ScopedEnvironment &) = delete;
  ScopedEnvironment(ScopedEnvironment &&) = delete;
  ScopedEnvironment &operator=(ScopedEnvironment &&) = delete;

private:
  QByteArray name_;
  std::optional<QByteArray> previous_;
};

class ResultsTabTest final : public QObject {
  Q_OBJECT

private slots:
  void catalogModelHandlesRunningUnavailableAndInvalidEntries();
  void catalogFiltersKeepExactResultIdentityAndInclusiveDates();
  void emptyLibraryHasNoEnabledResultActions();
  void inaccessibleCatalogDisablesActionsAndRefreshRecovers();
  void recoveryNoticeTracksAccessibleTextAndClearsAfterRefresh();
  void configuredDefaultStoreUsesEnvironmentOverride();
  void corruptResultCannotOpenReplayAndKeepsReadableReason();
  void savedResultDetailsReplayTrashAndRestoreKeepExactId();
  void refreshPreservesSelectionDetailsAndScrollPosition();
  void detailsScrollHandlesLongContentAndPreservesViewportLifecycle();
  void controlsRemainReachableAtThreeWindowSizes();
  void selectedResultDetailsShareWorkspaceAtThreeWindowSizes();
  void resultWorkspaceRegionsHaveAccessibleNames();
};

void ResultsTabTest::catalogModelHandlesRunningUnavailableAndInvalidEntries() {
  using bte::bindings::ResultCatalogEntry;
  using bte::bindings::ResultRunStatus;
  using bte::frontend::ResultCatalogModel;
  using bte::frontend::ResultCatalogProxyModel;

  auto model = ResultCatalogModel{};
  model.setEntries({
      ResultCatalogEntry{.resultId = "running-result",
                         .displayName = "Running result",
                         .canonicalResultHash = {},
                         .status = ResultRunStatus::running,
                         .savedUtcMillis = 0,
                         .available = true,
                         .unavailableReason = {},
                         .strategyId = "sma-crossover",
                         .universe = {"SYN"},
                         .timeframe = "ohlcv-1d",
                         .runRangeStartUtcMillis = 0,
                         .runRangeEndUtcMillis = 86'400'000},
      ResultCatalogEntry{.resultId = "large-timestamp-result",
                         .displayName = "Large timestamp result",
                         .canonicalResultHash = {},
                         .status = ResultRunStatus::completed,
                         .savedUtcMillis = 2'000'000'000'123LL,
                         .available = true,
                         .unavailableReason = {},
                         .strategyId = "sma-crossover",
                         .universe = {"SYN"},
                         .timeframe = "ohlcv-1d",
                         .runRangeStartUtcMillis = 1'999'999'900'000LL,
                         .runRangeEndUtcMillis = 2'000'000'000'000LL},
      ResultCatalogEntry{.resultId = "unavailable-result",
                         .displayName = "Unavailable result",
                         .canonicalResultHash = {},
                         .status = ResultRunStatus::incomplete,
                         .savedUtcMillis = 0,
                         .available = false,
                         .unavailableReason = "artifact is missing",
                         .strategyId = {},
                         .universe = {"SYN"},
                         .timeframe = {},
                         .runRangeStartUtcMillis = 0,
                         .runRangeEndUtcMillis = 0},
      ResultCatalogEntry{.resultId = "blind-manual-result",
                         .displayName = "2024-07-08 practice",
                         .canonicalResultHash = {},
                         .status = ResultRunStatus::completed,
                         .savedUtcMillis = 0,
                         .available = true,
                         .unavailableReason = {},
                         .strategyId = "manual-trading",
                         .universe = {"SYN"},
                         .timeframe = "ohlcv-1h",
                         .runRangeStartUtcMillis = 1'720'000'000'000LL,
                         .runRangeEndUtcMillis = 1'720'003'600'000LL},
  });

  const auto statusIndex =
      model.index(0, static_cast<int>(ResultCatalogModel::Column::status));
  QCOMPARE(model.data(statusIndex).toString(), QString{"Running"});
  const auto timestampIndex =
      model.index(1, static_cast<int>(ResultCatalogModel::Column::resultId));
  QCOMPARE(model.data(timestampIndex, ResultCatalogModel::savedUtcMillisRole)
               .toLongLong(),
           2'000'000'000'123LL);
  QCOMPARE(
      model.data(timestampIndex, ResultCatalogModel::runRangeStartUtcMillisRole)
          .toLongLong(),
      1'999'999'900'000LL);
  QCOMPARE(
      model.data(timestampIndex, ResultCatalogModel::runRangeEndUtcMillisRole)
          .toLongLong(),
      2'000'000'000'000LL);
  const auto unavailableIndex =
      model.index(2, static_cast<int>(ResultCatalogModel::Column::resultId));
  QVERIFY(model.data(unavailableIndex, ResultCatalogModel::universeRole)
              .toStringList()
              .isEmpty());
  QVERIFY(!model.data(QModelIndex{}).isValid());
  QVERIFY(!model
               .headerData(static_cast<int>(ResultCatalogModel::Column::count),
                           Qt::Horizontal, Qt::DisplayRole)
               .isValid());
  const auto tradingIndex =
      model.index(3, static_cast<int>(ResultCatalogModel::Column::name));
  QCOMPARE(model.data(tradingIndex).toString(),
           QString{"Simulated Trading Session"});
  QCOMPARE(
      model.data(tradingIndex, ResultCatalogModel::runRangeStartUtcMillisRole)
          .toLongLong(),
      0LL);
  QCOMPARE(
      model.data(tradingIndex, ResultCatalogModel::runRangeEndUtcMillisRole)
          .toLongLong(),
      0LL);

  auto proxy = ResultCatalogProxyModel{};
  proxy.setSourceModel(&model);
  proxy.setRunDateRangeFilter(true, QDate{1970, 1, 1}, QDate{1970, 1, 1});
  QCOMPARE(proxy.rowCount(), 1);
  QCOMPARE(proxy.index(0, 0).data().toString(), QString{"Running result"});
}

void ResultsTabTest::inaccessibleCatalogDisablesActionsAndRefreshRecovers() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto root = std::filesystem::path{directory.path().toStdString()};
  const auto blockedStore = root / "BlockedStore";
  {
    std::ofstream blocked{blockedStore};
    blocked << "not a result-store directory";
    QVERIFY(blocked.good());
  }
  bte::frontend::ResultsTab tab{blockedStore, root / "Data"};
  auto *table = tab.findChild<QTableView *>("resultsTable");
  auto *status = tab.findChild<QLabel *>("resultsStatusLabel");
  QVERIFY(table != nullptr);
  QVERIFY(status != nullptr);
  QVERIFY(bte::test::waitUntil(
      [&] { return status->text().startsWith("Cannot load results"); }));
  QCOMPARE(table->model()->rowCount(), 0);
  for (const auto *name :
       {"resultsViewDetailsButton", "resultsOpenReplayButton",
        "resultsRenameButton", "resultsMoveToTrashButton",
        "resultsRestoreButton"}) {
    auto *button = tab.findChild<QPushButton *>(name);
    QVERIFY(button != nullptr);
    QVERIFY2(!button->isEnabled(), name);
  }
  QSignalSpy opened{&tab, &bte::frontend::ResultsTab::openResultInReplay};
  QVERIFY(std::filesystem::remove(blockedStore));
  tab.refresh();
  QVERIFY(bte::test::waitUntil(
      [&] { return status->text() == "No results in this location."; }));
  QCOMPARE(table->model()->rowCount(), 0);
  QCOMPARE(opened.count(), 0);
  QVERIFY(std::filesystem::is_directory(blockedStore));
}

void ResultsTabTest::recoveryNoticeTracksAccessibleTextAndClearsAfterRefresh() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto root = std::filesystem::path{directory.path().toStdString()};
  const auto resultId = std::string(32, 'f');
  const auto staging = root / "Results" / "Staging" / (resultId + ".bteresult");
  std::filesystem::create_directories(staging.parent_path());
  {
    std::ofstream legacy{staging};
    legacy << "preserved legacy artifact";
    QVERIFY(legacy.good());
  }

  bte::frontend::ResultsTab tab{root / "Results", root / "Data"};
  auto *notice = tab.findChild<QLabel *>("resultsRecoveryNoticesLabel");
  QVERIFY(notice != nullptr);
  QVERIFY(bte::test::waitUntil([&] {
    return notice->text().contains(QString::fromStdString(resultId));
  }));
  QCOMPARE(notice->accessibleName(), notice->text());

  QVERIFY(std::filesystem::remove(staging));
  tab.refresh();
  QVERIFY(bte::test::waitUntil([&] { return notice->isHidden(); }));
  QVERIFY(notice->text().isEmpty());
  QVERIFY(notice->accessibleName().isEmpty());
}

void ResultsTabTest::controlsRemainReachableAtThreeWindowSizes() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto root = std::filesystem::path{directory.path().toStdString()};
  bte::frontend::ResultsTab tab{root / "Results", root / "Data"};
  const auto controls = std::array{
      "resultsLocationCombo",        "resultsRefreshButton",
      "resultsViewDetailsButton",    "resultsOpenReplayButton",
      "resultsRenameButton",         "resultsMoveToTrashButton",
      "resultsRestoreButton",        "resultsSearchEdit",
      "resultsStrategyFilterCombo",  "resultsUniverseFilterEdit",
      "resultsTimeframeFilterCombo", "resultsStatusFilterCombo",
      "resultsDateFilterCombo",      "resultsFromDateEdit",
      "resultsToDateEdit",           "resultsRunDateFilterCombo",
      "resultsRunFromDateEdit",      "resultsRunToDateEdit",
  };
  for (const auto &size :
       {QSize{1024, 768}, QSize{1440, 900}, QSize{1920, 1080}}) {
    tab.resize(size);
    tab.show();
    QApplication::processEvents();
    for (const auto *name : controls) {
      auto *control = tab.findChild<QWidget *>(name);
      QVERIFY(control != nullptr);
      const auto topLeft = control->mapTo(&tab, QPoint{});
      QVERIFY2(topLeft.x() >= 0 && topLeft.y() >= 0, name);
      QVERIFY2(topLeft.x() + control->width() <= tab.width(), name);
      QVERIFY2(topLeft.y() + control->height() <= tab.height(), name);
    }
  }
}

void ResultsTabTest::selectedResultDetailsShareWorkspaceAtThreeWindowSizes() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto root = std::filesystem::path{directory.path().toStdString()};
  bte::frontend::ResultsTab tab{root / "Results", root / "Data"};
  tab.resize(1024, 768);
  tab.show();
  QVERIFY(QTest::qWaitForWindowExposed(&tab));

  auto *table = tab.findChild<QTableView *>("resultsTable");
  auto *detailsPanel = tab.findChild<QWidget *>("resultsDetailsPanel");
  auto *detailsEditor =
      tab.findChild<QPlainTextEdit *>("resultsDetailsTextEdit");
  QVERIFY(table != nullptr);
  QVERIFY(detailsPanel != nullptr);
  QVERIFY(detailsEditor != nullptr);
  QCOMPARE(detailsEditor->accessibleName(), QString{"Selected result details"});
  QCOMPARE(detailsEditor->horizontalScrollBarPolicy(), Qt::ScrollBarAlwaysOff);
  QCOMPARE(detailsEditor->verticalScrollBarPolicy(), Qt::ScrollBarAsNeeded);

  for (const auto &size :
       {QSize{1024, 768}, QSize{1200, 800}, QSize{1440, 900}}) {
    tab.resize(size);
    QApplication::processEvents();
    const auto tablePosition = table->mapTo(&tab, QPoint{});
    const auto detailsPosition = detailsPanel->mapTo(&tab, QPoint{});
    QVERIFY2(detailsPosition.x() >= tablePosition.x() + table->width(),
             "Result details must appear beside the list");
    QVERIFY2(detailsPanel->width() >= 220,
             "The contextual details pane must remain readable");
    QVERIFY(detailsEditor->isVisible());
    QCOMPARE(detailsEditor->verticalScrollBar()->maximum(), 0);
    QCOMPARE(table->horizontalScrollBar()->maximum(), 0);
  }
}

void ResultsTabTest::resultWorkspaceRegionsHaveAccessibleNames() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto root = std::filesystem::path{directory.path().toStdString()};
  bte::frontend::ResultsTab tab{root / "Results", root / "Data"};

  auto *workspace = tab.findChild<QWidget *>("resultsWorkspaceSplitter");
  auto *table = tab.findChild<QTableView *>("resultsTable");
  QVERIFY(workspace != nullptr);
  QVERIFY(table != nullptr);
  QCOMPARE(workspace->accessibleName(), QString{"Results workspace"});
  QCOMPARE(table->accessibleName(), QString{"Saved results list"});
}

void ResultsTabTest::emptyLibraryHasNoEnabledResultActions() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto root = std::filesystem::path{directory.path().toStdString()};
  bte::frontend::ResultsTab tab{root / "Results", root / "Data"};

  auto *table = tab.findChild<QTableView *>("resultsTable");
  auto *view = tab.findChild<QPushButton *>("resultsViewDetailsButton");
  auto *open = tab.findChild<QPushButton *>("resultsOpenReplayButton");
  auto *remove = tab.findChild<QPushButton *>("resultsMoveToTrashButton");
  auto *rename = tab.findChild<QPushButton *>("resultsRenameButton");
  auto *dateFilter = tab.findChild<QComboBox *>("resultsDateFilterCombo");
  auto *fromDate = tab.findChild<QDateEdit *>("resultsFromDateEdit");
  auto *toDate = tab.findChild<QDateEdit *>("resultsToDateEdit");
  auto *runDateFilter = tab.findChild<QComboBox *>("resultsRunDateFilterCombo");
  auto *runFromDate = tab.findChild<QDateEdit *>("resultsRunFromDateEdit");
  auto *runToDate = tab.findChild<QDateEdit *>("resultsRunToDateEdit");
  QVERIFY(table != nullptr);
  QVERIFY(view != nullptr);
  QVERIFY(open != nullptr);
  QVERIFY(remove != nullptr);
  QVERIFY(rename != nullptr);
  QVERIFY(dateFilter && fromDate && toDate && runDateFilter && runFromDate &&
          runToDate);
  QVERIFY(bte::test::waitUntil(
      [&] { return (table->model()->rowCount()) == (0); }));
  QCOMPARE(table->model()->rowCount(), 0);
  QVERIFY(!view->isEnabled());
  QVERIFY(!open->isEnabled());
  QVERIFY(!remove->isEnabled());
  QVERIFY(!rename->isEnabled());
  const auto savedDateBefore = QDateTime::currentDateTimeUtc().date();
  dateFilter->setCurrentIndex(1);
  const auto savedDateAfter = QDateTime::currentDateTimeUtc().date();
  QCOMPARE(fromDate->date(), toDate->date());
  QVERIFY(fromDate->date() == savedDateBefore ||
          fromDate->date() == savedDateAfter);
  const auto runDateBefore = QDateTime::currentDateTimeUtc().date();
  runDateFilter->setCurrentIndex(1);
  const auto runDateAfter = QDateTime::currentDateTimeUtc().date();
  QCOMPARE(runFromDate->date(), runToDate->date());
  QVERIFY(runFromDate->date() == runDateBefore ||
          runFromDate->date() == runDateAfter);
  emit view->clicked();
  emit rename->clicked();
  emit remove->clicked();
  auto *restore = tab.findChild<QPushButton *>("resultsRestoreButton");
  QVERIFY(restore != nullptr);
  emit restore->clicked();
  QCOMPARE(table->model()->rowCount(), 0);
}

void ResultsTabTest::catalogFiltersKeepExactResultIdentityAndInclusiveDates() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto root = std::filesystem::path{directory.path().toStdString()};
  std::filesystem::create_directories(root / "Source");
  std::ofstream source{root / "Source" / "SYN.csv"};
  source << "symbol,ts,open,high,low,close,volume,schemaName\n"
            "SYN,2024-01-01 09:00:00+00:00,100,102,99,101,1200,ohlcv-1h\n"
            "SYN,2024-01-01 10:00:00+00:00,101,103,100,102,1300,ohlcv-1h\n";
  source.close();
  const auto built = bte::data::buildReleaseSnapshot({
      .sourceDirectory = root / "Source",
      .storeDirectory = root / "Data",
      .symbols = {"SYN"},
      .rowsPerSegment = 2,
      .calendarHash = std::string(64, 'a'),
      .splitManifestHash = std::string(64, 'b'),
  });
  QVERIFY2(built.ok(), built.error().message.c_str());
  auto store = bte::results::ResultStore::open(root / "Store", root / "Data");
  QVERIFY2(store.ok(), store.error().message.c_str());

  std::vector<std::string> resultIds;
  for (auto index = 0; index < 2; ++index) {
    const auto run = bte::bindings::runPersistedBacktestConfiguration(
        {.symbol = "SYN",
         .schema = "ohlcv-1h",
         .startDate = QDate{2024, 1, 1},
         .endDate = QDate{2024, 1, 2},
         .initialCapital = 2'000.0 + static_cast<double>(index),
         .quantityShares = 1,
         .selectableStrategy = {},
         .snapshotId = {}},
        {.resultStore = root / "Store",
         .dataStore = root / "Data",
         .snapshotId = built.value().snapshotId,
         .strategyHash = std::string(64, 'c')});
    QVERIFY2(run.ok(), run.error().message.c_str());
    const auto published = store.value()->publishDraft(run.value().resultId);
    QVERIFY2(published.ok(), published.error().message.c_str());
    const auto renamed =
        store.value()->renameResult(run.value().resultId, "Quarterly momentum");
    QVERIFY2(renamed.ok(), renamed.error().message.c_str());
    resultIds.push_back(run.value().resultId);
  }
  const auto corruptId = std::string(32, 'd');
  std::ofstream corrupt{root / "Store" / "Results" /
                        (corruptId + ".bteresult")};
  corrupt << "not a Result database";
  corrupt.close();

  bte::frontend::ResultsTab tab{root / "Store", root / "Data"};
  tab.resize(1200, 800);
  tab.show();
  QVERIFY(QTest::qWaitForWindowExposed(&tab));
  auto *table = tab.findChild<QTableView *>("resultsTable");
  auto *search = tab.findChild<QLineEdit *>("resultsSearchEdit");
  auto *strategyFilter =
      tab.findChild<QComboBox *>("resultsStrategyFilterCombo");
  auto *universeFilter =
      tab.findChild<QLineEdit *>("resultsUniverseFilterEdit");
  auto *timeframeFilter =
      tab.findChild<QComboBox *>("resultsTimeframeFilterCombo");
  auto *statusFilter = tab.findChild<QComboBox *>("resultsStatusFilterCombo");
  auto *dateFilter = tab.findChild<QComboBox *>("resultsDateFilterCombo");
  auto *fromDate = tab.findChild<QDateEdit *>("resultsFromDateEdit");
  auto *toDate = tab.findChild<QDateEdit *>("resultsToDateEdit");
  auto *runDateFilter = tab.findChild<QComboBox *>("resultsRunDateFilterCombo");
  auto *runFromDate = tab.findChild<QDateEdit *>("resultsRunFromDateEdit");
  auto *runToDate = tab.findChild<QDateEdit *>("resultsRunToDateEdit");
  auto *view = tab.findChild<QPushButton *>("resultsViewDetailsButton");
  auto *open = tab.findChild<QPushButton *>("resultsOpenReplayButton");
  auto *details = tab.findChild<QPlainTextEdit *>("resultsDetailsTextEdit");
  auto *status = tab.findChild<QLabel *>("resultsStatusLabel");
  QVERIFY(table && search && strategyFilter && universeFilter &&
          timeframeFilter && statusFilter && dateFilter && fromDate && toDate &&
          runDateFilter && runFromDate && runToDate && view && open &&
          details && status);
  QVERIFY(bte::test::waitUntil([&] { return status->text() == "3 results"; }));
  auto *proxy = qobject_cast<QSortFilterProxyModel *>(table->model());
  QVERIFY(proxy != nullptr);
  QCOMPARE(proxy->rowCount(), 3);
  QCOMPARE(search->accessibleName(), QString{"Search results by name or ID"});
  QCOMPARE(strategyFilter->accessibleName(),
           QString{"Filter results by Strategy"});
  QCOMPARE(universeFilter->accessibleName(),
           QString{"Filter results by universe or symbol"});
  QCOMPARE(timeframeFilter->accessibleName(),
           QString{"Filter results by timeframe"});
  QCOMPARE(runDateFilter->accessibleName(),
           QString{"Filter results by UTC run date"});
  QCOMPARE(strategyFilter->count(), 2);
  QCOMPARE(timeframeFilter->count(), 2);
  strategyFilter->setCurrentIndex(1);
  QCOMPARE(proxy->rowCount(), 2);
  universeFilter->setText("syn");
  QCOMPARE(proxy->rowCount(), 2);
  universeFilter->setText("missing-symbol");
  QCOMPARE(proxy->rowCount(), 0);
  universeFilter->clear();
  timeframeFilter->setCurrentIndex(1);
  QCOMPARE(proxy->rowCount(), 2);
  const auto openedMetadata = store.value()->openResult(resultIds.front());
  QVERIFY2(openedMetadata.ok(), openedMetadata.error().message.c_str());
  const auto runStartDate =
      QDateTime::fromMSecsSinceEpoch(
          bte::core::time::toUnixMillis(
              openedMetadata.value().descriptor.range.start),
          QTimeZone::UTC)
          .date();
  const auto runLastIncludedDate =
      QDateTime::fromMSecsSinceEpoch(
          bte::core::time::toUnixMillis(
              openedMetadata.value().descriptor.range.end) -
              1,
          QTimeZone::UTC)
          .date();
  runDateFilter->setCurrentText("Custom range");
  QVERIFY(runFromDate->isEnabled());
  QVERIFY(runToDate->isEnabled());
  runFromDate->setDate(runStartDate);
  runToDate->setDate(runStartDate);
  QCOMPARE(proxy->rowCount(), 2);
  runFromDate->setDate(runLastIncludedDate.addDays(1));
  runToDate->setDate(runLastIncludedDate.addDays(1));
  QCOMPARE(proxy->rowCount(), 0);
  runFromDate->setDate(runStartDate);
  runToDate->setDate(runLastIncludedDate);
  QCOMPARE(proxy->rowCount(), 2);
  runDateFilter->setCurrentText("Any date");
  strategyFilter->setCurrentIndex(0);
  timeframeFilter->setCurrentIndex(0);
  QCOMPARE(proxy->rowCount(), 3);

  search->setText("MOMENTUM");
  QCOMPARE(proxy->rowCount(), 2);
  search->setText(QString::fromStdString(resultIds.front().substr(5, 8)));
  QCOMPARE(proxy->rowCount(), 1);
  auto selected = proxy->index(0, 0);
  table->setCurrentIndex(selected);
  table->selectionModel()->select(selected,
                                  QItemSelectionModel::ClearAndSelect |
                                      QItemSelectionModel::Rows);
  QVERIFY(open->isEnabled());
  QSignalSpy openRequested{&tab,
                           &bte::frontend::ResultsTab::openResultInReplay};
  open->click();
  QCOMPARE(openRequested.count(), 1);
  QCOMPARE(openRequested.last().first().toString(),
           QString::fromStdString(resultIds.front()));
  view->click();
  QVERIFY(bte::test::waitUntil([&] {
    return details->toPlainText().contains(
        QString::fromStdString(resultIds.front()));
  }));

  tab.refresh();
  QVERIFY(bte::test::waitUntil([&] {
    return status->text() == "1 of 3 results" &&
           table->currentIndex().isValid();
  }));
  QCOMPARE(table->currentIndex().data(Qt::UserRole).toString(),
           QString::fromStdString(resultIds.front()));

  statusFilter->setCurrentText("Failed");
  QCOMPARE(proxy->rowCount(), 0);
  QVERIFY(!open->isEnabled());
  QCOMPARE(details->toPlainText(),
           QString{"Select a result to view its details."});
  statusFilter->setCurrentText("Completed");
  QCOMPARE(proxy->rowCount(), 1);

  dateFilter->setCurrentText("Custom range");
  QVERIFY(fromDate->isEnabled());
  QVERIFY(toDate->isEnabled());
  const auto savedDate =
      QDateTime::fromString(table->model()->index(0, 1).data().toString(),
                            Qt::ISODate)
          .date();
  QVERIFY(savedDate.isValid());
  fromDate->setDate(savedDate);
  toDate->setDate(savedDate);
  QCOMPARE(proxy->rowCount(), 1);
  fromDate->setDate(savedDate.addDays(1));
  toDate->setDate(savedDate.addDays(1));
  QCOMPARE(proxy->rowCount(), 0);
  QVERIFY(!open->isEnabled());

  dateFilter->setCurrentText("Any date");
  search->setText(QString::fromStdString(resultIds.front().substr(5, 8)));
  QCOMPARE(proxy->rowCount(), 1);
  selected = proxy->index(0, 0);
  table->setCurrentIndex(selected);
  table->selectionModel()->select(selected,
                                  QItemSelectionModel::ClearAndSelect |
                                      QItemSelectionModel::Rows);
  view->click();
  QVERIFY(bte::test::waitUntil([&] {
    return details->toPlainText().contains(
        QString::fromStdString(resultIds.front()));
  }));
  QVERIFY(store.value()->moveToTrash(resultIds.front()).ok());
  tab.refresh();
  QVERIFY(bte::test::waitUntil([&] {
    return status->text() == "No results match the current filters.";
  }));
  QCOMPARE(proxy->rowCount(), 0);
  QCOMPARE(details->toPlainText(),
           QString{"Select a result to view its details."});
  QVERIFY(!open->isEnabled());
  search->clear();
  statusFilter->setCurrentText("Unknown");
  QCOMPARE(proxy->rowCount(), 1);
  selected = proxy->index(0, 0);
  table->setCurrentIndex(selected);
  table->selectionModel()->select(selected,
                                  QItemSelectionModel::ClearAndSelect |
                                      QItemSelectionModel::Rows);
  QVERIFY(!open->isEnabled());
  QCOMPARE(table->model()->index(0, 3).data().toString(), QString{"Unknown"});
  QVERIFY(
      table->model()->index(0, 4).data().toString().startsWith("Unavailable"));
  QCOMPARE(details->toPlainText(), QString{"Selected result is unavailable."});
}

void ResultsTabTest::refreshPreservesSelectionDetailsAndScrollPosition() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto root = std::filesystem::path{directory.path().toStdString()};
  std::filesystem::create_directories(root / "Source");
  std::ofstream source{root / "Source" / "SYN.csv"};
  source << "symbol,ts,open,high,low,close,volume,schemaName\n"
            "SYN,2024-01-01 09:00:00+00:00,100,102,99,101,1200,ohlcv-1h\n"
            "SYN,2024-01-01 10:00:00+00:00,101,103,100,102,1300,ohlcv-1h\n"
            "SYN,2024-01-01 11:00:00+00:00,102,104,101,103,1400,ohlcv-1h\n";
  source.close();
  const auto built = bte::data::buildReleaseSnapshot({
      .sourceDirectory = root / "Source",
      .storeDirectory = root / "Data",
      .symbols = {"SYN"},
      .rowsPerSegment = 2,
      .calendarHash = std::string(64, 'a'),
      .splitManifestHash = std::string(64, 'b'),
  });
  QVERIFY2(built.ok(), built.error().message.c_str());
  auto store = bte::results::ResultStore::open(root / "Store", root / "Data");
  QVERIFY2(store.ok(), store.error().message.c_str());

  constexpr auto resultCount = 32;
  for (auto index = 0; index < resultCount; ++index) {
    const auto run = bte::bindings::runPersistedBacktestConfiguration(
        {.symbol = "SYN",
         .schema = "ohlcv-1h",
         .startDate = QDate{2024, 1, 1},
         .endDate = QDate{2024, 1, 2},
         .initialCapital = 2'000.0 + static_cast<double>(index),
         .quantityShares = 1,
         .selectableStrategy = {},
         .snapshotId = {}},
        {.resultStore = root / "Store",
         .dataStore = root / "Data",
         .snapshotId = built.value().snapshotId,
         .strategyHash = std::string(64, 'c')});
    QVERIFY2(run.ok(), run.error().message.c_str());
    const auto published = store.value()->publishDraft(run.value().resultId);
    QVERIFY2(published.ok(), published.error().message.c_str());
  }

  bte::frontend::ResultsTab tab{root / "Store", root / "Data"};
  tab.resize(1024, 768);
  tab.show();
  QVERIFY(QTest::qWaitForWindowExposed(&tab));
  auto *table = tab.findChild<QTableView *>("resultsTable");
  auto *view = tab.findChild<QPushButton *>("resultsViewDetailsButton");
  auto *details = tab.findChild<QPlainTextEdit *>("resultsDetailsTextEdit");
  auto *status = tab.findChild<QLabel *>("resultsStatusLabel");
  QVERIFY(table && view && details && status);
  QVERIFY(bte::test::waitUntil([&] {
    return table->model()->rowCount() == resultCount &&
           status->text() == QString{"32 results"};
  }));

  const auto targetRow = resultCount - 2;
  const auto selected = table->model()->index(targetRow, 0);
  QVERIFY(selected.isValid());
  const auto selectedId = table->model()->index(targetRow, 2).data().toString();
  table->setCurrentIndex(table->model()->index(targetRow, 0));
  selectResultRow(table, targetRow);
  table->scrollTo(selected, QAbstractItemView::PositionAtBottom);
  QApplication::processEvents();
  const auto previousScroll = table->verticalScrollBar()->value();
  QVERIFY(previousScroll > 0);

  view->click();
  QVERIFY(bte::test::waitUntil(
      [&] { return details->toPlainText().contains(selectedId); }));
  const auto previousDetails = details->toPlainText();
  QSignalSpy cellChanges{table->model(), &QAbstractItemModel::dataChanged};
  QSignalSpy rowRemovals{table->model(),
                         &QAbstractItemModel::rowsAboutToBeRemoved};
  QSignalSpy rowInsertions{table->model(),
                           &QAbstractItemModel::rowsAboutToBeInserted};
  tab.refresh();
  QVERIFY(bte::test::waitUntil([&] {
    return status->text() == QString{"32 results"} &&
           table->currentIndex().row() >= 0 && view->isEnabled();
  }));
  QCOMPARE(
      table->model()->index(table->currentIndex().row(), 2).data().toString(),
      selectedId);
  QCOMPARE(details->toPlainText(), previousDetails);
  QCOMPARE(table->verticalScrollBar()->value(), previousScroll);
  QCOMPARE(cellChanges.count(), 0);
  QCOMPARE(rowRemovals.count(), 0);
  QCOMPARE(rowInsertions.count(), 0);

  bte::bindings::testing::throwNextLibraryRequest();
  tab.refresh();
  QVERIFY(bte::test::waitUntil(
      [&] { return status->text().startsWith("Cannot load results"); }));
  QCOMPARE(table->model()->rowCount(), resultCount);
  QCOMPARE(
      table->model()->index(table->currentIndex().row(), 2).data().toString(),
      selectedId);
  QCOMPARE(details->toPlainText(), previousDetails);
  QCOMPARE(table->verticalScrollBar()->value(), previousScroll);
  for (const auto *action :
       {"resultsViewDetailsButton", "resultsOpenReplayButton",
        "resultsRenameButton", "resultsMoveToTrashButton",
        "resultsRestoreButton"}) {
    const auto *button = tab.findChild<QPushButton *>(action);
    QVERIFY(button != nullptr);
    QVERIFY2(!button->isEnabled(), action);
  }
  tab.refresh();
  QVERIFY(bte::test::waitUntil([&] {
    return status->text() == QString{"32 results"} && view->isEnabled();
  }));
  QCOMPARE(
      table->model()->index(table->currentIndex().row(), 2).data().toString(),
      selectedId);
  QCOMPARE(details->toPlainText(), previousDetails);
  QCOMPARE(table->verticalScrollBar()->value(), previousScroll);

  const auto replacementRow = targetRow - 1;
  const auto replacementId =
      table->model()->index(replacementRow, 2).data().toString();
  tab.refresh();
  QCOMPARE(status->text(), QString{"Loading results…"});
  selectResultRow(table, replacementRow);
  QCOMPARE(
      table->model()->index(table->currentIndex().row(), 2).data().toString(),
      replacementId);
  QCOMPARE(details->toPlainText(),
           QString{"Select View Details to inspect this result."});
  QVERIFY(bte::test::waitUntil([&] {
    return status->text() == QString{"32 results"} && view->isEnabled();
  }));
  QCOMPARE(
      table->model()->index(table->currentIndex().row(), 2).data().toString(),
      replacementId);
  QCOMPARE(details->toPlainText(),
           QString{"Select View Details to inspect this result."});
  view->click();
  QVERIFY(bte::test::waitUntil(
      [&] { return details->toPlainText().contains(replacementId); }));
}

void ResultsTabTest::
    detailsScrollHandlesLongContentAndPreservesViewportLifecycle() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto root = std::filesystem::path{directory.path().toStdString()};
  std::filesystem::create_directories(root / "Source");
  std::ofstream source{root / "Source" / "SYN.csv"};
  source << "symbol,ts,open,high,low,close,volume,schemaName\n"
            "SYN,2024-01-01 09:00:00+00:00,100,102,99,101,1200,ohlcv-1h\n"
            "SYN,2024-01-01 10:00:00+00:00,101,103,100,102,1300,ohlcv-1h\n"
            "SYN,2024-01-01 11:00:00+00:00,102,104,101,103,1400,ohlcv-1h\n";
  source.close();
  const auto built = bte::data::buildReleaseSnapshot({
      .sourceDirectory = root / "Source",
      .storeDirectory = root / "Data",
      .symbols = {"SYN"},
      .rowsPerSegment = 2,
      .calendarHash = std::string(64, 'a'),
      .splitManifestHash = std::string(64, 'b'),
  });
  QVERIFY2(built.ok(), built.error().message.c_str());
  const auto run = bte::bindings::runPersistedBacktestConfiguration(
      {.symbol = "SYN",
       .schema = "ohlcv-1h",
       .startDate = QDate{2024, 1, 1},
       .endDate = QDate{2024, 1, 2},
       .initialCapital = 2'000,
       .quantityShares = 1,
       .selectableStrategy = {},
       .snapshotId = {}},
      {.resultStore = root / "Store",
       .dataStore = root / "Data",
       .snapshotId = built.value().snapshotId,
       .strategyHash = std::string(64, 'c')});
  QVERIFY2(run.ok(), run.error().message.c_str());
  auto store = bte::results::ResultStore::open(root / "Store", root / "Data");
  QVERIFY2(store.ok(), store.error().message.c_str());
  const auto normal = store.value()->publishDraft(run.value().resultId);
  QVERIFY2(normal.ok(), normal.error().message.c_str());
  const auto opened = store.value()->openResult(run.value().resultId);
  QVERIFY2(opened.ok(), opened.error().message.c_str());

  auto firstReason = std::string{"FIRST-DIAGNOSTIC-START\n"};
  auto secondReason = std::string{"SECOND-DIAGNOSTIC-START\n"};
  const auto longToken = std::string(128, 'W');
  for (auto line = 0; line < 80; ++line) {
    firstReason.append("First diagnostic detail line\n");
    secondReason.append("Second diagnostic detail line\n");
  }
  firstReason.append(longToken);
  firstReason.append("\n");
  firstReason.append("FINAL-FIRST-DIAGNOSTIC-LINE");
  secondReason.append("FINAL-SECOND-DIAGNOSTIC-LINE");
  auto firstWriter = store.value()->begin(opened.value().descriptor);
  QVERIFY2(firstWriter.ok(), firstWriter.error().message.c_str());
  const auto firstFailure = firstWriter.value()->finalizeAndPromote(
      bte::results::RunStatus::failed, {}, firstReason);
  QVERIFY2(firstFailure.ok(), firstFailure.error().message.c_str());
  auto secondWriter = store.value()->begin(opened.value().descriptor);
  QVERIFY2(secondWriter.ok(), secondWriter.error().message.c_str());
  const auto secondFailure = secondWriter.value()->finalizeAndPromote(
      bte::results::RunStatus::failed, {}, secondReason);
  QVERIFY2(secondFailure.ok(), secondFailure.error().message.c_str());

  bte::frontend::ResultsTab tab{root / "Store", root / "Data"};
  tab.resize(1440, 900);
  tab.show();
  QVERIFY(QTest::qWaitForWindowExposed(&tab));
  auto *table = tab.findChild<QTableView *>("resultsTable");
  auto *view = tab.findChild<QPushButton *>("resultsViewDetailsButton");
  auto *details = tab.findChild<QPlainTextEdit *>("resultsDetailsTextEdit");
  auto *status = tab.findChild<QLabel *>("resultsStatusLabel");
  QVERIFY(table != nullptr);
  QVERIFY(view != nullptr);
  QVERIFY(details != nullptr);
  QVERIFY(status != nullptr);
  QCOMPARE(details->accessibleName(), QString{"Selected result details"});
  QCOMPARE(details->focusPolicy(), Qt::StrongFocus);
  QCOMPARE(details->horizontalScrollBarPolicy(), Qt::ScrollBarAlwaysOff);
  QCOMPARE(details->verticalScrollBarPolicy(), Qt::ScrollBarAsNeeded);
  QVERIFY(details->isReadOnly());
  QCOMPARE(details->lineWrapMode(), QPlainTextEdit::WidgetWidth);
  QCOMPARE(details->wordWrapMode(), QTextOption::WrapAtWordBoundaryOrAnywhere);
  QCOMPARE(details->tabChangesFocus(), true);
  auto *scrollBar = details->verticalScrollBar();
  QVERIFY(
      bte::test::waitUntil([&] { return table->model()->rowCount() == 3; }));

  const auto rowForId = [table](const std::string &resultId) {
    for (auto row = 0; row < table->model()->rowCount(); ++row) {
      if (table->model()->index(row, 2).data().toString() ==
          QString::fromStdString(resultId)) {
        return row;
      }
    }
    return -1;
  };
  const auto normalRow = rowForId(run.value().resultId);
  const auto firstRow = rowForId(firstFailure.value().resultId);
  const auto secondRow = rowForId(secondFailure.value().resultId);
  QVERIFY(normalRow >= 0);
  QVERIFY(firstRow >= 0);
  QVERIFY(secondRow >= 0);

  selectResultRow(table, normalRow);
  view->click();
  QVERIFY(bte::test::waitUntil(
      [&] { return details->toPlainText().contains("Symbol: SYN"); }));
  QCOMPARE(scrollBar->maximum(), 0);

  selectResultRow(table, firstRow);
  QCOMPARE(scrollBar->value(), 0);
  view->click();
  QVERIFY(bte::test::waitUntil([&] {
    return details->toPlainText().contains("FIRST-DIAGNOSTIC-START") &&
           details->toPlainText().endsWith("FINAL-FIRST-DIAGNOSTIC-LINE");
  }));
  tab.resize(1024, 768);
  QApplication::processEvents();
  QVERIFY(scrollBar->maximum() > 0);
  const auto tokenText = QString::fromStdString(longToken);
  const auto tokenPosition =
      static_cast<int>(details->toPlainText().indexOf(tokenText));
  QVERIFY(tokenPosition >= 0);
  auto tokenCursor = details->textCursor();
  tokenCursor.setPosition(tokenPosition);
  details->setTextCursor(tokenCursor);
  details->ensureCursorVisible();
  QApplication::processEvents();
  QCOMPARE(tokenCursor.block().text(), tokenText);
  QVERIFY(tokenCursor.block().layout()->lineCount() > 1);
  details->verticalScrollBar()->setValue(0);
  QCOMPARE(details->horizontalScrollBar()->maximum(), 0);
  details->setFocus();
  QCOMPARE(QApplication::focusWidget(), details);
  for (auto page = 0; page < 4; ++page) {
    QTest::keyClick(details, Qt::Key_PageDown);
  }
  QVERIFY(bte::test::waitUntil(
      [&] { return scrollBar->value() == scrollBar->maximum(); }));
  for (auto page = 0; page < 4; ++page) {
    QTest::keyClick(details, Qt::Key_PageUp);
  }
  QVERIFY(bte::test::waitUntil([&] { return scrollBar->value() == 0; }));

  scrollBar->setValue(scrollBar->maximum());
  const auto previousDetails = details->toPlainText();
  const auto previousScroll = scrollBar->value();
  tab.refresh();
  QVERIFY(bte::test::waitUntil([&] {
    return status->text() == "3 results" && table->model()->rowCount() == 3 &&
           table->currentIndex().row() >= 0 && view->isEnabled() &&
           details->toPlainText() == previousDetails;
  }));
  QCOMPARE(
      table->model()->index(table->currentIndex().row(), 2).data().toString(),
      QString::fromStdString(firstFailure.value().resultId));
  QCOMPARE(scrollBar->value(), previousScroll);

  const auto secondRowAfterRefresh = rowForId(secondFailure.value().resultId);
  QVERIFY(secondRowAfterRefresh >= 0);
  selectResultRow(table, secondRowAfterRefresh);
  QCOMPARE(details->toPlainText(),
           QString{"Select View Details to inspect this result."});
  QCOMPARE(scrollBar->value(), 0);
  view->click();
  QVERIFY(bte::test::waitUntil([&] {
    return details->toPlainText().contains("SECOND-DIAGNOSTIC-START") &&
           details->toPlainText().endsWith("FINAL-SECOND-DIAGNOSTIC-LINE");
  }));
  QCOMPARE(scrollBar->value(), 0);
}

void ResultsTabTest::configuredDefaultStoreUsesEnvironmentOverride() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto root = std::filesystem::path{directory.path().toStdString()};
  ScopedEnvironment resultsRoot{
      "BTE_RESULT_STORE", QByteArray::fromStdString((root / "Store").string())};
  ScopedEnvironment dataRoot{
      "BTE_DATA_STORE", QByteArray::fromStdString((root / "Data").string())};
  bte::frontend::ResultsTab tab;
  auto *table = tab.findChild<QTableView *>("resultsTable");
  auto *status = tab.findChild<QLabel *>("resultsStatusLabel");
  QVERIFY(table != nullptr);
  QVERIFY(status != nullptr);
  QVERIFY(bte::test::waitUntil([&] {
    return (status->text()) == (QString{"No results in this location."});
  }));
  QCOMPARE(status->text(), QString{"No results in this location."});
  QVERIFY(std::filesystem::is_directory(root / "Store" / "Results"));
}

void ResultsTabTest::corruptResultCannotOpenReplayAndKeepsReadableReason() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto root = std::filesystem::path{directory.path().toStdString()};
  auto store = bte::results::ResultStore::open(root / "Store", root / "Data");
  QVERIFY2(store.ok(), store.error().message.c_str());
  const auto corruptId = std::string(32, 'd');
  std::ofstream corrupt{root / "Store" / "Results" /
                        (corruptId + ".bteresult")};
  corrupt << "not a Result database";
  corrupt.close();

  bte::frontend::ResultsTab tab{root / "Store", root / "Data"};
  auto *table = tab.findChild<QTableView *>("resultsTable");
  auto *view = tab.findChild<QPushButton *>("resultsViewDetailsButton");
  auto *open = tab.findChild<QPushButton *>("resultsOpenReplayButton");
  auto *details = tab.findChild<QPlainTextEdit *>("resultsDetailsTextEdit");
  QVERIFY(table != nullptr);
  QVERIFY(view != nullptr);
  QVERIFY(open != nullptr);
  QVERIFY(details != nullptr);
  QVERIFY(bte::test::waitUntil(
      [&] { return (table->model()->rowCount()) == (1); }));
  QCOMPARE(table->model()->rowCount(), 1);
  selectResultRow(table, 0);
  QVERIFY(!view->isEnabled());
  QVERIFY(!open->isEnabled());
  QCOMPARE(details->toPlainText(), QString{"Selected result is unavailable."});
  QCOMPARE(table->model()->index(0, 1).data().toString(), QString{"—"});
  QCOMPARE(table->model()->index(0, 3).data().toString(), QString{"Unknown"});
  QVERIFY(
      table->model()->index(0, 4).data().toString().startsWith("Unavailable"));
  QVERIFY(table->model()->index(0, 4).data().toString().size() > 15);

  auto *location = tab.findChild<QComboBox *>("resultsLocationCombo");
  auto *restore = tab.findChild<QPushButton *>("resultsRestoreButton");
  QVERIFY(location != nullptr);
  QVERIFY(restore != nullptr);
  std::filesystem::create_directories(root / "Store" / "Trash");
  std::filesystem::rename(
      root / "Store" / "Results" / (corruptId + ".bteresult"),
      root / "Store" / "Trash" / (corruptId + ".bteresult"));
  location->setCurrentIndex(1);
  QVERIFY(bte::test::waitUntil([&] {
    return table->model()->rowCount() == 1 &&
           table->model()->index(0, 4).data().toString().startsWith(
               "Unavailable");
  }));
  selectResultRow(table, 0);
  QVERIFY(!restore->isEnabled());
  QVERIFY(!view->isEnabled());
  QVERIFY(!open->isEnabled());
  QVERIFY(details->toPlainText().contains(QString::fromStdString(corruptId)));
  QVERIFY(details->toPlainText().contains("cannot be restored"));
}

void ResultsTabTest::savedResultDetailsReplayTrashAndRestoreKeepExactId() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto root = std::filesystem::path{directory.path().toStdString()};
  std::filesystem::create_directories(root / "Source");
  std::ofstream source{root / "Source" / "SYN.csv"};
  source << "symbol,ts,open,high,low,close,volume,schemaName\n"
            "SYN,2024-01-01 09:00:00+00:00,100,102,99,101,1200,ohlcv-1h\n"
            "SYN,2024-01-01 10:00:00+00:00,101,103,100,102,1300,ohlcv-1h\n"
            "SYN,2024-01-01 11:00:00+00:00,102,104,101,103,1400,ohlcv-1h\n";
  source.close();
  const auto built = bte::data::buildReleaseSnapshot({
      .sourceDirectory = root / "Source",
      .storeDirectory = root / "Data",
      .symbols = {"SYN"},
      .rowsPerSegment = 2,
      .calendarHash = std::string(64, 'a'),
      .splitManifestHash = std::string(64, 'b'),
  });
  QVERIFY2(built.ok(), built.error().message.c_str());
  const auto run = bte::bindings::runPersistedBacktestConfiguration(
      {.symbol = "SYN",
       .schema = "ohlcv-1h",
       .startDate = QDate{2024, 1, 1},
       .endDate = QDate{2024, 1, 2},
       .initialCapital = 2'000,
       .quantityShares = 1,
       .selectableStrategy = {},
       .snapshotId = {}},
      {.resultStore = root / "Store",
       .dataStore = root / "Data",
       .snapshotId = built.value().snapshotId,
       .strategyHash = std::string(64, 'c')});
  QVERIFY2(run.ok(), run.error().message.c_str());
  auto store = bte::results::ResultStore::open(root / "Store", root / "Data");
  QVERIFY2(store.ok(), store.error().message.c_str());
  const auto published = store.value()->publishDraft(run.value().resultId);
  QVERIFY2(published.ok(), published.error().message.c_str());

  const auto legacyId = std::string(32, 'a');
  const auto legacyPath =
      root / "Store" / "Staging" / (legacyId + ".bteresult");
  const std::string legacyBytes = "unleased legacy staging must remain intact";
  {
    std::ofstream legacy{legacyPath};
    legacy << legacyBytes;
  }
  bte::frontend::ResultsTab tab{root / "Store", root / "Data"};
  auto *notices = tab.findChild<QLabel *>("resultsRecoveryNoticesLabel");
  QVERIFY(notices != nullptr);
  QVERIFY(bte::test::waitUntil([&] {
    return notices->text().contains(QString::fromStdString(legacyId));
  }));
  QVERIFY(!notices->isHidden());
  QVERIFY(notices->text().contains("preserved", Qt::CaseInsensitive));
  QVERIFY(std::filesystem::is_regular_file(legacyPath));
  std::ifstream preserved{legacyPath};
  const std::string preservedBytes{std::istreambuf_iterator<char>{preserved},
                                   std::istreambuf_iterator<char>{}};
  QCOMPARE(preservedBytes, legacyBytes);
  auto *table = tab.findChild<QTableView *>("resultsTable");
  auto *view = tab.findChild<QPushButton *>("resultsViewDetailsButton");
  auto *open = tab.findChild<QPushButton *>("resultsOpenReplayButton");
  auto *remove = tab.findChild<QPushButton *>("resultsMoveToTrashButton");
  auto *rename = tab.findChild<QPushButton *>("resultsRenameButton");
  auto *restore = tab.findChild<QPushButton *>("resultsRestoreButton");
  auto *location = tab.findChild<QComboBox *>("resultsLocationCombo");
  auto *refresh = tab.findChild<QPushButton *>("resultsRefreshButton");
  auto *search = tab.findChild<QLineEdit *>("resultsSearchEdit");
  auto *strategyFilter =
      tab.findChild<QComboBox *>("resultsStrategyFilterCombo");
  auto *universeFilter =
      tab.findChild<QLineEdit *>("resultsUniverseFilterEdit");
  auto *timeframeFilter =
      tab.findChild<QComboBox *>("resultsTimeframeFilterCombo");
  auto *statusFilter = tab.findChild<QComboBox *>("resultsStatusFilterCombo");
  auto *dateFilter = tab.findChild<QComboBox *>("resultsDateFilterCombo");
  auto *fromDate = tab.findChild<QDateEdit *>("resultsFromDateEdit");
  auto *toDate = tab.findChild<QDateEdit *>("resultsToDateEdit");
  auto *runDateFilter = tab.findChild<QComboBox *>("resultsRunDateFilterCombo");
  auto *runFromDate = tab.findChild<QDateEdit *>("resultsRunFromDateEdit");
  auto *runToDate = tab.findChild<QDateEdit *>("resultsRunToDateEdit");
  auto *details = tab.findChild<QPlainTextEdit *>("resultsDetailsTextEdit");
  auto *status = tab.findChild<QLabel *>("resultsStatusLabel");
  QVERIFY(table != nullptr);
  QVERIFY(view != nullptr);
  QVERIFY(open != nullptr);
  QVERIFY(remove != nullptr);
  QVERIFY(rename != nullptr);
  QVERIFY(restore != nullptr);
  QVERIFY(location != nullptr);
  QVERIFY(refresh != nullptr);
  QVERIFY(search != nullptr);
  QVERIFY(strategyFilter != nullptr);
  QVERIFY(universeFilter != nullptr);
  QVERIFY(timeframeFilter != nullptr);
  QVERIFY(statusFilter != nullptr);
  QVERIFY(dateFilter != nullptr);
  QVERIFY(fromDate != nullptr);
  QVERIFY(toDate != nullptr);
  QVERIFY(runDateFilter != nullptr);
  QVERIFY(runFromDate != nullptr);
  QVERIFY(runToDate != nullptr);
  QVERIFY(details != nullptr);
  QVERIFY(status != nullptr);
  QVERIFY(bte::test::waitUntil(
      [&] { return (table->model()->rowCount()) == (1); }));
  dateFilter->setCurrentText("Custom range");
  runDateFilter->setCurrentText("Custom range");
  QCOMPARE(table->model()->rowCount(), 1);
  QCOMPARE(table->model()->index(0, 0).data().toString(),
           QString::fromStdString(run.value().resultId));
  QCOMPARE(table->model()->index(0, 2).data(Qt::ToolTipRole).toString(),
           QString::fromStdString(run.value().resultId));
  QCOMPARE(table->textElideMode(), Qt::ElideMiddle);
  selectResultRow(table, 0);
  QVERIFY(view->isEnabled());
  QVERIFY(open->isEnabled());
  const auto selectedBeforeRefresh =
      table->model()->index(0, 0).data(Qt::UserRole).toString();
  tab.refresh();
  QVERIFY(bte::test::waitUntil([&] {
    return table->model()->rowCount() == 1 && table->currentIndex().row() >= 0;
  }));
  QCOMPARE(table->model()
               ->index(table->currentIndex().row(), 0)
               .data(Qt::UserRole)
               .toString(),
           selectedBeforeRefresh);
  QVERIFY(bte::test::waitUntil(
      [&] { return status->text() == "1 results" && view->isEnabled(); }));
  tab.resize(1440, 900);
  tab.show();
  QVERIFY(QTest::qWaitForWindowExposed(&tab));
  table->setCurrentIndex(table->model()->index(0, 0));
  table->setFocus();
  const auto currentRow = table->currentIndex().row();
  const auto currentColumn = table->currentIndex().column();
  QTest::keyClick(table, Qt::Key_Tab);
  QCOMPARE(QApplication::focusWidget(), details);
  QTest::keyClick(details, Qt::Key_Tab);
  QCOMPARE(QApplication::focusWidget(), location);
  QCOMPARE(table->currentIndex().row(), currentRow);
  QCOMPARE(table->currentIndex().column(), currentColumn);
  QTest::keyClick(location, Qt::Key_Tab);
  QCOMPARE(QApplication::focusWidget(), refresh);
  QTest::keyClick(refresh, Qt::Key_Tab);
  QCOMPARE(QApplication::focusWidget(), search);
  QTest::keyClick(search, Qt::Key_Tab);
  QCOMPARE(QApplication::focusWidget(), strategyFilter);
  QTest::keyClick(strategyFilter, Qt::Key_Tab);
  QCOMPARE(QApplication::focusWidget(), universeFilter);
  QTest::keyClick(universeFilter, Qt::Key_Tab);
  QCOMPARE(QApplication::focusWidget(), timeframeFilter);
  QTest::keyClick(timeframeFilter, Qt::Key_Tab);
  QCOMPARE(QApplication::focusWidget(), statusFilter);
  QTest::keyClick(statusFilter, Qt::Key_Tab);
  QCOMPARE(QApplication::focusWidget(), dateFilter);
  QTest::keyClick(dateFilter, Qt::Key_Tab);
  QCOMPARE(QApplication::focusWidget(), fromDate);
  QTest::keyClick(fromDate, Qt::Key_Tab);
  QCOMPARE(fromDate->currentSection(), QDateTimeEdit::MonthSection);
  QTest::keyClick(fromDate, Qt::Key_Tab);
  QCOMPARE(fromDate->currentSection(), QDateTimeEdit::DaySection);
  QTest::keyClick(fromDate, Qt::Key_Tab);
  QCOMPARE(QApplication::focusWidget(), toDate);
  QCOMPARE(toDate->currentSection(), QDateTimeEdit::YearSection);
  QTest::keyClick(toDate, Qt::Key_Tab);
  QCOMPARE(toDate->currentSection(), QDateTimeEdit::MonthSection);
  QTest::keyClick(toDate, Qt::Key_Tab);
  QCOMPARE(toDate->currentSection(), QDateTimeEdit::DaySection);
  QTest::keyClick(toDate, Qt::Key_Tab);
  QCOMPARE(QApplication::focusWidget(), runDateFilter);
  QTest::keyClick(runDateFilter, Qt::Key_Tab);
  QCOMPARE(QApplication::focusWidget(), runFromDate);
  QTest::keyClick(runFromDate, Qt::Key_Tab);
  QCOMPARE(runFromDate->currentSection(), QDateTimeEdit::MonthSection);
  QTest::keyClick(runFromDate, Qt::Key_Tab);
  QCOMPARE(runFromDate->currentSection(), QDateTimeEdit::DaySection);
  QTest::keyClick(runFromDate, Qt::Key_Tab);
  QCOMPARE(QApplication::focusWidget(), runToDate);
  QCOMPARE(runToDate->currentSection(), QDateTimeEdit::YearSection);
  QTest::keyClick(runToDate, Qt::Key_Tab);
  QCOMPARE(runToDate->currentSection(), QDateTimeEdit::MonthSection);
  QTest::keyClick(runToDate, Qt::Key_Tab);
  QCOMPARE(runToDate->currentSection(), QDateTimeEdit::DaySection);
  QTest::keyClick(runToDate, Qt::Key_Tab);
  QCOMPARE(QApplication::focusWidget(), view);
  QTest::keyClick(view, Qt::Key_Backtab);
  QCOMPARE(QApplication::focusWidget(), runToDate);
  QCOMPARE(runToDate->currentSection(), QDateTimeEdit::DaySection);
  QTest::keyClick(runToDate, Qt::Key_Backtab);
  QCOMPARE(runToDate->currentSection(), QDateTimeEdit::MonthSection);
  QTest::keyClick(runToDate, Qt::Key_Backtab);
  QCOMPARE(runToDate->currentSection(), QDateTimeEdit::YearSection);
  QTest::keyClick(runToDate, Qt::Key_Backtab);
  QCOMPARE(QApplication::focusWidget(), runFromDate);
  QCOMPARE(runFromDate->currentSection(), QDateTimeEdit::DaySection);
  QTest::keyClick(runFromDate, Qt::Key_Backtab);
  QCOMPARE(runFromDate->currentSection(), QDateTimeEdit::MonthSection);
  QTest::keyClick(runFromDate, Qt::Key_Backtab);
  QCOMPARE(runFromDate->currentSection(), QDateTimeEdit::YearSection);
  QTest::keyClick(runFromDate, Qt::Key_Backtab);
  QCOMPARE(QApplication::focusWidget(), runDateFilter);
  QTest::keyClick(runDateFilter, Qt::Key_Backtab);
  QCOMPARE(QApplication::focusWidget(), toDate);
  QCOMPARE(toDate->currentSection(), QDateTimeEdit::DaySection);
  QTest::keyClick(toDate, Qt::Key_Backtab);
  QCOMPARE(toDate->currentSection(), QDateTimeEdit::MonthSection);
  QTest::keyClick(toDate, Qt::Key_Backtab);
  QCOMPARE(toDate->currentSection(), QDateTimeEdit::YearSection);
  QTest::keyClick(toDate, Qt::Key_Backtab);
  QCOMPARE(QApplication::focusWidget(), fromDate);
  QCOMPARE(fromDate->currentSection(), QDateTimeEdit::DaySection);
  QTest::keyClick(fromDate, Qt::Key_Backtab);
  QCOMPARE(fromDate->currentSection(), QDateTimeEdit::MonthSection);
  QTest::keyClick(fromDate, Qt::Key_Backtab);
  QCOMPARE(fromDate->currentSection(), QDateTimeEdit::YearSection);
  QTest::keyClick(fromDate, Qt::Key_Backtab);
  QCOMPARE(QApplication::focusWidget(), dateFilter);
  QTest::keyClick(dateFilter, Qt::Key_Backtab);
  QCOMPARE(QApplication::focusWidget(), statusFilter);
  QTest::keyClick(statusFilter, Qt::Key_Backtab);
  QCOMPARE(QApplication::focusWidget(), timeframeFilter);
  QTest::keyClick(timeframeFilter, Qt::Key_Backtab);
  QCOMPARE(QApplication::focusWidget(), universeFilter);
  QTest::keyClick(universeFilter, Qt::Key_Backtab);
  QCOMPARE(QApplication::focusWidget(), strategyFilter);
  QTest::keyClick(strategyFilter, Qt::Key_Backtab);
  QCOMPARE(QApplication::focusWidget(), search);
  QTest::keyClick(search, Qt::Key_Backtab);
  QCOMPARE(QApplication::focusWidget(), refresh);
  QTest::keyClick(refresh, Qt::Key_Backtab);
  QCOMPARE(QApplication::focusWidget(), location);
  QTest::keyClick(location, Qt::Key_Backtab);
  QCOMPARE(QApplication::focusWidget(), details);
  QTest::keyClick(details, Qt::Key_Backtab);
  QCOMPARE(QApplication::focusWidget(), table);
  QTest::keyClick(table, Qt::Key_Backtab);
  QCOMPARE(QApplication::focusWidget(), remove);
  dateFilter->setCurrentText("Any date");
  runDateFilter->setCurrentText("Any date");
  QTest::keyClick(remove, Qt::Key_Backtab);
  QCOMPARE(QApplication::focusWidget(), rename);
  QTest::keyClick(rename, Qt::Key_Backtab);
  QCOMPARE(QApplication::focusWidget(), open);
  QTest::keyClick(open, Qt::Key_Backtab);
  QCOMPARE(QApplication::focusWidget(), view);
  QTest::keyClick(view, Qt::Key_Space);
  QVERIFY(bte::test::waitUntil(
      [&] { return (details->toPlainText().contains("Symbol: SYN")); }));
  QVERIFY(details->isReadOnly());
  QCOMPARE(details->wordWrapMode(), QTextOption::WrapAtWordBoundaryOrAnywhere);
  QVERIFY(details->toPlainText().contains(
      QString::fromStdString(published.value().canonicalResultHash)));
  for (const auto *capability :
       {"Orders: Supported", "Fills: Supported",
        "Post-slice portfolio: Supported", "Slippage costs: Supported",
        "Warnings: Supported", "Terminal diagnostics: Supported",
        "Trade episodes: Unavailable", "Performance metrics: Unavailable",
        "Strategy logs: Unavailable", "Indicator snapshots: Unavailable",
        "Corporate actions: Unavailable", "Margin: Unavailable"}) {
    QVERIFY2(details->toPlainText().contains(QString::fromUtf8(capability)),
             capability);
  }
  QVERIFY(details->toPlainText().contains("Persisted warnings:"));
  QVERIFY(details->toPlainText().contains(
      "dividendAccounting=excluded; price-return only"));
  const auto detailsBeforeRefresh = details->toPlainText();
  tab.refresh();
  QVERIFY(bte::test::waitUntil(
      [&] { return table->currentIndex().row() >= 0 && view->isEnabled(); }));
  QCOMPARE(details->toPlainText(), detailsBeforeRefresh);
  view->setFocus();
  QSignalSpy replayRequested{&tab,
                             &bte::frontend::ResultsTab::openResultInReplay};
  QTest::keyClick(view, Qt::Key_Tab);
  QCOMPARE(QApplication::focusWidget(), open);
  QTest::keyClick(open, Qt::Key_Space);
  QCOMPARE(replayRequested.size(), 1);
  QCOMPARE(replayRequested.first().first().toString(),
           QString::fromStdString(run.value().resultId));

  QTimer::singleShot(0, []() {
    for (auto *widget : QApplication::topLevelWidgets()) {
      if (auto *dialog = qobject_cast<QInputDialog *>(widget);
          dialog != nullptr) {
        dialog->reject();
      }
    }
  });
  rename->click();
  QCOMPARE(table->model()->index(0, 0).data().toString(),
           QString::fromStdString(run.value().resultId));
  QTimer::singleShot(0, []() {
    for (auto *widget : QApplication::topLevelWidgets()) {
      if (auto *dialog = qobject_cast<QInputDialog *>(widget);
          dialog != nullptr) {
        dialog->setTextValue(QString(161, 'x'));
        dialog->accept();
      }
    }
  });
  rename->click();
  QVERIFY(status->text().startsWith("Cannot rename"));
  QCOMPARE(table->model()->index(0, 0).data().toString(),
           QString::fromStdString(run.value().resultId));

  QTimer::singleShot(0, []() {
    for (auto *widget : QApplication::topLevelWidgets()) {
      if (auto *dialog = qobject_cast<QInputDialog *>(widget);
          dialog != nullptr) {
        dialog->setTextValue("Named SYN run");
        dialog->accept();
      }
    }
  });
  rename->click();
  QVERIFY(bte::test::waitUntil([&] {
    const auto item = table->model()->index(0, 0);
    return item.isValid() && item.data().toString() == QString{"Named SYN run"};
  }));
  QCOMPARE(table->model()->index(0, 0).data().toString(),
           QString{"Named SYN run"});
  selectResultRow(table, 0);
  view->click();
  QVERIFY(bte::test::waitUntil([&] {
    return (details->toPlainText().contains("Name: Named SYN run"));
  }));
  const auto namedResult = store.value()->openResult(run.value().resultId);
  QVERIFY(namedResult.ok());
  QCOMPARE(namedResult.value().canonicalResultHash,
           published.value().canonicalResultHash);

  bte::bindings::testing::pauseNextLibraryMutation(true);
  QTimer::singleShot(0, []() {
    for (auto *widget : QApplication::topLevelWidgets()) {
      if (auto *dialog = qobject_cast<QMessageBox *>(widget);
          dialog != nullptr) {
        dialog->button(QMessageBox::Yes)->click();
      }
    }
  });
  remove->click();
  QVERIFY(bte::test::waitUntil(
      [] { return bte::bindings::testing::libraryMutationPaused(); }));
  location->setCurrentIndex(1);
  QCOMPARE(table->model()->rowCount(), 0);
  QVERIFY(!restore->isEnabled());
  bte::bindings::testing::releaseLibraryMutation();
  QVERIFY(bte::test::waitUntil(
      [&] { return status->text() == "No results in this location."; }));
  QCOMPARE(table->model()->rowCount(), 0);
  QVERIFY(table->selectionModel()->selectedRows().isEmpty());
  QVERIFY(table->currentIndex().row() < 0);
  QCOMPARE(details->toPlainText(),
           QString{"Select a result to view its details."});
  QVERIFY(!view->isEnabled());
  QVERIFY(!open->isEnabled());
  QVERIFY(!rename->isEnabled());
  QVERIFY(!remove->isEnabled());
  QVERIFY(!restore->isEnabled());
  location->setCurrentIndex(0);
  QVERIFY(
      bte::test::waitUntil([&] { return table->model()->rowCount() == 1; }));
  selectResultRow(table, 0);

  QTimer::singleShot(0, []() {
    for (auto *widget : QApplication::topLevelWidgets()) {
      if (auto *dialog = qobject_cast<QMessageBox *>(widget);
          dialog != nullptr) {
        dialog->button(QMessageBox::Cancel)->click();
      }
    }
  });
  remove->click();
  QCOMPARE(table->model()->rowCount(), 1);
  QSignalSpy moved{&tab, &bte::frontend::ResultsTab::resultMovedToTrash};
  QTimer::singleShot(0, []() {
    for (auto *widget : QApplication::topLevelWidgets()) {
      if (auto *dialog = qobject_cast<QMessageBox *>(widget);
          dialog != nullptr) {
        dialog->button(QMessageBox::Yes)->click();
      }
    }
  });
  bte::bindings::testing::pauseNextLibraryMutation(false);
  remove->click();
  QVERIFY(bte::test::waitUntil(
      [] { return bte::bindings::testing::libraryMutationPaused(); }));
  location->setCurrentIndex(1);
  QCOMPARE(table->model()->rowCount(), 0);
  bte::bindings::testing::releaseLibraryMutation();
  QVERIFY(bte::test::waitUntil([&] {
    return (moved.size() == 1 || status->text().startsWith("Cannot"));
  }));
  QVERIFY2(moved.size() == 1, status->text().toUtf8().constData());
  QCOMPARE(moved.first().first().toString(),
           QString::fromStdString(run.value().resultId));

  QVERIFY(bte::test::waitUntil(
      [&] { return (table->model()->rowCount()) == (1); }));
  QCOMPARE(table->model()->rowCount(), 1);
  selectResultRow(table, 0);
  QVERIFY(restore->isEnabled());
  restore->click();
  QVERIFY(bte::test::waitUntil(
      [&] { return (table->model()->rowCount()) == (0); }));
  QCOMPARE(table->model()->rowCount(), 0);
  location->setCurrentIndex(0);
  QVERIFY(bte::test::waitUntil(
      [&] { return (table->model()->rowCount()) == (1); }));
  QCOMPARE(table->model()->rowCount(), 1);
  QCOMPARE(table->model()->index(0, 0).data().toString(),
           QString{"Named SYN run"});
  const auto reopened = store.value()->openResult(run.value().resultId);
  QVERIFY2(reopened.ok(), reopened.error().message.c_str());
  QCOMPARE(reopened.value().displayName, "Named SYN run");
  QCOMPARE(reopened.value().canonicalResultHash,
           published.value().canonicalResultHash);

  const auto resultPath =
      root / "Store" / "Results" / (run.value().resultId + ".bteresult");
  const auto trashPath =
      root / "Store" / "Trash" / (run.value().resultId + ".bteresult");
  QVERIFY(std::filesystem::exists(resultPath));
  QVERIFY(!std::filesystem::exists(trashPath));
  selectResultRow(table, 0);
  const auto movedToTrashAgain =
      store.value()->moveToTrash(run.value().resultId);
  QVERIFY2(movedToTrashAgain.ok(),
           movedToTrashAgain.ok() ? ""
                                  : movedToTrashAgain.error().message.c_str());
  view->click();
  QVERIFY(bte::test::waitUntil([&] {
    return (details->toPlainText().startsWith("Cannot view result"));
  }));
  QTimer::singleShot(0, []() {
    for (auto *widget : QApplication::topLevelWidgets()) {
      if (auto *dialog = qobject_cast<QMessageBox *>(widget);
          dialog != nullptr) {
        dialog->button(QMessageBox::Yes)->click();
      }
    }
  });
  remove->click();
  QVERIFY(bte::test::waitUntil([&] {
    return (status->text().startsWith("Cannot move result to Trash"));
  }));

  location->setCurrentIndex(1);
  QVERIFY(bte::test::waitUntil(
      [&] { return (table->model()->rowCount()) == (1); }));
  QCOMPARE(table->model()->rowCount(), 1);
  selectResultRow(table, 0);
  QVERIFY(store.value()->restore(run.value().resultId).ok());
  QVERIFY(std::filesystem::exists(resultPath));
  QVERIFY(!std::filesystem::exists(trashPath));
  restore->click();
  QVERIFY(bte::test::waitUntil(
      [&] { return (status->text().startsWith("Cannot restore result")); }));
  QVERIFY(std::filesystem::exists(resultPath));
  QVERIFY(!std::filesystem::exists(trashPath));

  const auto descriptor = reopened.value().descriptor;
  for (const auto terminalStatus : {
           bte::results::RunStatus::failed,
           bte::results::RunStatus::canceled,
           bte::results::RunStatus::interrupted,
           bte::results::RunStatus::incomplete,
       }) {
    auto writer = store.value()->begin(descriptor);
    QVERIFY2(writer.ok(), writer.error().message.c_str());
    const auto finalized = writer.value()->finalizeAndPromote(
        terminalStatus, {}, "diagnostic display fixture");
    QVERIFY2(finalized.ok(), finalized.error().message.c_str());
  }
  location->setCurrentIndex(0);
  QVERIFY(bte::test::waitUntil(
      [&] { return (table->model()->rowCount()) == (5); }));
  QCOMPARE(table->model()->rowCount(), 5);
  auto failedRow = -1;
  for (const auto &label :
       {"Failed", "Canceled", "Interrupted", "Incomplete"}) {
    auto found = false;
    for (auto row = 0; row < table->model()->rowCount(); ++row) {
      if (table->model()->index(row, 3).data().toString() == label) {
        found = true;
        if (QString{label} == "Failed") {
          failedRow = row;
        }
      }
    }
    QVERIFY(found);
  }
  QVERIFY(failedRow >= 0);
  selectResultRow(table, failedRow);
  QVERIFY(view->isEnabled());
  QVERIFY(open->isEnabled());
  QVERIFY(rename->isEnabled());
  QVERIFY(remove->isEnabled());
  QVERIFY(!restore->isEnabled());
  const auto failedResultId =
      table->model()->index(failedRow, 2).data().toString();
  view->click();
  QVERIFY(bte::test::waitUntil([&] {
    return (details->toPlainText().contains("Final equity: Unavailable"));
  }));
  const auto diagnosticDetails = details->toPlainText();
  QVERIFY(diagnosticDetails.contains("Terminal diagnostics:"));
  QVERIFY(diagnosticDetails.contains(
      "Terminal reason: diagnostic display fixture"));
  tab.refresh();
  QVERIFY(bte::test::waitUntil([&] {
    return table->model()->rowCount() == 5 && status->text() == "5 results" &&
           table->currentIndex().row() >= 0 &&
           details->toPlainText() == diagnosticDetails;
  }));
  QCOMPARE(
      table->model()->index(table->currentIndex().row(), 2).data().toString(),
      failedResultId);
  QVERIFY(view->isEnabled());
  QVERIFY(open->isEnabled());
  QVERIFY(rename->isEnabled());
  QVERIFY(remove->isEnabled());
  QVERIFY(!restore->isEnabled());

  const auto corruptId = std::string(32, 'e');
  std::ofstream corrupt{root / "Store" / "Results" /
                        (corruptId + ".bteresult")};
  corrupt << "not a Result database";
  corrupt.close();
  tab.refresh();
  QVERIFY(bte::test::waitUntil(
      [&] { return (table->model()->rowCount()) == (6); }));
  QCOMPARE(table->model()->rowCount(), 6);
  const auto listed = store.value()->list();
  QVERIFY(listed.ok());
  QCOMPARE(listed.value().size(), std::size_t{6});
  for (auto row = 0; row < table->model()->rowCount(); ++row) {
    const auto &expected = listed.value().at(static_cast<std::size_t>(row));
    QCOMPARE(table->model()->index(row, 2).data().toString(),
             QString::fromStdString(expected.resultId));
    QCOMPARE(
        table->model()->index(row, 4).data().toString().startsWith("Available"),
        expected.available);
    if (expected.resultId == corruptId) {
      selectResultRow(table, row);
      QVERIFY(!open->isEnabled());
      QVERIFY(!view->isEnabled());
    }
  }
  auto validRow = -1;
  for (auto row = 0; row < table->model()->rowCount(); ++row) {
    if (table->model()->index(row, 2).data().toString() ==
        QString::fromStdString(run.value().resultId)) {
      validRow = row;
    }
  }
  QVERIFY(validRow >= 0);
  selectResultRow(table, validRow);
  QVERIFY(open->isEnabled());
  open->click();
  QCOMPARE(replayRequested.size(), 2);
  QCOMPARE(replayRequested.last().first().toString(),
           QString::fromStdString(run.value().resultId));

  QVERIFY(std::filesystem::exists(resultPath));
  QVERIFY(!std::filesystem::exists(trashPath));
  const auto movedToTrash = store.value()->moveToTrash(run.value().resultId);
  QVERIFY2(movedToTrash.ok(),
           movedToTrash.ok() ? "" : movedToTrash.error().message.c_str());
  QTimer::singleShot(0, []() {
    for (auto *widget : QApplication::topLevelWidgets()) {
      if (auto *dialog = qobject_cast<QInputDialog *>(widget);
          dialog != nullptr) {
        dialog->setTextValue("Stale rename");
        dialog->accept();
      }
    }
  });
  rename->click();
  QVERIFY(bte::test::waitUntil(
      [&] { return (status->text().startsWith("Cannot rename result")); }));

  location->setCurrentIndex(1);
  QVERIFY(bte::test::waitUntil([&] {
    return table->model()->rowCount() == 1 && status->text() == "1 results";
  }));
  selectResultRow(table, 0);
  QCOMPARE(
      table->model()->index(table->currentIndex().row(), 2).data().toString(),
      QString::fromStdString(run.value().resultId));
  QVERIFY(!view->isEnabled());
  QVERIFY(!open->isEnabled());
  QVERIFY(!rename->isEnabled());
  QVERIFY(!remove->isEnabled());
  QVERIFY(restore->isEnabled());
  tab.refresh();
  QVERIFY(bte::test::waitUntil([&] {
    return table->model()->rowCount() == 1 &&
           table->currentIndex().row() >= 0 && status->text() == "1 results";
  }));
  QCOMPARE(
      table->model()->index(table->currentIndex().row(), 2).data().toString(),
      QString::fromStdString(run.value().resultId));
  QVERIFY(!view->isEnabled());
  QVERIFY(!open->isEnabled());
  QVERIFY(!rename->isEnabled());
  QVERIFY(!remove->isEnabled());
  QVERIFY(restore->isEnabled());
}

} // namespace

QTEST_MAIN(ResultsTabTest)

#include "UnitTest_ResultsTab.moc"

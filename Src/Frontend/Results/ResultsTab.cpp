#include "Bte/Frontend/ResultsTab.h"

#include "DesktopTabStyle.h"
#include "ResultCatalogModel.h"
#include "ResultRecoveryNoticeLabel.h"

// IWYU pragma: no_include "Bte/Results/ResultStore.h"

#include "Bte/Bindings/ResultCatalogSnapshot.h"
#include "Bte/Bindings/ResultLibraryRequests.h"
#include "Bte/Core/Time.h"

#include <QAbstractItemView>
#include <QComboBox>
#include <QCoreApplication>
#include <QDateEdit>
#include <QDateTime>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QSplitter>
#include <QStandardPaths>
#include <QTableView>
#include <QTimeZone>
#include <QVariant>
#include <QtCore/Qt>
#include <QtCore/qbytearray.h>
#include <QtCore/qchar.h>
#include <QtCore/qcontainerfwd.h>
#include <QtCore/qtenvironmentvariables.h>
#include <QtGui/qtextoption.h>
#include <QtWidgets/qlineedit.h>

#include <algorithm> // IWYU pragma: keep
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// libstdc++ exposes default projections and borrowed iterator result types
// here.
#if defined(__GLIBCXX__)
#include <functional>
#include <ranges>
#endif

namespace bte::frontend {
namespace {

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): distinct path roles
std::filesystem::path applicationStore(const char *environmentName,
                                       const char *leaf) {
  const auto configured = qEnvironmentVariable(environmentName);
  if (!configured.isEmpty()) {
    return std::filesystem::path{configured.toStdString()};
  }
  return std::filesystem::path{QStandardPaths::writableLocation(
                                   QStandardPaths::AppLocalDataLocation)
                                   .toStdString()} /
         leaf;
}

QString statusText(const bindings::ResultRunStatus status) {
  switch (status) {
  case bindings::ResultRunStatus::completed:
    return "Completed";
  case bindings::ResultRunStatus::failed:
    return "Failed";
  case bindings::ResultRunStatus::canceled:
    return "Canceled";
  case bindings::ResultRunStatus::interrupted:
    return "Interrupted";
  case bindings::ResultRunStatus::running:
    return "Running"; // GCOVR_EXCL_LINE: catalogs expose terminal statuses
                      // only.
  case bindings::ResultRunStatus::incomplete:
    return "Incomplete";
  }
  return "Unknown"; // GCOVR_EXCL_LINE: persisted status values are validated.
}

QString moneyText(const std::optional<std::int64_t> microdollars) {
  return microdollars.has_value()
             ? QString{"$%1"}.arg(
                   static_cast<double>(*microdollars) / 1'000'000.0, 0, 'f', 2)
             : QString{"Unavailable"};
} // GCOVR_EXCL_LINE: the compiler emits no executable instruction here.

template <typename Capabilities>
void appendCapabilityLines(QStringList &lines,
                           const Capabilities &capabilities) {
  lines.append(QCoreApplication::translate("ResultsTab", "Capabilities:"));
  const auto append = [&lines](const QString &name, const bool supported) {
    const auto status =
        supported ? QCoreApplication::translate("ResultsTab", "Supported")
                  : QCoreApplication::translate("ResultsTab", "Unavailable");
    lines.append(
        QCoreApplication::translate("ResultsTab", "%1: %2").arg(name, status));
  };
  append(QCoreApplication::translate("ResultsTab", "Orders"),
         capabilities.orders);
  append(QCoreApplication::translate("ResultsTab", "Fills"),
         capabilities.fills);
  append(QCoreApplication::translate("ResultsTab", "Post-slice portfolio"),
         capabilities.postSlicePortfolio);
  append(QCoreApplication::translate("ResultsTab", "Slippage costs"),
         capabilities.slippageCosts);
  append(QCoreApplication::translate("ResultsTab", "Warnings"),
         capabilities.warnings);
  append(QCoreApplication::translate("ResultsTab", "Terminal diagnostics"),
         capabilities.terminalDiagnostics);
  append(QCoreApplication::translate("ResultsTab", "Trade episodes"),
         capabilities.trades);
  append(QCoreApplication::translate("ResultsTab", "Performance metrics"),
         capabilities.metrics);
  append(QCoreApplication::translate("ResultsTab", "Strategy logs"),
         capabilities.strategyLogs);
  append(QCoreApplication::translate("ResultsTab", "Indicator snapshots"),
         capabilities.indicatorSnapshots);
  append(QCoreApplication::translate("ResultsTab", "Corporate actions"),
         capabilities.corporateActions);
  append(QCoreApplication::translate("ResultsTab", "Margin"),
         capabilities.margin);
}

template <typename OpenedResult>
void appendPersistedWarningLines(QStringList &lines,
                                 const OpenedResult &opened) {
  lines.append(
      QCoreApplication::translate("ResultsTab", "Persisted warnings:"));
  auto foundWarning = false;
  for (const auto &record : opened.records) {
    if (record.family == results::RecordFamily::warning) {
      lines.append(QCoreApplication::translate("ResultsTab", "• %1")
                       .arg(QString::fromStdString(record.text)));
      foundWarning = true;
    }
  }
  if (!foundWarning) {
    lines.append(QCoreApplication::translate("ResultsTab", "None recorded"));
  }
}

} // namespace

struct ResultsTab::State final {
  std::unique_ptr<bindings::ResultLibraryRequests> catalogRequests;
  std::unique_ptr<bindings::ResultLibraryRequests> detailsRequests;
  std::unique_ptr<bindings::ResultLibraryRequests> actionRequests;
  QComboBox *location{};
  QLineEdit *search{};
  QComboBox *statusFilter{};
  QComboBox *dateFilter{};
  QDateEdit *fromDate{};
  QDateEdit *toDate{};
  QTableView *table{};
  ResultCatalogModel *sourceModel{};
  ResultCatalogProxyModel *proxyModel{};
  QLabel *message{};
  ResultRecoveryNoticeLabel *recoveryNotices{};
  QPlainTextEdit *details{};
  QPushButton *refreshButton{};
  QPushButton *viewButton{};
  QPushButton *openButton{};
  QPushButton *renameButton{};
  QPushButton *trashButton{};
  QPushButton *restoreButton{};
  std::vector<bindings::ResultCatalogEntry> summaries;
  bool busy = false;
  bool loading = false;
  bool pendingRefresh = false;
  bool restoringSelection = false;
  std::optional<bool> displayedTrash;

  void setDetailsText(const QString &text, const int scrollPosition = 0) const {
    if (details->toPlainText() != text) {
      details->setPlainText(text);
    }
    details->verticalScrollBar()->setValue(scrollPosition);
  }

  [[nodiscard]] bool showingTrash() const {
    return location->currentIndex() == 1;
  }

  [[nodiscard]] QString selectedId() const {
    const auto current = table->currentIndex();
    return current.isValid()
               ? current.data(ResultCatalogModel::resultIdRole).toString()
               : QString{};
  }

  [[nodiscard]] bool restoreSelection(const QString &resultId) const {
    if (resultId.isEmpty()) {
      table->clearSelection();
      table->setCurrentIndex({});
      return false;
    }
    for (auto row = 0; row < proxyModel->rowCount(); ++row) {
      const auto index = proxyModel->index(row, ResultCatalogModel::name);
      if (index.data(ResultCatalogModel::resultIdRole).toString() == resultId) {
        table->setCurrentIndex(index);
        table->selectionModel()->select(index,
                                        QItemSelectionModel::ClearAndSelect |
                                            QItemSelectionModel::Rows);
        return index.data(ResultCatalogModel::availableRole).toBool();
      }
    }
    table->clearSelection();
    table->setCurrentIndex({});
    return false;
  }

  [[nodiscard]] const bindings::ResultCatalogEntry *selectedSummary() const {
    const auto resultId = selectedId().toStdString();
    const auto entry =
        std::ranges::find_if(summaries, [&resultId](const auto &summary) {
          return summary.resultId == resultId;
        });
    return entry == summaries.end() ? nullptr : &*entry;
  }

  void showDetailsPrompt() const {
    const auto *selected = selectedSummary();
    if (selected == nullptr) {
      setDetailsText(ResultsTab::tr("Select a result to view its details."));
    } else if (!selected->available) {
      setDetailsText(ResultsTab::tr("Selected result is unavailable."));
    } else {
      setDetailsText(
          ResultsTab::tr("Select View Details to inspect this result."));
    }
  }

  void updateActions() const {
    const auto *selected = selectedSummary();
    const auto canUse = !busy && !loading && selected != nullptr;
    viewButton->setEnabled(canUse && !showingTrash() && selected->available);
    openButton->setEnabled(canUse && !showingTrash() && selected->available);
    renameButton->setEnabled(canUse && !showingTrash() && selected->available);
    trashButton->setEnabled(canUse && !showingTrash());
    restoreButton->setEnabled(canUse && showingTrash() && selected->available);
  }

  void updateCountMessage() const {
    if (summaries.empty()) {
      message->setText(ResultsTab::tr("No results in this location."));
      return;
    }
    const auto visibleCount = proxyModel->rowCount();
    if (visibleCount == 0) {
      message->setText(ResultsTab::tr("No results match the current filters."));
    } else if (visibleCount == static_cast<int>(summaries.size())) {
      message->setText(ResultsTab::tr("%1 results").arg(summaries.size()));
    } else {
      message->setText(ResultsTab::tr("%1 of %2 results")
                           .arg(visibleCount)
                           .arg(summaries.size()));
    }
  }
};

ResultsTab::ResultsTab(QWidget *parent)
    : ResultsTab(applicationStore("BTE_RESULT_STORE", "Results"),
                 applicationStore("BTE_DATA_STORE", "Data"), parent) {}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): Qt event wiring
ResultsTab::ResultsTab(std::filesystem::path resultStore,
                       std::filesystem::path dataStore, QWidget *parent)
    : QWidget(parent), state_(std::make_unique<State>()) {
  state_->catalogRequests =
      std::make_unique<bindings::ResultLibraryRequests>(resultStore, dataStore);
  state_->detailsRequests =
      std::make_unique<bindings::ResultLibraryRequests>(resultStore, dataStore);
  state_->actionRequests = std::make_unique<bindings::ResultLibraryRequests>(
      std::move(resultStore), std::move(dataStore));
  setObjectName("resultsTab");
  setAccessibleName("Saved Backtest results");
  setStyleSheet(desktopTabStyleSheet() + QStringLiteral(R"(
    #resultsTable {
      border: 0;
      gridline-color: #233a52;
    }
    #resultsStatusLabel {
      color: #9bb2c8;
      font-weight: 600;
    }
    #resultsRecoveryNoticesLabel {
      color: #ffd88b;
    }
  )"));

  auto *layout = std::make_unique<QVBoxLayout>(this).release();
  layout->setContentsMargins(16, 14, 16, 16);
  layout->setSpacing(10);
  auto *toolbar = std::make_unique<QHBoxLayout>().release();
  state_->location = std::make_unique<QComboBox>(this).release();
  state_->location->setObjectName("resultsLocationCombo");
  state_->location->setAccessibleName("Result location");
  state_->location->addItems({tr("Saved Results"), tr("Trash")});
  state_->refreshButton =
      std::make_unique<QPushButton>(tr("Refresh"), this).release();
  state_->refreshButton->setObjectName("resultsRefreshButton");
  state_->viewButton =
      std::make_unique<QPushButton>(tr("View Details"), this).release();
  state_->viewButton->setObjectName("resultsViewDetailsButton");
  state_->openButton =
      std::make_unique<QPushButton>(tr("Open Replay"), this).release();
  state_->openButton->setObjectName("resultsOpenReplayButton");
  state_->renameButton =
      std::make_unique<QPushButton>(tr("Rename"), this).release();
  state_->renameButton->setObjectName("resultsRenameButton");
  state_->trashButton =
      std::make_unique<QPushButton>(tr("Move to Trash"), this).release();
  state_->trashButton->setObjectName("resultsMoveToTrashButton");
  state_->restoreButton =
      std::make_unique<QPushButton>(tr("Restore"), this).release();
  state_->restoreButton->setObjectName("resultsRestoreButton");
  toolbar->addWidget(state_->location);
  toolbar->addWidget(state_->refreshButton);
  toolbar->addStretch();
  toolbar->addWidget(state_->viewButton);
  toolbar->addWidget(state_->openButton);
  toolbar->addWidget(state_->renameButton);
  toolbar->addWidget(state_->trashButton);
  toolbar->addWidget(state_->restoreButton);
  layout->addLayout(toolbar);

  auto *filters = std::make_unique<QHBoxLayout>().release();
  state_->search = std::make_unique<QLineEdit>(this).release();
  state_->search->setObjectName("resultsSearchEdit");
  state_->search->setAccessibleName(tr("Search results by name or ID"));
  state_->search->setPlaceholderText(tr("Search name or Result ID"));
  state_->search->setClearButtonEnabled(true);
  state_->search->setMinimumWidth(180);
  filters->addWidget(state_->search, 2);

  auto *statusLabel = std::make_unique<QLabel>(tr("Status"), this).release();
  state_->statusFilter = std::make_unique<QComboBox>(this).release();
  state_->statusFilter->setObjectName("resultsStatusFilterCombo");
  state_->statusFilter->setAccessibleName(tr("Filter results by status"));
  state_->statusFilter->addItem(tr("All statuses"), -1);
  state_->statusFilter->addItem(
      tr("Completed"), static_cast<int>(bindings::ResultRunStatus::completed));
  state_->statusFilter->addItem(
      tr("Failed"), static_cast<int>(bindings::ResultRunStatus::failed));
  state_->statusFilter->addItem(
      tr("Canceled"), static_cast<int>(bindings::ResultRunStatus::canceled));
  state_->statusFilter->addItem(
      tr("Interrupted"),
      static_cast<int>(bindings::ResultRunStatus::interrupted));
  state_->statusFilter->addItem(
      tr("Incomplete"),
      static_cast<int>(bindings::ResultRunStatus::incomplete));
  state_->statusFilter->addItem(tr("Unknown"),
                                ResultCatalogModel::unknownStatusFilterValue);
  filters->addWidget(statusLabel);
  filters->addWidget(state_->statusFilter);

  auto *dateLabel = std::make_unique<QLabel>(tr("Saved"), this).release();
  state_->dateFilter = std::make_unique<QComboBox>(this).release();
  state_->dateFilter->setObjectName("resultsDateFilterCombo");
  state_->dateFilter->setAccessibleName(tr("Filter results by saved date"));
  state_->dateFilter->addItem(tr("Any date"), 0);
  state_->dateFilter->addItem(tr("Custom range"), 1);
  state_->fromDate = std::make_unique<QDateEdit>(this).release();
  state_->fromDate->setObjectName("resultsFromDateEdit");
  state_->fromDate->setAccessibleName(tr("Saved date from, inclusive"));
  state_->fromDate->setDisplayFormat("yyyy-MM-dd");
  state_->fromDate->setCalendarPopup(true);
  state_->fromDate->setDateRange(QDate{1970, 1, 1}, QDate{9999, 12, 31});
  state_->fromDate->setEnabled(false);
  state_->toDate = std::make_unique<QDateEdit>(this).release();
  state_->toDate->setObjectName("resultsToDateEdit");
  state_->toDate->setAccessibleName(tr("Saved date to, inclusive"));
  state_->toDate->setDisplayFormat("yyyy-MM-dd");
  state_->toDate->setCalendarPopup(true);
  state_->toDate->setDateRange(QDate{1970, 1, 1}, QDate{9999, 12, 31});
  state_->toDate->setEnabled(false);
  auto *fromLabel = std::make_unique<QLabel>(tr("From"), this).release();
  auto *toLabel = std::make_unique<QLabel>(tr("To"), this).release();
  filters->addWidget(dateLabel);
  filters->addWidget(state_->dateFilter);
  filters->addWidget(fromLabel);
  filters->addWidget(state_->fromDate);
  filters->addWidget(toLabel);
  filters->addWidget(state_->toDate);
  layout->addLayout(filters);

  state_->sourceModel = std::make_unique<ResultCatalogModel>(this).release();
  state_->proxyModel =
      std::make_unique<ResultCatalogProxyModel>(this).release();
  state_->proxyModel->setSourceModel(state_->sourceModel);

  state_->message =
      std::make_unique<QLabel>(tr("Loading saved results…"), this).release();
  state_->message->setObjectName("resultsStatusLabel");
  layout->addWidget(state_->message);
  state_->recoveryNotices = std::make_unique<ResultRecoveryNoticeLabel>(
                                "resultsRecoveryNoticesLabel", this)
                                .release();
  layout->addWidget(state_->recoveryNotices);
  state_->table = std::make_unique<QTableView>(this).release();
  state_->table->setObjectName("resultsTable");
  state_->table->setAccessibleName(tr("Saved results list"));
  state_->table->setModel(state_->proxyModel);
  // Arrow keys navigate rows; Tab must remain available to reach actions.
  state_->table->setTabKeyNavigation(false);
  state_->table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
  state_->table->setSelectionBehavior(QAbstractItemView::SelectRows);
  state_->table->setSelectionMode(QAbstractItemView::SingleSelection);
  state_->table->setEditTriggers(QAbstractItemView::NoEditTriggers);
  state_->table->setTextElideMode(Qt::ElideMiddle);
  state_->table->setMinimumWidth(480);
  state_->table->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  auto *workspace = std::make_unique<QSplitter>(Qt::Horizontal, this).release();
  workspace->setObjectName("resultsWorkspaceSplitter");
  workspace->setAccessibleName(tr("Results workspace"));
  workspace->setChildrenCollapsible(false);
  workspace->setHandleWidth(8);
  workspace->addWidget(state_->table);
  auto *detailsPanel = std::make_unique<QWidget>(workspace).release();
  detailsPanel->setObjectName("resultsDetailsPanel");
  detailsPanel->setAccessibleName(tr("Selected result details panel"));
  detailsPanel->setMinimumWidth(220);
  auto *detailsLayout = std::make_unique<QVBoxLayout>(detailsPanel).release();
  detailsLayout->setContentsMargins(14, 14, 14, 14);
  detailsLayout->setSpacing(10);
  auto *detailsTitle =
      std::make_unique<QLabel>(tr("Result details"), detailsPanel).release();
  detailsTitle->setObjectName("resultsDetailsTitleLabel");
  detailsLayout->addWidget(detailsTitle);
  state_->details = std::make_unique<QPlainTextEdit>(detailsPanel).release();
  state_->details->setObjectName("resultsDetailsTextEdit");
  state_->details->setAccessibleName(tr("Selected result details"));
  state_->details->setAccessibleDescription(tr(
      "Use Page Up, Page Down, or the arrow keys to scroll result details."));
  state_->details->setReadOnly(true);
  state_->details->setLineWrapMode(QPlainTextEdit::WidgetWidth);
  state_->details->setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
  state_->details->setTabChangesFocus(true);
  state_->details->setFocusPolicy(Qt::StrongFocus);
  state_->details->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  state_->details->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
  state_->details->setFrameShape(QFrame::NoFrame);
  state_->details->setPlainText(tr("Select a result to view its details."));
  detailsLayout->addWidget(state_->details, 1);
  workspace->addWidget(detailsPanel);
  workspace->setStretchFactor(0, 3);
  workspace->setStretchFactor(1, 1);
  workspace->setCollapsible(0, false);
  workspace->setCollapsible(1, false);
  layout->addWidget(workspace, 1);
  QWidget::setTabOrder(state_->table, state_->details);
  QWidget::setTabOrder(state_->details, state_->location);
  QWidget::setTabOrder(state_->location, state_->refreshButton);
  QWidget::setTabOrder(state_->refreshButton, state_->search);
  QWidget::setTabOrder(state_->search, state_->statusFilter);
  QWidget::setTabOrder(state_->statusFilter, state_->dateFilter);
  QWidget::setTabOrder(state_->dateFilter, state_->fromDate);
  QWidget::setTabOrder(state_->fromDate, state_->toDate);
  QWidget::setTabOrder(state_->toDate, state_->viewButton);

  QObject::connect(state_->location, &QComboBox::currentIndexChanged, this,
                   [this]() { refresh(); });
  QObject::connect(state_->refreshButton, &QPushButton::clicked, this,
                   &ResultsTab::refresh);
  QObject::connect(state_->search, &QLineEdit::textChanged, this,
                   [this](const QString &text) {
                     state_->proxyModel->setSearchText(text);
                     state_->updateCountMessage();
                     state_->updateActions();
                   });
  QObject::connect(state_->statusFilter,
                   qOverload<int>(&QComboBox::currentIndexChanged), this,
                   [this](const int) {
                     state_->proxyModel->setStatusFilter(
                         state_->statusFilter->currentData().toInt());
                     state_->updateCountMessage();
                     state_->updateActions();
                   });
  const auto applyDateRangeFilter = [this] {
    const auto enabled = state_->dateFilter->currentData().toInt() == 1;
    state_->fromDate->setEnabled(enabled);
    state_->toDate->setEnabled(enabled);
    state_->proxyModel->setDateRangeFilter(enabled, state_->fromDate->date(),
                                           state_->toDate->date());
    state_->updateCountMessage();
    state_->updateActions();
  };
  QObject::connect(
      state_->dateFilter, qOverload<int>(&QComboBox::currentIndexChanged), this,
      [this, applyDateRangeFilter](const int index) {
        if (index == 1 && state_->sourceModel->rowCount() > 0) {
          auto earliest = QDate{9999, 12, 31};
          auto latest = QDate{1970, 1, 1};
          for (auto row = 0; row < state_->sourceModel->rowCount(); ++row) {
            const auto sourceIndex = state_->sourceModel->index(
                row, ResultCatalogModel::Column::savedUtc);
            if (!sourceIndex.data(ResultCatalogModel::availableRole).toBool()) {
              continue;
            }
            const auto savedDate =
                QDateTime::fromMSecsSinceEpoch(
                    sourceIndex.data(ResultCatalogModel::savedUtcMillisRole)
                        .toLongLong(),
                    QTimeZone::UTC)
                    .date();
            earliest = std::min(earliest, savedDate);
            latest = std::max(latest, savedDate);
          }
          state_->fromDate->setDate(earliest);
          state_->toDate->setDate(latest);
        } else if (index == 1) {
          const auto today = QDateTime::currentDateTimeUtc().date();
          state_->fromDate->setDate(today);
          state_->toDate->setDate(today);
        }
        applyDateRangeFilter();
      });
  const auto dateChanged = [applyDateRangeFilter] { applyDateRangeFilter(); };
  QObject::connect(state_->fromDate, &QDateEdit::dateChanged, this,
                   [dateChanged](const QDate &) { dateChanged(); });
  QObject::connect(state_->toDate, &QDateEdit::dateChanged, this,
                   [dateChanged](const QDate &) { dateChanged(); });
  QObject::connect(state_->table->selectionModel(),
                   &QItemSelectionModel::selectionChanged, this, [this]() {
                     if (!state_->restoringSelection) {
                       state_->detailsRequests->cancel();
                       state_->showDetailsPrompt();
                     }
                     state_->updateActions();
                   });
  QObject::connect(state_->viewButton, &QPushButton::clicked, this, [this]() {
    const auto resultId = state_->selectedId();
    if (resultId.isEmpty()) {
      return;
    }
    state_->setDetailsText(tr("Loading result details…"));
    state_->detailsRequests->requestDetails(
        resultId.toStdString(), [this, resultId](auto result) {
          if (!result.ok()) {
            state_->setDetailsText(
                tr("Cannot view result — %1")
                    .arg(QString::fromStdString(result.error().message)));
            return;
          }
          const auto &opened = result.value();
          // ResultStore validates that a readable Result has a nonempty
          // universe.
          const auto symbols =
              QString::fromStdString(opened.descriptor.universe.front());
          auto detailLines = QStringList{
              tr("Name: %1")
                  .arg(opened.displayName.empty()
                           ? resultId
                           : QString::fromStdString(opened.displayName)),
              tr("Result ID: %1").arg(resultId),
              tr("Symbol: %1").arg(symbols),
              tr("Range (UTC): %1 to %2 (end exclusive)")
                  .arg(QString::fromStdString(core::time::toIso8601(
                           opened.descriptor.range.start)),
                       QString::fromStdString(
                           core::time::toIso8601(opened.descriptor.range.end))),
              tr("Status: %1")
                  .arg(statusText(bindings::toResultRunStatus(opened.status))),
              tr("Final equity: %1")
                  .arg(moneyText(opened.summary.finalEquityMicrodollars)),
              tr("PnL: %1").arg(moneyText(opened.summary.pnlMicrodollars)),
              tr("Canonical hash: %1")
                  .arg(QString::fromStdString(opened.canonicalResultHash)),
              tr("Data: Available"),
          };
          appendCapabilityLines(detailLines, opened.capabilities);
          appendPersistedWarningLines(detailLines, opened);
          detailLines.append(
              tr("Terminal reason: %1")
                  .arg(opened.terminalReason.empty()
                           ? tr("None recorded")
                           : QString::fromStdString(opened.terminalReason)));
          state_->setDetailsText(detailLines.join('\n'));
        });
  });
  QObject::connect(state_->openButton, &QPushButton::clicked, this, [this]() {
    if (state_->openButton->isEnabled()) {
      emit openResultInReplay(state_->selectedId());
    }
  });
  QObject::connect(state_->renameButton, &QPushButton::clicked, this, [this]() {
    const auto resultId = state_->selectedId();
    const auto *selected = state_->selectedSummary();
    if (selected == nullptr || !state_->renameButton->isEnabled()) {
      return;
    }
    bool accepted = false;
    const auto current = QString::fromStdString(selected->displayName);
    const auto name =
        QInputDialog::getText(this, tr("Rename Result"), tr("Result name"),
                              QLineEdit::Normal, current, &accepted,
                              Qt::WindowFlags{}, Qt::ImhNone)
            .trimmed();
    if (!accepted) {
      return;
    }
    if (name.isEmpty() || name.toUtf8().size() > 160) {
      state_->message->setText(tr("Cannot rename — enter a name of at most "
                                  "160 UTF-8 bytes."));
      return;
    }
    state_->busy = true;
    state_->updateActions();
    state_->actionRequests->requestRename(
        resultId.toStdString(), name.toStdString(), [this](auto result) {
          state_->busy = false;
          if (!result.ok()) {
            state_->message->setText(
                tr("Cannot rename result — %1")
                    .arg(QString::fromStdString(result.error().message)));
            if (state_->pendingRefresh) {
              refresh();
            } else {
              state_->updateActions();
            }
            return;
          }
          state_->setDetailsText(
              tr("Select View Details to inspect this result."));
          refresh();
        });
  });
  QObject::connect(state_->trashButton, &QPushButton::clicked, this, [this]() {
    const auto resultId = state_->selectedId();
    if (resultId.isEmpty() || state_->busy || state_->showingTrash()) {
      return;
    }
    if (QMessageBox::question(this, tr("Move Result to Trash"),
                              tr("Move result %1 to Trash? You can restore it "
                                 "later.")
                                  .arg(resultId),
                              QMessageBox::Yes | QMessageBox::Cancel,
                              QMessageBox::Cancel) != QMessageBox::Yes) {
      return;
    }
    state_->busy = true;
    state_->updateActions();
    state_->actionRequests->requestMoveToTrash(
        resultId.toStdString(), [this, resultId](auto result) {
          state_->busy = false;
          if (!result.ok()) {
            state_->message->setText(
                tr("Cannot move result to Trash — %1")
                    .arg(QString::fromStdString(result.error().message)));
            if (state_->pendingRefresh) {
              refresh();
            } else {
              state_->updateActions();
            }
            return;
          }
          emit resultMovedToTrash(resultId);
          refresh();
        });
  });
  QObject::connect(
      state_->restoreButton, &QPushButton::clicked, this, [this]() {
        const auto resultId = state_->selectedId();
        if (resultId.isEmpty() || state_->busy || !state_->showingTrash()) {
          return;
        }
        state_->busy = true;
        state_->updateActions();
        state_->actionRequests->requestRestore(
            resultId.toStdString(), [this](auto result) {
              state_->busy = false;
              if (!result.ok()) {
                state_->message->setText(
                    tr("Cannot restore result — %1")
                        .arg(QString::fromStdString(result.error().message)));
                if (state_->pendingRefresh) {
                  refresh();
                } else {
                  state_->updateActions();
                }
                return;
              }
              refresh();
            });
      });
  state_->updateActions();
  refresh();
}

ResultsTab::~ResultsTab() = default;

void ResultsTab::refresh() {
  if (state_->busy) {
    state_->pendingRefresh = true;
    if (state_->displayedTrash != state_->showingTrash()) {
      state_->catalogRequests->cancel();
      state_->detailsRequests->cancel();
      state_->summaries.clear();
      state_->restoringSelection = true;
      state_->sourceModel->setEntries({});
      state_->restoringSelection = false;
      state_->setDetailsText(tr("Select a result to view its details."));
      state_->message->setText(tr("Waiting for the current operation…"));
      state_->updateActions();
    }
    return;
  }
  state_->pendingRefresh = false;
  const auto requestedTrash = state_->showingTrash();
  const auto sameLocation = state_->displayedTrash == requestedTrash;
  const auto selectedId = sameLocation ? state_->selectedId() : QString{};
  const auto previousDetails = state_->details->toPlainText();
  const auto previousDetailsScroll =
      state_->details->verticalScrollBar()->value();
  const auto previousTableScroll = state_->table->verticalScrollBar()->value();
  state_->detailsRequests->cancel();
  if (!sameLocation) {
    state_->summaries.clear();
    state_->restoringSelection = true;
    state_->sourceModel->setEntries({});
    state_->restoringSelection = false;
    state_->setDetailsText(tr("Select a result to view its details."));
  }
  state_->loading = true;
  state_->message->setText(tr("Loading results…"));
  state_->updateActions();
  state_->catalogRequests->requestCatalog(
      requestedTrash,
      [this, requestedTrash, selectedId, previousDetails, previousDetailsScroll,
       previousTableScroll](auto result) {
        state_->loading = false;
        if (!result.ok()) {
          state_->message->setText(
              tr("Cannot load results — %1")
                  .arg(QString::fromStdString(result.error().message)));
          state_->updateActions();
          return;
        }
        auto snapshot = std::move(result).value();
        state_->recoveryNotices->present(snapshot.notices);
        const auto currentSelectedId = state_->selectedId();
        const auto selectionUnchanged = currentSelectedId == selectedId;
        state_->restoringSelection = true;
        state_->summaries = std::move(snapshot.entries);
        state_->sourceModel->setEntries(state_->summaries);
        const auto restoreDetails = state_->restoreSelection(currentSelectedId);
        state_->table->verticalScrollBar()->setValue(previousTableScroll);
        state_->restoringSelection = false;
        state_->displayedTrash = requestedTrash;
        if (restoreDetails && selectionUnchanged &&
            previousDetails != tr("Loading result details…")) {
          state_->setDetailsText(previousDetails, previousDetailsScroll);
        } else {
          state_->showDetailsPrompt();
        }
        state_->updateCountMessage();
        state_->updateActions();
      });
}

} // namespace bte::frontend

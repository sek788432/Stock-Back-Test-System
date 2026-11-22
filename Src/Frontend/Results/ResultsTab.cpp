#include "Bte/Frontend/ResultsTab.h"

#include "DesktopTabStyle.h"
#include "ResultRecoveryNoticeLabel.h"

// IWYU pragma: no_include "Bte/Results/ResultStore.h"

#include "Bte/Bindings/ResultCatalogSnapshot.h"
#include "Bte/Bindings/ResultLibraryRequests.h"
#include "Bte/Core/Time.h"

#include <QAbstractItemView>
#include <QComboBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QList>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QSplitter>
#include <QStandardPaths>
#include <QTableWidget>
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

bool resultRowsMatchCatalog(
    const QTableWidget *table,
    const std::vector<bindings::ResultCatalogEntry> &summaries) {
  if (table->rowCount() != static_cast<int>(summaries.size())) {
    return false;
  }
  for (auto row = 0; row < table->rowCount(); ++row) {
    const auto &entry = summaries.at(static_cast<std::size_t>(row));
    const auto resultId = QString::fromStdString(entry.resultId);
    const auto expectedName =
        entry.displayName.empty()
            ? resultId
            : QString::fromStdString(entry.displayName);
    const auto expectedSaved =
        entry.available
            ? QDateTime::fromMSecsSinceEpoch(entry.savedUtcMillis,
                                             QTimeZone::UTC)
                  .toString(Qt::ISODate)
            : ResultsTab::tr("—");
    const auto expectedStatus = entry.available
                                    ? statusText(entry.status)
                                    : ResultsTab::tr("Unknown");
    const auto expectedAvailability =
        entry.available
            ? ResultsTab::tr("Available")
            : ResultsTab::tr("Unavailable — %1")
                  .arg(QString::fromStdString(entry.unavailableReason));
    const auto *name = table->item(row, 0);
    const auto *saved = table->item(row, 1);
    const auto *id = table->item(row, 2);
    const auto *status = table->item(row, 3);
    const auto *availability = table->item(row, 4);
    if (name == nullptr || saved == nullptr || id == nullptr ||
        status == nullptr || availability == nullptr ||
        name->text() != expectedName ||
        name->data(Qt::UserRole).toString() != resultId ||
        saved->text() != expectedSaved || id->text() != resultId ||
        id->toolTip() != resultId || status->text() != expectedStatus ||
        availability->text() != expectedAvailability) {
      return false;
    }
  }
  return true;
}

bool populateResultRows(
    QTableWidget *table,
    const std::vector<bindings::ResultCatalogEntry> &summaries,
    const QString &selectedId) {
  if (resultRowsMatchCatalog(table, summaries)) {
    for (const auto &entry : summaries) {
      if (QString::fromStdString(entry.resultId) == selectedId) {
        return entry.available;
      }
    }
    return false;
  }

  table->clearSelection();
  table->setRowCount(static_cast<int>(summaries.size()));
  auto restoreDetails = false;
  for (auto row = 0; row < table->rowCount(); ++row) {
    const auto &entry = summaries.at(static_cast<std::size_t>(row));
    auto *name = std::make_unique<QTableWidgetItem>(
                     entry.displayName.empty()
                         ? QString::fromStdString(entry.resultId)
                         : QString::fromStdString(entry.displayName))
                     .release();
    name->setData(Qt::UserRole, QString::fromStdString(entry.resultId));
    table->setItem(row, 0, name);
    auto *saved = std::make_unique<QTableWidgetItem>(
                      entry.available
                          ? QDateTime::fromMSecsSinceEpoch(entry.savedUtcMillis,
                                                           QTimeZone::UTC)
                                .toString(Qt::ISODate)
                          : ResultsTab::tr("—"))
                      .release();
    table->setItem(row, 1, saved);
    const auto resultId = QString::fromStdString(entry.resultId);
    auto resultIdItem = std::make_unique<QTableWidgetItem>(resultId);
    resultIdItem->setToolTip(resultId);
    table->setItem(row, 2, resultIdItem.release());
    table->setItem(row, 3,
                   std::make_unique<QTableWidgetItem>(
                       entry.available ? statusText(entry.status)
                                       : ResultsTab::tr("Unknown"))
                       .release());
    table->setItem(row, 4,
                   std::make_unique<QTableWidgetItem>(
                       entry.available ? ResultsTab::tr("Available")
                                       : ResultsTab::tr("Unavailable — %1")
                                             .arg(QString::fromStdString(
                                                 entry.unavailableReason)))
                       .release());
    if (!selectedId.isEmpty() &&
        QString::fromStdString(entry.resultId) == selectedId) {
      table->selectRow(row);
      restoreDetails = entry.available;
    }
  }
  return restoreDetails;
}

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
  QTableWidget *table{};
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
    const auto row = table->currentRow();
    if (row < 0 || row >= table->rowCount()) {
      return {};
    }
    const auto *item = table->item(row, 0);
    return item == nullptr ? QString{} : item->data(Qt::UserRole).toString();
  }

  [[nodiscard]] const bindings::ResultCatalogEntry *selectedSummary() const {
    const auto resultId = selectedId().toStdString();
    const auto entry =
        std::ranges::find_if(summaries, [&resultId](const auto &summary) {
          return summary.resultId == resultId;
        });
    return entry == summaries.end() ? nullptr : &*entry;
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

  state_->message =
      std::make_unique<QLabel>(tr("Loading saved results…"), this).release();
  state_->message->setObjectName("resultsStatusLabel");
  layout->addWidget(state_->message);
  state_->recoveryNotices = std::make_unique<ResultRecoveryNoticeLabel>(
                                "resultsRecoveryNoticesLabel", this)
                                .release();
  layout->addWidget(state_->recoveryNotices);
  state_->table = std::make_unique<QTableWidget>(0, 5, this).release();
  state_->table->setObjectName("resultsTable");
  state_->table->setAccessibleName(tr("Saved results list"));
  // Arrow keys navigate rows; Tab must remain available to reach actions.
  state_->table->setTabKeyNavigation(false);
  state_->table->setHorizontalHeaderLabels({tr("Name"), tr("Saved (UTC)"),
                                            tr("Result ID"), tr("Status"),
                                            tr("Availability")});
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

  QObject::connect(state_->location, &QComboBox::currentIndexChanged, this,
                   [this]() { refresh(); });
  QObject::connect(state_->refreshButton, &QPushButton::clicked, this,
                   &ResultsTab::refresh);
  QObject::connect(state_->table, &QTableWidget::itemSelectionChanged, this,
                   [this]() {
                     state_->detailsRequests->cancel();
                     state_->setDetailsText(
                         tr("Select View Details to inspect this result."));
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
      state_->table->setRowCount(0);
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
  state_->detailsRequests->cancel();
  if (!sameLocation) {
    state_->summaries.clear();
    state_->table->setRowCount(0);
    state_->setDetailsText(tr("Select a result to view its details."));
  }
  state_->loading = true;
  state_->message->setText(tr("Loading results…"));
  state_->updateActions();
  state_->catalogRequests->requestCatalog(
      requestedTrash, [this, requestedTrash, selectedId, previousDetails,
                       previousDetailsScroll](auto result) {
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
        state_->summaries = std::move(snapshot.entries);
        state_->displayedTrash = requestedTrash;
        const auto currentSelectedId = state_->selectedId();
        const auto selectionUnchanged = currentSelectedId == selectedId;
        const auto restoreDetails =
            populateResultRows(state_->table, state_->summaries,
                               currentSelectedId);
        if (restoreDetails && selectionUnchanged &&
            previousDetails != tr("Loading result details…")) {
          state_->setDetailsText(previousDetails, previousDetailsScroll);
        }
        state_->message->setText(
            state_->summaries.empty()
                ? tr("No results in this location.")
                : tr("%1 results").arg(state_->summaries.size()));
        state_->updateActions();
      });
}

} // namespace bte::frontend

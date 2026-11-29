#include "Bte/Frontend/ResultsTab.h"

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
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStandardPaths>
#include <QTableWidget>
#include <QTimeZone>
#include <QTimer>
#include <QVariant>
#include <QtCore/Qt>
#include <QtCore/qbytearray.h>
#include <QtCore/qchar.h>
#include <QtCore/qcontainerfwd.h>
#include <QtCore/qtenvironmentvariables.h>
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
  QTableWidget *table{};
  QLabel *listTitle{};
  QLabel *message{};
  ResultRecoveryNoticeLabel *recoveryNotices{};
  QLabel *details{};
  QScrollArea *detailsScrollArea{};
  QPushButton *refreshButton{};
  QPushButton *viewButton{};
  QPushButton *openButton{};
  QPushButton *renameButton{};
  QPushButton *trashButton{};
  QPushButton *restoreButton{};
  std::vector<bindings::ResultCatalogEntry> summaries;
  QString detailResultId;
  int catalogLocationIndex = -1;
  bool busy = false;
  bool catalogLoading = false;
  bool catalogAvailable = false;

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
    const auto canUse =
        !busy && !catalogLoading && catalogAvailable && selected != nullptr;
    location->setEnabled(!busy);
    refreshButton->setEnabled(!busy && !catalogLoading);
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
  setStyleSheet(R"(
    QWidget { background: #07111b; color: #dce9f5; }
    QPushButton, QComboBox { background: #0b2232; border: 1px solid #2b526b;
                           border-radius: 4px; padding: 8px; }
    QPushButton:enabled:hover { background: #123448; }
    QPushButton:disabled { color: #6f879b; }
    QLabel#resultsListTitle, QLabel#resultsDetailsTitle {
      color: #9fc3d6; font-weight: 600; padding: 4px 2px;
    }
    QTableWidget { background: #091d2b; gridline-color: #18384b;
                   selection-background-color: #174762; }
    QHeaderView::section { background: #102638; color: #b8d0df;
                           border: 0; border-bottom: 1px solid #2b526b;
                           padding: 6px; }
    QScrollArea { background: #07111b; border: 1px solid #18384b;
                  border-radius: 6px; }
  )");

  auto *layout = std::make_unique<QVBoxLayout>(this).release();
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

  auto *contentSplitter =
      std::make_unique<QSplitter>(Qt::Horizontal, this).release();
  contentSplitter->setObjectName("resultsContentSplitter");
  contentSplitter->setChildrenCollapsible(false);
  auto *listPanel = std::make_unique<QWidget>(contentSplitter).release();
  listPanel->setMinimumWidth(320);
  auto *listLayout = std::make_unique<QVBoxLayout>(listPanel).release();
  listLayout->setContentsMargins(0, 0, 8, 0);
  state_->listTitle =
      std::make_unique<QLabel>(tr("Saved results"), listPanel).release();
  state_->listTitle->setObjectName("resultsListTitle");
  listLayout->addWidget(state_->listTitle);

  state_->table = std::make_unique<QTableWidget>(0, 5, listPanel).release();
  state_->table->setObjectName("resultsTable");
  // Arrow keys navigate rows; Tab must remain available to reach actions.
  state_->table->setTabKeyNavigation(false);
  state_->table->setHorizontalHeaderLabels({tr("Name"), tr("Saved (UTC)"),
                                            tr("Result ID"), tr("Status"),
                                            tr("Availability")});
  state_->table->horizontalHeader()->setSectionResizeMode(0,
                                                          QHeaderView::Stretch);
  state_->table->horizontalHeader()->setSectionResizeMode(3,
                                                          QHeaderView::Fixed);
  state_->table->horizontalHeader()->setSectionResizeMode(4,
                                                          QHeaderView::Fixed);
  state_->table->setColumnWidth(3, 90);
  state_->table->setColumnWidth(4, 126);
  state_->table->hideColumn(1);
  state_->table->hideColumn(2);
  state_->table->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  state_->table->setSelectionBehavior(QAbstractItemView::SelectRows);
  state_->table->setSelectionMode(QAbstractItemView::SingleSelection);
  state_->table->setEditTriggers(QAbstractItemView::NoEditTriggers);
  listLayout->addWidget(state_->table, 1);

  auto *detailsPanel = std::make_unique<QWidget>(contentSplitter).release();
  auto *detailsLayout = std::make_unique<QVBoxLayout>(detailsPanel).release();
  detailsLayout->setContentsMargins(8, 0, 0, 0);
  auto *detailsTitle =
      std::make_unique<QLabel>(tr("Result details"), detailsPanel).release();
  detailsTitle->setObjectName("resultsDetailsTitle");
  detailsLayout->addWidget(detailsTitle);
  state_->detailsScrollArea =
      std::make_unique<QScrollArea>(detailsPanel).release();
  state_->detailsScrollArea->setObjectName("resultsDetailsScrollArea");
  state_->detailsScrollArea->setAccessibleName(tr("Result details"));
  state_->detailsScrollArea->setAccessibleDescription(
      tr("Use Page Up and Page Down to scroll result details."));
  state_->detailsScrollArea->setFocusPolicy(Qt::StrongFocus);
  state_->detailsScrollArea->setFrameShape(QFrame::NoFrame);
  state_->detailsScrollArea->setWidgetResizable(true);
  state_->detailsScrollArea->setHorizontalScrollBarPolicy(
      Qt::ScrollBarAlwaysOff);
  state_->detailsScrollArea->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
  state_->details =
      std::make_unique<QLabel>(tr("Select a result to view its details."))
          .release();
  state_->details->setObjectName("resultsDetailsLabel");
  state_->details->setWordWrap(true);
  state_->details->setTextFormat(Qt::PlainText);
  state_->details->setAlignment(Qt::AlignLeft | Qt::AlignTop);
  state_->details->setTextInteractionFlags(Qt::TextSelectableByMouse |
                                           Qt::TextSelectableByKeyboard);
  state_->details->setMargin(12);
  state_->detailsScrollArea->setWidget(state_->details);
  detailsLayout->addWidget(state_->detailsScrollArea, 1);
  contentSplitter->addWidget(listPanel);
  contentSplitter->addWidget(detailsPanel);
  contentSplitter->setStretchFactor(0, 0);
  contentSplitter->setStretchFactor(1, 1);
  contentSplitter->setSizes({400, 720});
  layout->addWidget(contentSplitter, 1);

  QObject::connect(state_->location, &QComboBox::currentIndexChanged, this,
                   [this]() { refresh(); });
  QObject::connect(state_->refreshButton, &QPushButton::clicked, this,
                   &ResultsTab::refresh);
  QObject::connect(state_->table, &QTableWidget::itemSelectionChanged, this,
                   [this]() {
                     state_->updateActions();
                     loadSelectedDetails(DetailScrollBehavior::resetToTop);
                   });
  QObject::connect(state_->viewButton, &QPushButton::clicked, this, [this]() {
    loadSelectedDetails(DetailScrollBehavior::preservePosition);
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
            state_->updateActions();
            return;
          }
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
            state_->updateActions();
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
                state_->updateActions();
                return;
              }
              refresh();
            });
      });
  state_->updateActions();
  refresh();
}

ResultsTab::~ResultsTab() = default;

void ResultsTab::loadSelectedDetails(
    const DetailScrollBehavior scrollBehavior) {
  const auto resultId = state_->selectedId();
  const auto preserveScroll =
      scrollBehavior == DetailScrollBehavior::preservePosition;
  const auto sameResult = !resultId.isEmpty() &&
                          resultId == state_->detailResultId && preserveScroll;
  const auto previousScroll =
      sameResult ? state_->detailsScrollArea->verticalScrollBar()->value() : 0;
  if (!sameResult) {
    state_->detailsScrollArea->verticalScrollBar()->setValue(0);
  }
  state_->detailResultId = resultId;
  state_->detailsRequests->cancel();
  if (resultId.isEmpty()) {
    state_->details->setText(tr("Select a result to view its details."));
    return;
  }

  if (state_->showingTrash()) {
    const auto *summary = state_->selectedSummary();
    if (summary == nullptr) {
      state_->details->setText(tr("Result details are unavailable."));
      return;
    }
    const auto displayName = summary->displayName.empty()
                                 ? resultId
                                 : QString::fromStdString(summary->displayName);
    auto detailLines = QStringList{
        tr("Name: %1").arg(displayName),
        tr("Result ID: %1").arg(resultId),
        tr("Status: %1").arg(statusText(summary->status)),
    };
    detailLines.append(
        summary->available
            ? tr("This result is in Trash. Restore it to view details.")
            : tr("This result is in Trash and cannot be restored — %1")
                  .arg(QString::fromStdString(summary->unavailableReason)));
    state_->details->setText(detailLines.join('\n'));
    return;
  }

  if (!sameResult ||
      state_->details->text() == tr("Select a result to view its details.")) {
    state_->details->setText(tr("Loading result details…"));
  }
  state_->detailsRequests->requestDetails(
      resultId.toStdString(), [this, resultId, previousScroll](auto result) {
        if (state_->selectedId() != resultId ||
            state_->detailResultId != resultId) {
          return;
        }
        if (!result.ok()) {
          state_->details->setText(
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
                .arg(QString::fromStdString(
                         core::time::toIso8601(opened.descriptor.range.start)),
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
        state_->details->setText(detailLines.join('\n'));
        QTimer::singleShot(
            0, state_->detailsScrollArea, [this, resultId, previousScroll]() {
              if (state_->selectedId() == resultId) {
                auto *scrollBar =
                    state_->detailsScrollArea->verticalScrollBar();
                scrollBar->setValue(std::clamp(previousScroll,
                                               scrollBar->minimum(),
                                               scrollBar->maximum()));
              }
            });
      });
}

void ResultsTab::refresh() {
  if (state_->busy) {
    return;
  }
  const auto locationIndex = state_->location->currentIndex();
  const auto locationChanged = state_->catalogLocationIndex != locationIndex;
  state_->catalogLocationIndex = locationIndex;
  state_->listTitle->setText(state_->showingTrash() ? tr("Trash")
                                                    : tr("Saved results"));
  if (locationChanged) {
    state_->detailsRequests->cancel();
    state_->summaries.clear();
    {
      const QSignalBlocker blocker{state_->table};
      state_->table->clearSelection();
      state_->table->setCurrentCell(-1, -1);
      state_->table->setRowCount(0);
    }
    state_->detailResultId.clear();
    state_->details->setText(tr("Select a result to view its details."));
    state_->detailsScrollArea->verticalScrollBar()->setValue(0);
    state_->catalogAvailable = false;
  }
  state_->catalogLoading = true;
  state_->message->setText(tr("Loading results…"));
  state_->updateActions();
  state_->catalogRequests->requestCatalog(
      state_->showingTrash(), [this](auto result) {
        state_->catalogLoading = false;
        if (!result.ok()) {
          state_->message->setText(
              tr("Cannot load results — %1")
                  .arg(QString::fromStdString(result.error().message)));
          state_->catalogAvailable = false;
          state_->updateActions();
          return;
        }
        auto snapshot = std::move(result).value();
        state_->recoveryNotices->present(snapshot.notices);
        const auto selectedId = state_->selectedId();
        state_->summaries = std::move(snapshot.entries);
        const QSignalBlocker blocker{state_->table};
        state_->table->clearSelection();
        state_->table->setCurrentCell(-1, -1);
        state_->table->setRowCount(static_cast<int>(state_->summaries.size()));
        auto selectedRow = -1;
        for (auto row = 0; row < state_->table->rowCount(); ++row) {
          const auto &entry =
              state_->summaries.at(static_cast<std::size_t>(row));
          auto *name = std::make_unique<QTableWidgetItem>(
                           entry.displayName.empty()
                               ? QString::fromStdString(entry.resultId)
                               : QString::fromStdString(entry.displayName))
                           .release();
          name->setData(Qt::UserRole, QString::fromStdString(entry.resultId));
          state_->table->setItem(row, 0, name);
          auto *saved = std::make_unique<QTableWidgetItem>(
                            QDateTime::fromMSecsSinceEpoch(entry.savedUtcMillis,
                                                           QTimeZone::UTC)
                                .toString(Qt::ISODate))
                            .release();
          state_->table->setItem(row, 1, saved);
          state_->table->setItem(row, 2,
                                 std::make_unique<QTableWidgetItem>(
                                     QString::fromStdString(entry.resultId))
                                     .release());
          state_->table->setItem(
              row, 3,
              std::make_unique<QTableWidgetItem>(statusText(entry.status))
                  .release());
          auto *availability =
              std::make_unique<QTableWidgetItem>(
                  entry.available ? tr("Available")
                                  : tr("Unavailable — %1")
                                        .arg(QString::fromStdString(
                                            entry.unavailableReason)))
                  .release();
          availability->setToolTip(availability->text());
          state_->table->setItem(row, 4, availability);
          if (QString::fromStdString(entry.resultId) == selectedId) {
            selectedRow = row;
          }
        }
        if (selectedRow >= 0) {
          state_->table->setCurrentCell(selectedRow, 0);
          state_->table->selectRow(selectedRow);
        }
        state_->catalogAvailable = true;
        state_->message->setText(
            state_->summaries.empty()
                ? tr("No results in this location.")
                : tr("%1 results").arg(state_->summaries.size()));
        if (selectedRow >= 0) {
          loadSelectedDetails(DetailScrollBehavior::preservePosition);
        } else {
          loadSelectedDetails(DetailScrollBehavior::resetToTop);
        }
        state_->updateActions();
      });
}

} // namespace bte::frontend

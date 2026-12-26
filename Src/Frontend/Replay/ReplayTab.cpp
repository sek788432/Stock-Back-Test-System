#include "Bte/Frontend/ReplayTab.h"
#include "Bte/Core/Time.h"

#include "ResultRecoveryNoticeLabel.h"

// IWYU pragma: no_include "Bte/Results/ResultStore.h"

#include "Bte/Bindings/ReplayDataLoader.h"
#include "Bte/Bindings/ReplayPreviewRequests.h"
#include "Bte/Bindings/ReplaySessionVm.h"
#include "Bte/Bindings/ResultCatalogSnapshot.h"
#include "Bte/Bindings/ResultReplay.h"
#include "Bte/Bindings/ResultReplayRequests.h"
#include "Bte/Core/Result.h"
#include "Bte/Frontend/IChartView.h"
#include "Bte/Frontend/QtChartsCandlestickView.h"
#include "Bte/Frontend/ReplayBarViewport.h"

#include "ReplayCursorRestoration.h"
#include "ReplayTabSections.h"
#include "ReplayTabStyle.h"

#include <QComboBox>
#include <QDateEdit>
#include <QDateTime>
#include <QDoubleSpinBox>
#include <QFrame>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QList>
#include <QLocale>
#include <QObject>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QShortcut>
#include <QSplitter>
#include <QStandardItemModel>
#include <QStandardPaths>
#include <QString>
#include <QTableWidget>
#include <QTimer>
#include <QToolButton>
#include <QVariant>
#include <QtCore/Qt>
#include <QtCore/qabstractitemmodel.h>
#include <QtCore/qtenvironmentvariables.h>
#include <QtCore/qtimezone.h>
#include <QtGlobal>
#include <QtGui/qkeysequence.h>
#include <QtWidgets/qslider.h>

#include <algorithm> // IWYU pragma: keep
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string> // IWYU pragma: keep
#include <string_view>
#include <utility>
#include <vector>

// libstdc++ attributes ranges algorithm return types to this header.
#if defined(__GLIBCXX__)
#include <ranges>
#endif

#include "Bte/Core/Bar.h"

namespace bte::frontend {
using bte::bindings::ReplaySessionVm;

namespace {

constexpr std::size_t maximumPlaybackBatchSize = 32;
constexpr std::string_view hourlySourceTimeframe{"ohlcv-1h"};
constexpr std::string_view dailySourceTimeframe{"ohlcv-1d"};

void restoreReplayCursor(bindings::ResultReplay &replay,
                         const core::Timestamp anchor) {
  if (const auto position =
          detail::replayCursorPosition(replay.timeline(), anchor);
      position.has_value()) {
    (void)replay.seek(*position);
  }
}

void updatePreviewTimeframes(const ReplaySetupControls &setup) {
  const auto sourceTimeframe =
      setup.symbolCombo->currentData(Qt::UserRole).toString();
  const auto previousTimeframe = setup.schemaCombo->currentText();
  const QSignalBlocker blockedSignals{setup.schemaCombo};
  setup.schemaCombo->clear();
  if (sourceTimeframe ==
      QString::fromLatin1(
          hourlySourceTimeframe.data(),
          static_cast<qsizetype>(hourlySourceTimeframe.size()))) {
    setup.schemaCombo->addItems({"ohlcv-1d", "ohlcv-1h"});
  } else if (sourceTimeframe ==
             QString::fromLatin1(
                 dailySourceTimeframe.data(),
                 static_cast<qsizetype>(dailySourceTimeframe.size()))) {
    setup.schemaCombo->addItem("ohlcv-1d");
  }
  const auto previousIndex = setup.schemaCombo->findText(previousTimeframe);
  setup.schemaCombo->setCurrentIndex(previousIndex >= 0 ? previousIndex : 0);
}

void populatePreviewSources(const ReplaySetupControls &setup) {
  const auto catalog =
      bindings::availableReplaySources(bindings::replayCsvDataDirectory());
  if (!catalog.ok()) {
    setup.symbolCombo->addItem(ReplayTab::tr("Source catalog unavailable"));
    setup.symbolCombo->setToolTip(
        QString::fromStdString(catalog.error().message));
    setup.symbolCombo->setEnabled(false);
    setup.schemaCombo->setEnabled(false);
    setup.loadButton->setEnabled(false);
    return;
  }

  for (const auto &source : catalog.value()) {
    if (source.timeframe != hourlySourceTimeframe &&
        source.timeframe != dailySourceTimeframe) {
      continue;
    }
    setup.symbolCombo->addItem(QString::fromStdString(source.symbol),
                               QString::fromStdString(source.timeframe));
  }
  if (setup.symbolCombo->count() == 0) {
    setup.symbolCombo->addItem(ReplayTab::tr("No supported CSV sources"));
    setup.symbolCombo->setEnabled(false);
    setup.schemaCombo->setEnabled(false);
    setup.loadButton->setEnabled(false);
    return;
  }
  updatePreviewTimeframes(setup);
}

void setLabelText(QLabel *label, const QString &text) {
  label->setText(text);
  label->setAccessibleName(text);
}

int timerIntervalForSpeed(const QString &speed) {
  if (speed == "5x") {
    return 200;
  }
  if (speed == "10x") {
    return 100;
  }
  if (speed == "max") {
    return 0;
  }
  return 1000;
}

QString formatMoney(const double value) {
  return QLocale{QLocale::English, QLocale::UnitedStates}.toCurrencyString(
      value, "$");
}

QString formatPrice(const double value) {
  return QString{"$%1"}.arg(value, 0, 'f', 2);
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): distinct inputs
std::filesystem::path defaultApplicationStore(const char *environmentName,
                                              const char *leaf) {
  const auto configured = qEnvironmentVariable(environmentName);
  if (!configured.isEmpty()) {
    return std::filesystem::path{configured.toStdU16String()};
  }
  return std::filesystem::path{QStandardPaths::writableLocation(
                                   QStandardPaths::AppLocalDataLocation)
                                   .toStdU16String()} /
         leaf;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): distinct UI text roles
QTableWidgetItem *makeItem(const QString &text,
                           const QString &accessibleDescription = {}) {
  auto item = std::make_unique<QTableWidgetItem>(text);
  if (!accessibleDescription.isEmpty()) {
    item->setData(Qt::AccessibleDescriptionRole, accessibleDescription);
  }
  return item.release();
}

void appendResultCatalogEntries(
    QComboBox *combo,
    const std::vector<bindings::ResultCatalogEntry> &entries) {
  combo->clear();
  for (const auto &summary : entries) {
    const auto resultId = QString::fromStdString(summary.resultId);
    const auto displayName = QString::fromStdString(summary.displayName);
    combo->addItem(displayName.isEmpty() ? resultId
                                         : ReplayTab::tr("%1 — %2").arg(
                                               displayName, resultId.left(8)),
                   resultId);
    const auto index = combo->count() - 1;
    combo->setItemData(index, summary.available, Qt::UserRole + 1);
    combo->setItemData(index, QString::fromStdString(summary.unavailableReason),
                       Qt::ToolTipRole);
    auto *model = qobject_cast<QStandardItemModel *>(combo->model());
    if (model != nullptr && model->item(index) != nullptr) {
      model->item(index)->setEnabled(summary.available);
    }
  }
}

} // namespace

std::optional<std::size_t> detail::replayCursorPosition(
    const std::span<const bindings::ResultReplayFrame> timeline,
    const core::Timestamp anchor) {
  const auto utcDate = std::chrono::floor<std::chrono::days>(anchor);
  const auto dateOf = [](const auto &frame) {
    return std::chrono::floor<std::chrono::days>(frame.candle.ts);
  };
  const auto firstFrameOnDate =
      std::ranges::lower_bound(timeline, utcDate, {}, dateOf);

  const auto nearestPriorPosition = [&]() -> std::optional<std::size_t> {
    const auto priorPosition =
        std::ranges::upper_bound(timeline, anchor, {}, [](const auto &frame) {
          return frame.candle.ts;
        });
    if (priorPosition == timeline.begin()) {
      return std::nullopt;
    }
    return static_cast<std::size_t>(priorPosition - timeline.begin() - 1);
  };

  if (firstFrameOnDate == timeline.end()) {
    return nearestPriorPosition();
  }
  // Daily frames anchor at midnight; resolve their date first so a missing
  // midnight hourly bar cannot select the prior day.
  if (dateOf(*firstFrameOnDate) != utcDate) {
    return nearestPriorPosition();
  }
  const auto nextUtcDate = utcDate + std::chrono::days{1};
  const auto firstFrameAfterDate = std::ranges::lower_bound(
      firstFrameOnDate, timeline.end(), nextUtcDate, {}, dateOf);
  const auto withinDayPosition = std::ranges::lower_bound(
      firstFrameOnDate, firstFrameAfterDate, anchor, {},
      [](const auto &frame) { return frame.candle.ts; });
  const auto selectedPosition = withinDayPosition == firstFrameAfterDate
                                    ? firstFrameAfterDate - 1
                                    : withinDayPosition;
  return static_cast<std::size_t>(selectedPosition - timeline.begin());
}

struct ReplayTab::State final {
  struct ChartUpdate final {
    bool resultChanged = false;
    bool movingBackward = false;
    std::size_t previousPresentedFrameCount = 0;
  };

  State() = default;
  State(const State &) = delete;
  State &operator=(const State &) = delete;
  State(State &&) = delete;
  State &operator=(State &&) = delete;
  ~State() = default;

  ChartUpdate synchronizeChart(IChartView &chartView,
                               const bindings::ResultReplay &replay,
                               const bool dailyTimeframe) {
    const auto frames = replay.timeline().subspan(rangeFirst);
    const auto nextPresentedFrameCount =
        std::min(frames.size(), replay.currentIndex() - rangeFirst + 1);
    const auto resultChanged = chartedResultReplay != &replay ||
                               (chartedDailyTimeframe.has_value() &&
                                *chartedDailyTimeframe != dailyTimeframe);
    const auto previousCachedFrameCount = cachedFrameCount;
    const auto previousPresentedFrameCount = presentedFrameCount;
    const auto movingBackward =
        !resultChanged && nextPresentedFrameCount < previousPresentedFrameCount;

    if (resultChanged) {
      auto bars = std::vector<core::Bar>{};
      auto markers = std::vector<ChartMarker>{};
      bars.reserve(nextPresentedFrameCount);
      for (auto index = std::size_t{0}; index < nextPresentedFrameCount;
           ++index) {
        const auto &frame = frames[index];
        bars.push_back(frame.candle);
        for (const auto &fill : frame.fills) {
          markers.push_back({.timestamp = fill.timestamp,
                             .price = fill.price,
                             .isBuy = fill.isBuy,
                             .candleTimestamp = frame.candle.ts});
        }
      }
      chartView.setBarWindow(bars);
      chartView.setMarkers(markers);
      cachedFrameCount = nextPresentedFrameCount;
    } else if (nextPresentedFrameCount > previousCachedFrameCount) {
      auto bars = std::vector<core::Bar>{};
      auto markers = std::vector<ChartMarker>{};
      bars.reserve(nextPresentedFrameCount - previousCachedFrameCount);
      for (auto index = previousCachedFrameCount;
           index < nextPresentedFrameCount; ++index) {
        const auto &frame = frames[index];
        bars.push_back(frame.candle);
        for (const auto &fill : frame.fills) {
          markers.push_back({.timestamp = fill.timestamp,
                             .price = fill.price,
                             .isBuy = fill.isBuy,
                             .candleTimestamp = frame.candle.ts});
        }
      }
      chartView.appendBars(bars);
      chartView.appendMarkers(markers);
      cachedFrameCount = nextPresentedFrameCount;
    } else if (nextPresentedFrameCount != previousPresentedFrameCount) {
      chartView.setReachedBarCount(nextPresentedFrameCount);
    }

    chartedResultReplay = &replay;
    chartedDailyTimeframe = dailyTimeframe;
    presentedFrameCount = nextPresentedFrameCount;
    return {.resultChanged = resultChanged,
            .movingBackward = movingBackward,
            .previousPresentedFrameCount = previousPresentedFrameCount};
  }

  static void
  updateTradeLog(QTableWidget &table,
                 const std::span<const bindings::ResultReplayFrame> frames,
                 const std::size_t nextPresentedFrameCount,
                 const ChartUpdate &chartUpdate) {
    if (chartUpdate.resultChanged) {
      table.setRowCount(0);
    } else if (chartUpdate.movingBackward) {
      auto removedTradeRows = 0;
      for (auto index = nextPresentedFrameCount;
           index < chartUpdate.previousPresentedFrameCount; ++index) {
        removedTradeRows += static_cast<int>(frames[index].fills.size());
      }
      table.setRowCount(std::max(0, table.rowCount() - removedTradeRows));
    }

    auto nextTradeRow = table.rowCount();
    auto addedTradeRows = 0;
    auto firstTradeFrame = std::size_t{0};
    if (!chartUpdate.resultChanged) {
      firstTradeFrame = chartUpdate.movingBackward
                            ? nextPresentedFrameCount
                            : chartUpdate.previousPresentedFrameCount;
    }
    for (auto index = firstTradeFrame; index < nextPresentedFrameCount;
         ++index) {
      addedTradeRows += static_cast<int>(frames[index].fills.size());
    }
    if (addedTradeRows != 0) {
      table.setRowCount(nextTradeRow + addedTradeRows);
    }

    QSignalBlocker cellUpdates{table.model()};
    for (auto index = firstTradeFrame; index < nextPresentedFrameCount;
         ++index) {
      for (const auto &fill : frames[index].fills) {
        const auto milliseconds =
            std::chrono::duration_cast<std::chrono::milliseconds>(
                fill.timestamp.time_since_epoch())
                .count();
        const auto row = nextTradeRow++;
        const auto timeText =
            QDateTime::fromMSecsSinceEpoch(milliseconds, QTimeZone::UTC)
                .toString(Qt::ISODate);
        const auto sideText =
            fill.isBuy ? ReplayTab::tr("Buy") : ReplayTab::tr("Sell");
        const auto priceText = formatPrice(fill.price);
        const auto quantityText = QString::number(fill.quantityShares);
        const auto amountText = formatMoney(fill.amount);
        const auto fillDescription =
            ReplayTab::tr("%1 fill: %2 shares at %3, amount %4, %5")
                .arg(sideText, quantityText, priceText, amountText, timeText);
        table.setItem(row, 0, makeItem(timeText, fillDescription));
        table.setItem(row, 1, makeItem(sideText, fillDescription));
        table.setItem(row, 2, makeItem(priceText, fillDescription));
        table.setItem(row, 3, makeItem(quantityText, fillDescription));
        table.setItem(row, 4, makeItem(amountText, fillDescription));
        table.setItem(row, 5, makeItem(QString{}, fillDescription));
      }
    }
    cellUpdates.unblock();
    if (addedTradeRows != 0) {
      auto *model = table.model();
      emit model->dataChanged(model->index(nextTradeRow - addedTradeRows, 0),
                              model->index(nextTradeRow - 1, 5));
    }
  }

  std::unique_ptr<bindings::ResultReplayRequests> catalogRequests;
  std::unique_ptr<bindings::ResultReplayRequests> openRequests;
  std::unique_ptr<bindings::ReplayPreviewRequests> previewRequests;
  std::shared_ptr<bindings::ResultReplay> resultReplay;
  const bindings::ResultReplay *chartedResultReplay = nullptr;
  std::optional<bool> chartedDailyTimeframe;
  std::size_t cachedFrameCount = 0;
  std::size_t presentedFrameCount = 0;
  std::function<void(const QString &, std::optional<core::Timestamp>, bool)>
      requestOpen;
  std::function<void()> reloadCatalog;
  ReplaySetupControls setupControls;
  QLabel *modeSourceLabel = nullptr;
  std::optional<QString> resultCatalogError;
  QString requestedResultId;
  std::size_t rangeFirst = 0;
  std::size_t rangeEnd = 0;
  bool resultMode = true;
  bool resultRequestMade = false;
  bool openingResult = false;
  bool refreshCatalogAfterOpen = false;
};

void ReplayTab::updateModeSource() {
  const auto &setup = state_->setupControls;
  auto summary =
      state_->resultMode ? tr("Result replay") : tr("Bar-only preview");
  if (state_->resultMode) {
    auto source = state_->requestedResultId;
    if (source.isEmpty()) {
      source = setup.resultCombo->currentText().trimmed();
    }
    if (!source.isEmpty()) {
      summary += tr(" · %1").arg(source);
    }
    const auto timeframe = setup.resultTimeframeCombo->currentText();
    summary += tr(" · %1").arg(timeframe);
  } else {
    const auto symbol = setup.symbolCombo->currentText();
    const auto timeframe = setup.schemaCombo->currentText();
    summary += tr(" · %1").arg(symbol);
    if (!timeframe.isEmpty()) {
      summary += tr(" · %1").arg(timeframe);
    }
  }
  setLabelText(state_->modeSourceLabel, summary);
  const auto catalogError = state_->resultCatalogError.value_or(QString{});
  if (!state_->resultMode && !catalogError.isEmpty()) {
    setLabelText(setup.resultStatusLabel, catalogError);
  }
  setup.resultStatusLabel->setVisible(state_->resultMode ||
                                      !catalogError.isEmpty());
}

ReplayTab::ReplayTab(QWidget *parent)
    : ReplayTab(defaultApplicationStore("BTE_RESULT_STORE", "Results"),
                defaultApplicationStore("BTE_DATA_STORE", "Data"), parent) {}

// NOLINTNEXTLINE(readability-function-cognitive-complexity): Qt wiring
ReplayTab::ReplayTab(std::filesystem::path resultStore,
                     std::filesystem::path dataStore, QWidget *parent)
    : QWidget(parent),
      focusIndicator_(std::make_unique<QFrame>(this).release()),
      state_(std::make_unique<State>()) {
  state_->catalogRequests = std::make_unique<bindings::ResultReplayRequests>(
      resultStore, dataStore, this);
  state_->catalogRequests->setObjectName("resultReplayCatalogRequests");
  state_->openRequests = std::make_unique<bindings::ResultReplayRequests>(
      std::move(resultStore), std::move(dataStore), this);
  state_->openRequests->setObjectName("resultReplayOpenRequests");
  state_->previewRequests =
      std::make_unique<bindings::ReplayPreviewRequests>(this);
  state_->previewRequests->setObjectName("replayPreviewRequests");
  setObjectName("replayTab");
  setAccessibleName("K-line replay tab");
  setFocusPolicy(Qt::StrongFocus);
  focusIndicator_->setObjectName("replayPageFocusIndicator");
  focusIndicator_->setAccessibleName(tr("Replay page focus indicator"));
  focusIndicator_->setFrameShape(QFrame::Box);
  focusIndicator_->setFrameShadow(QFrame::Plain);
  focusIndicator_->setLineWidth(2);
  focusIndicator_->setFocusPolicy(Qt::NoFocus);
  focusIndicator_->setAttribute(Qt::WA_TransparentForMouseEvents);
  focusIndicator_->setGeometry(rect());
  focusIndicator_->hide();
  focusIndicator_->raise();
  setStyleSheet(replayTabStyleSheet());

  auto *outer = std::make_unique<QVBoxLayout>(this).release();
  outer->setContentsMargins(0, 0, 0, 0);
  outer->setSpacing(0);

  auto *scrollArea = std::make_unique<QScrollArea>(this).release();
  scrollArea->setObjectName("replayScrollArea");
  scrollArea->setAccessibleName("Replay scroll area");
  scrollArea->setWidgetResizable(true);
  scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  scrollArea->setFrameShape(QFrame::NoFrame);

  auto *content = std::make_unique<QWidget>(scrollArea).release();
  content->setObjectName("replayScrollContent");
  content->setAccessibleName("Replay scroll content");
  scrollArea->setWidget(content);
  outer->addWidget(scrollArea);

  auto *root = std::make_unique<QVBoxLayout>(content).release();
  root->setContentsMargins(14, 12, 14, 12);
  root->setSpacing(8);

  auto headerRowOwner = std::make_unique<QHBoxLayout>();
  auto *headerRow = headerRowOwner.get();
  auto headerTextOwner = std::make_unique<QVBoxLayout>();
  auto *headerText = headerTextOwner.get();
  headerText->setSpacing(2);
  auto *title = std::make_unique<QLabel>(tr("K-line Replay"), this).release();
  title->setObjectName("replayTitleLabel");
  title->setAccessibleName("K-line Replay");
  headerText->addWidget(title);
  auto *activeSource = std::make_unique<QLabel>(this).release();
  activeSource->setObjectName("replayActiveSourceLabel");
  activeSource->setWordWrap(true);
  headerText->addWidget(activeSource);
  headerRow->addLayout(headerTextOwner.release());
  headerRow->addStretch(1);
  root->addLayout(headerRowOwner.release());

  auto *recoveryNotices = std::make_unique<ResultRecoveryNoticeLabel>(
                              "replayRecoveryNoticesLabel", content)
                              .release();
  root->addWidget(recoveryNotices);

  const auto setup = makeReplaySetupControls(this);
  state_->setupControls = setup;
  populatePreviewSources(setup);
  const auto previewSourceAvailable = setup.loadButton->isEnabled();
  auto *modeSourceLabel = std::make_unique<QLabel>(this).release();
  state_->modeSourceLabel = modeSourceLabel;
  modeSourceLabel->setObjectName("replayModeSourceLabel");
  modeSourceLabel->setAccessibleName("Replay mode and source");
  modeSourceLabel->setWordWrap(true);
  auto *setupToggle = std::make_unique<QToolButton>(this).release();
  setupToggle->setObjectName("replaySetupToggleButton");
  setupToggle->setAccessibleName("Show or hide replay setup");
  setupToggle->setText(tr("Show replay setup"));
  setupToggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
  setupToggle->setArrowType(Qt::RightArrow);
  setupToggle->setCheckable(true);
  setupToggle->setFocusPolicy(Qt::StrongFocus);
  setup.box->setVisible(false);
  root->addWidget(setupToggle, 0, Qt::AlignLeft);
  root->addWidget(setup.box);

  auto *contextPanel = std::make_unique<QFrame>(content).release();
  contextPanel->setObjectName("replayContextPanel");
  contextPanel->setAccessibleName("Current replay mode, source, and status");
  auto *contextLayout = std::make_unique<QVBoxLayout>(contextPanel).release();
  contextLayout->setContentsMargins(12, 8, 12, 8);
  contextLayout->setSpacing(3);
  contextLayout->addWidget(modeSourceLabel);
  auto *statusRow = std::make_unique<QHBoxLayout>().release();
  statusRow->setSpacing(10);
  statusRow->addWidget(setup.resultStatusLabel, 1);
  statusRow->addWidget(setup.partialLabel, 0,
                       Qt::AlignRight | Qt::AlignVCenter);
  contextLayout->addLayout(statusRow);
  root->addWidget(contextPanel);

  const auto updateReplayModeSource = [this] { updateModeSource(); };
  updateReplayModeSource();

  const auto playback = makeReplayPlaybackControls(this);
  root->addWidget(playback.bar);

  const auto chart = makeReplayChartSection(this);
  const auto portfolio = makeReplayPortfolioSection(this);
  const auto tradeLog = makeReplayTradeLogSection(this);

  auto *detailsPanel = std::make_unique<QWidget>(this).release();
  detailsPanel->setObjectName("replayDetailsPanel");
  detailsPanel->setAccessibleName("Replay portfolio and trade details");
  auto *detailsLayout = std::make_unique<QVBoxLayout>(detailsPanel).release();
  detailsLayout->setContentsMargins(0, 0, 0, 0);
  detailsLayout->setSpacing(8);
  detailsLayout->addWidget(portfolio.box);
  detailsLayout->addWidget(tradeLog.panel, 1);

  auto *chartTradeSplitter =
      std::make_unique<QSplitter>(Qt::Vertical, this).release();
  chartTradeSplitter->setObjectName("replayChartTradeSplitter");
  chartTradeSplitter->setAccessibleName(
      "Adjust chart and replay details height");
  chartTradeSplitter->setChildrenCollapsible(false);
  chartTradeSplitter->addWidget(chart.panel);
  chartTradeSplitter->addWidget(detailsPanel);
  chartTradeSplitter->setStretchFactor(0, 5);
  chartTradeSplitter->setStretchFactor(1, 2);
  chartTradeSplitter->setSizes({600, 220});
  root->addWidget(chartTradeSplitter, 1);

  connect(setupToggle, &QToolButton::toggled, this,
          [setupToggle, setup](const bool expanded) {
            setup.box->setVisible(expanded);
            setupToggle->setText(expanded ? ReplayTab::tr("Hide replay setup")
                                          : ReplayTab::tr("Show replay setup"));
            setupToggle->setArrowType(expanded ? Qt::DownArrow
                                               : Qt::RightArrow);
          });

  auto replaySession = std::make_shared<ReplaySessionVm>();
  auto *replayTimer = std::make_unique<QTimer>(this).release();
  replayTimer->setObjectName("replayPlaybackTimer");
  replayTimer->setTimerType(Qt::PreciseTimer);
  replayTimer->setInterval(
      timerIntervalForSpeed(playback.speedCombo->currentText()));

  const auto updateLegacyPortfolio = [=]() {
    const auto snapshot = replaySession->portfolioSnapshot();
    setLabelText(portfolio.cashLabel,
                 tr("Cash: %1").arg(formatMoney(snapshot.cash)));
    setLabelText(portfolio.positionLabel,
                 tr("Position: %1").arg(snapshot.position, 0, 'f', 0));
    setLabelText(portfolio.marketValueLabel,
                 tr("Market: %1").arg(formatMoney(snapshot.marketValue)));
    setLabelText(portfolio.equityLabel,
                 tr("Equity: %1").arg(formatMoney(snapshot.equity)));
    setLabelText(portfolio.pnlLabel,
                 tr("PnL: %1").arg(formatMoney(snapshot.pnl)));
    setLabelText(portfolio.realizedPnlLabel,
                 tr("Realized P/L: %1").arg(formatMoney(snapshot.realizedPnl)));
    setLabelText(
        portfolio.unrealizedPnlLabel,
        tr("Unrealized P/L: %1").arg(formatMoney(snapshot.unrealizedPnl)));
    setLabelText(portfolio.lastPriceLabel,
                 snapshot.hasLastPrice
                     ? tr("Last: %1").arg(formatPrice(snapshot.lastPrice))
                     : tr("Last: --"));
    setLabelText(portfolio.barIndexLabel,
                 tr("Bar: %1/%2")
                     .arg(replaySession->currentIndex())
                     .arg(replaySession->totalBars()));
  };

  const auto updateLegacyProgress = [=]() {
    playback.progress->setValue(replaySession->progressPercent());
  };

  const auto setPlaying = [=](const bool isPlaying) {
    const auto label = isPlaying ? tr("Pause") : tr("Play");
    playback.playPauseButton->setText(label);
    playback.playPauseButton->setAccessibleName(label);
  };

  const auto updatePlaybackAvailability = [this, playback,
                                           chartView = chart.chartView,
                                           replaySession] {
    auto timelineAvailable = false;
    auto canStepBack = false;
    auto canStepForward = false;
    if (state_->resultMode) {
      if (state_->resultReplay != nullptr) {
        const auto total = state_->rangeEnd;
        const auto current = state_->resultReplay->currentIndex();
        timelineAvailable = total > state_->rangeFirst;
        canStepBack = current > state_->rangeFirst && timelineAvailable;
        canStepForward = timelineAvailable && current + 1U < total;
      }
    } else {
      const auto total = replaySession->totalBars();
      const auto current = replaySession->currentIndex();
      timelineAvailable = total > 0U;
      canStepBack = current > 0U;
      canStepForward = current < total;
    }

    playback.stepBackButton->setEnabled(canStepBack);
    playback.playPauseButton->setEnabled(timelineAvailable);
    playback.stepForwardButton->setEnabled(canStepForward);
    playback.speedCombo->setEnabled(timelineAvailable);
    playback.seekSlider->setEnabled(state_->resultMode && timelineAvailable);
    const auto hasReachedBars = chartView->candleCount() > 0U;
    playback.zoomOutButton->setEnabled(hasReachedBars);
    playback.zoomInButton->setEnabled(hasReachedBars);
    playback.zoomResetButton->setEnabled(hasReachedBars);
    chartView->setEmptyStateMessage(
        timelineAvailable
            ? tr("Data is loaded. Press Play or Step forward to show the "
                 "first candle.")
            : tr("Open a saved Result to replay its bars."));
  };

  const auto resetVisibleReplay = [=]() {
    chart.chartView->setDailyTimeframe(
        setup.schemaCombo->currentText().contains("1d"));
    chart.chartView->setBarWindow(replaySession->visibleBars());
    chart.chartView->clearMarkers();
    playback.seekSlider->setRange(0, 0);
    updateLegacyProgress();
    updateLegacyPortfolio();
  };

  const auto stopPlayback = [=]() {
    replayTimer->stop();
    setPlaying(false);
  };

  const auto renderResult = [this, chart, playback, tradeLog, setup, portfolio,
                             updatePlaybackAvailability]() {
    const auto dailyTimeframe = setup.resultTimeframeCombo->currentIndex() != 0;
    chart.chartView->setDailyTimeframe(dailyTimeframe);
    if (state_->resultReplay == nullptr ||
        state_->rangeFirst == state_->rangeEnd) {
      state_->chartedResultReplay = nullptr;
      state_->chartedDailyTimeframe.reset();
      state_->cachedFrameCount = 0;
      state_->presentedFrameCount = 0;
      chart.chartView->setBarWindow({});
      chart.chartView->clearMarkers();
      playback.progress->setValue(0);
      playback.seekSlider->setRange(0, 0);
      tradeLog.table->setRowCount(0);
      setLabelText(portfolio.cashLabel, tr("Cash: --"));
      setLabelText(portfolio.positionLabel, tr("Position: --"));
      setLabelText(portfolio.marketValueLabel, tr("Market: --"));
      setLabelText(portfolio.equityLabel, tr("Equity: --"));
      setLabelText(portfolio.pnlLabel, tr("PnL: --"));
      setLabelText(portfolio.realizedPnlLabel, tr("Realized P/L: --"));
      setLabelText(portfolio.unrealizedPnlLabel, tr("Unrealized P/L: --"));
      setLabelText(portfolio.lastPriceLabel, tr("Last: --"));
      setLabelText(portfolio.barIndexLabel, tr("Bar: 0/0"));
      setup.partialLabel->setVisible(false);
      if (state_->resultReplay != nullptr &&
          state_->resultReplay->timeline().empty()) {
        setLabelText(setup.resultStatusLabel, tr("Result is valid but empty"));
      }
      updatePlaybackAvailability();
      return;
    }
    const auto &replay = *state_->resultReplay;
    const auto frames = replay.timeline().subspan(state_->rangeFirst);
    const auto presentedFrameCount =
        replay.currentIndex() - state_->rangeFirst + 1;
    const auto chartUpdate =
        state_->synchronizeChart(*chart.chartView, replay, dailyTimeframe);
    playback.progress->setValue(static_cast<int>(
        100.0 * static_cast<double>(presentedFrameCount) /
        static_cast<double>(state_->rangeEnd - state_->rangeFirst)));
    const auto *frame = replay.current();
    if (frame == nullptr) {
      playback.seekSlider->setRange(0, 0);
      setLabelText(setup.resultStatusLabel, tr("Result is valid but empty"));
      tradeLog.table->setRowCount(0);
      return;
    }
    const QSignalBlocker blockSeek{playback.seekSlider};
    playback.seekSlider->setRange(static_cast<int>(state_->rangeFirst),
                                  static_cast<int>(state_->rangeEnd - 1));
    playback.seekSlider->setValue(static_cast<int>(replay.currentIndex()));
    setLabelText(portfolio.cashLabel,
                 tr("Cash: %1").arg(formatMoney(frame->portfolio.cash)));
    setLabelText(portfolio.positionLabel,
                 tr("Position: %1").arg(frame->portfolio.positionShares));
    setLabelText(
        portfolio.marketValueLabel,
        tr("Market: %1").arg(formatMoney(frame->portfolio.marketValue)));
    setLabelText(portfolio.equityLabel,
                 tr("Equity: %1").arg(formatMoney(frame->portfolio.equity)));
    setLabelText(portfolio.pnlLabel,
                 tr("PnL: %1").arg(formatMoney(frame->portfolio.pnl)));
    setLabelText(
        portfolio.realizedPnlLabel,
        tr("Realized P/L: %1").arg(formatMoney(frame->portfolio.realizedPnl)));
    setLabelText(portfolio.unrealizedPnlLabel,
                 tr("Unrealized P/L: %1")
                     .arg(formatMoney(frame->portfolio.unrealizedPnl)));
    setLabelText(portfolio.lastPriceLabel,
                 tr("Last: %1").arg(formatPrice(frame->candle.close)));
    setLabelText(portfolio.barIndexLabel,
                 tr("Bar: %1/%2")
                     .arg(presentedFrameCount)
                     .arg(state_->rangeEnd - state_->rangeFirst));
    setup.partialLabel->setVisible(frame->partialUtcDay);
    state_->updateTradeLog(*tradeLog.table, frames, presentedFrameCount,
                           chartUpdate);
    updatePlaybackAvailability();
  };

  const auto advanceOneBar = [this, stopPlayback, renderResult, replaySession,
                              chart, updateLegacyProgress,
                              updateLegacyPortfolio]() {
    if (state_->resultMode) {
      if (state_->resultReplay == nullptr ||
          state_->resultReplay->currentIndex() + 1 >= state_->rangeEnd ||
          !state_->resultReplay->stepForward()) {
        stopPlayback();
        return;
      }
      renderResult();
      if (state_->resultReplay->currentIndex() + 1 >= state_->rangeEnd) {
        stopPlayback();
      }
      return;
    }
    if (!replaySession->stepForward()) {
      stopPlayback();
      return;
    }
    chart.chartView->appendBar(replaySession->visibleBars().back());
    updateLegacyProgress();
    updateLegacyPortfolio();
    if (replaySession->currentIndex() >= replaySession->totalBars()) {
      stopPlayback();
    }
  };

  const auto cancelPreview = [this, setup, previewSourceAvailable] {
    state_->previewRequests->cancel();
    setup.loadButton->setEnabled(previewSourceAvailable);
    setup.loadButton->setText(tr("Load"));
  };
  const auto clearPreview = [this, cancelPreview, stopPlayback, setup, tradeLog,
                             replaySession, activeSource, resetVisibleReplay,
                             updateReplayModeSource]() {
    stopPlayback();
    cancelPreview();
    state_->openRequests->cancel();
    state_->resultMode = false;
    state_->openingResult = false;
    state_->resultRequestMade = false;
    state_->requestedResultId.clear();
    state_->resultReplay.reset();
    updateReplayModeSource();
    setup.partialLabel->setVisible(false);
    setLabelText(setup.resultStatusLabel,
                 tr("Preview settings changed — select Load"));
    setLabelText(activeSource, tr("Preview — %1 — %2")
                                   .arg(setup.symbolCombo->currentText(),
                                        setup.schemaCombo->currentText()));
    tradeLog.table->setRowCount(0);
    replaySession->setInitialCapital(setup.initialCapital->value());
    replaySession->reset({});
    resetVisibleReplay();
    if (std::exchange(state_->refreshCatalogAfterOpen, false)) {
      state_->reloadCatalog();
    }
  };
  const auto loadPreview = [this, setup, activeSource, clearPreview,
                            resetVisibleReplay, replaySession]() {
    clearPreview();
    setLabelText(setup.resultStatusLabel, tr("Loading CSV preview…"));
    setLabelText(activeSource, tr("Loading CSV preview…"));
    setup.loadButton->setEnabled(false);
    setup.loadButton->setText(tr("Loading…"));
    state_->previewRequests->request(
        setup.symbolCombo->currentText(), setup.schemaCombo->currentText(),
        setup.startDate->date(), setup.endDate->date(),
        [setup, activeSource, replaySession, resetVisibleReplay](
            bindings::ReplayPreviewRequests::PreviewResult result) mutable {
          setup.loadButton->setEnabled(true);
          setup.loadButton->setText(tr("Load"));
          if (!result.ok()) {
            setLabelText(
                setup.resultStatusLabel,
                tr("Cannot load preview — %1")
                    .arg(QString::fromStdString(result.error().message)));
            setLabelText(activeSource, setup.resultStatusLabel->text());
            return;
          }
          auto bars = std::move(result).value();
          if (bars.empty()) {
            setLabelText(setup.resultStatusLabel, tr("No bars in this range"));
            setLabelText(activeSource, setup.resultStatusLabel->text());
          } else {
            setLabelText(setup.resultStatusLabel,
                         tr("Bar-only preview — %1 bars").arg(bars.size()));
            setLabelText(activeSource,
                         tr("Preview — %1 — %2")
                             .arg(setup.symbolCombo->currentText(),
                                  setup.schemaCombo->currentText()));
          }
          replaySession->reset(std::move(bars));
          resetVisibleReplay();
        });
  };

  QObject::connect(playback.stepForwardButton, &QToolButton::clicked, this,
                   advanceOneBar);
  QObject::connect(
      playback.stepBackButton, &QToolButton::clicked, this,
      [this, stopPlayback, renderResult, replaySession, chart,
       updateLegacyProgress, updateLegacyPortfolio]() {
        stopPlayback();
        if (state_->resultMode) {
          if (state_->resultReplay != nullptr &&
              state_->resultReplay->currentIndex() > state_->rangeFirst &&
              state_->resultReplay->stepBack()) {
            renderResult();
          }
          return;
        }
        if (!replaySession->stepBack()) {
          return;
        }
        chart.chartView->setBarWindow(replaySession->visibleBars());
        updateLegacyProgress();
        updateLegacyPortfolio();
      });
  QObject::connect(
      playback.playPauseButton, &QToolButton::clicked, this,
      [this, replayTimer, stopPlayback, renderResult, setPlaying, advanceOneBar,
       playback, replaySession, resetVisibleReplay]() {
        if (replayTimer->isActive()) {
          stopPlayback();
          return;
        }
        if (state_->resultMode) {
          if (state_->resultReplay == nullptr ||
              state_->rangeEnd == state_->rangeFirst) {
            return;
          }
          if (state_->resultReplay->currentIndex() + 1 >= state_->rangeEnd) {
            (void)state_->resultReplay->seek(state_->rangeFirst);
            renderResult();
          }
          setPlaying(true);
          advanceOneBar();
          if (state_->resultReplay->currentIndex() + 1 < state_->rangeEnd) {
            replayTimer->start(
                timerIntervalForSpeed(playback.speedCombo->currentText()));
          }
          return;
        }
        if (replaySession->totalBars() == 0U) {
          return;
        }
        if (replaySession->currentIndex() >= replaySession->totalBars()) {
          replaySession->rewind();
          resetVisibleReplay();
        }
        setPlaying(true);
        advanceOneBar();
        if (replaySession->currentIndex() < replaySession->totalBars()) {
          replayTimer->start(
              timerIntervalForSpeed(playback.speedCombo->currentText()));
        }
      });
  QObject::connect(
      replayTimer, &QTimer::timeout, this,
      [this, playback, advanceOneBar, renderResult, stopPlayback]() {
        if (!state_->resultMode ||
            playback.speedCombo->currentText() != "max") {
          advanceOneBar();
          return;
        }
        if (state_->resultReplay == nullptr) {
          stopPlayback();
          return;
        }
        std::size_t advanced = 0;
        while (advanced < maximumPlaybackBatchSize &&
               state_->resultReplay->currentIndex() + 1 < state_->rangeEnd &&
               state_->resultReplay->stepForward()) {
          ++advanced;
        }
        if (advanced == 0U) {
          stopPlayback();
          return;
        }
        renderResult();
        if (state_->resultReplay->currentIndex() + 1 >= state_->rangeEnd) {
          stopPlayback();
        }
      });
  const auto addShortcut = [this](const QKeySequence &sequence,
                                  QToolButton *button) {
    auto *shortcut = std::make_unique<QShortcut>(sequence, this).release();
    shortcut->setContext(Qt::WidgetShortcut);
    QObject::connect(shortcut, &QShortcut::activated, button,
                     &QToolButton::click);
  };
  addShortcut(QKeySequence{Qt::Key_Left}, playback.stepBackButton);
  addShortcut(QKeySequence{Qt::Key_Space}, playback.playPauseButton);
  addShortcut(QKeySequence{Qt::Key_Right}, playback.stepForwardButton);
  QObject::connect(playback.speedCombo, &QComboBox::currentTextChanged, this,
                   [replayTimer](const QString &speed) {
                     replayTimer->setInterval(timerIntervalForSpeed(speed));
                   });
  QObject::connect(setup.symbolCombo,
                   qOverload<int>(&QComboBox::currentIndexChanged), this,
                   [setup](const int) { updatePreviewTimeframes(setup); });
  QObject::connect(
      setup.symbolCombo, qOverload<int>(&QComboBox::currentIndexChanged), this,
      [updateReplayModeSource](const int) { updateReplayModeSource(); });
  QObject::connect(
      setup.schemaCombo, &QComboBox::currentTextChanged, this,
      [updateReplayModeSource](const QString &) { updateReplayModeSource(); });
  const auto previewInputsChanged = [this, cancelPreview, clearPreview] {
    cancelPreview();
    if (!state_->resultMode) {
      clearPreview();
    }
  };
  QObject::connect(setup.loadButton, &QPushButton::clicked, this, loadPreview);
  QObject::connect(setup.symbolCombo, &QComboBox::currentTextChanged, this,
                   previewInputsChanged);
  QObject::connect(setup.schemaCombo, &QComboBox::currentTextChanged, this,
                   previewInputsChanged);
  QObject::connect(setup.startDate, &QDateEdit::dateChanged, this,
                   previewInputsChanged);
  QObject::connect(setup.endDate, &QDateEdit::dateChanged, this,
                   previewInputsChanged);
  QObject::connect(
      setup.initialCapital, qOverload<double>(&QDoubleSpinBox::valueChanged),
      this, [this, replaySession, updateLegacyPortfolio](const double capital) {
        replaySession->setInitialCapital(capital);
        if (!state_->resultMode) {
          updateLegacyPortfolio();
        }
      });
  QObject::connect(playback.zoomOutButton, &QToolButton::clicked,
                   chart.chartView, &QtChartsCandlestickView::zoomOut);
  QObject::connect(playback.zoomInButton, &QToolButton::clicked,
                   chart.chartView, &QtChartsCandlestickView::zoomIn);
  QObject::connect(playback.zoomResetButton, &QToolButton::clicked,
                   chart.chartView, &QtChartsCandlestickView::resetZoom);
  QObject::connect(playback.followLatestButton, &QToolButton::clicked,
                   chart.chartView, &QtChartsCandlestickView::followLatest);
  QObject::connect(playback.fitReachedBarsButton, &QToolButton::clicked,
                   chart.chartView, [chartView = chart.chartView] {
                     [[maybe_unused]] const auto fitted =
                         chartView->fitReachedBars();
                   });
  QObject::connect(chart.chartView,
                   &QtChartsCandlestickView::viewportModeChanged, this,
                   [playback, chartView = chart.chartView,
                    updatePlaybackAvailability](const bool followingLatest) {
                     updatePlaybackAvailability();
                     playback.followLatestButton->setEnabled(
                         chartView->candleCount() > 0 &&
                         (!followingLatest || chartView->visibleSlots().end <
                                                  chartView->candleCount()));
                     playback.fitReachedBarsButton->setEnabled(
                         chartView->canFitReachedBars());
                   });
  updatePlaybackAvailability();
  playback.followLatestButton->setEnabled(false);
  playback.fitReachedBarsButton->setEnabled(false);

  state_->requestOpen = [this, cancelPreview, setup, stopPlayback, renderResult,
                         activeSource, updateReplayModeSource](
                            const QString &requestedId,
                            const std::optional<core::Timestamp> cursorAnchor,
                            const bool reloadCatalogAfterOpen) {
    const auto resultId = requestedId.trimmed();
    stopPlayback();
    cancelPreview();
    state_->openRequests->cancel();
    // Loading, failed and cleared results must never resume the CSV preview.
    state_->resultMode = true;
    state_->openingResult = false;
    state_->resultReplay.reset();
    setup.rangeStart->setEnabled(false);
    setup.rangeEnd->setEnabled(false);
    state_->requestedResultId = resultId;
    renderResult();
    updateReplayModeSource();
    if (resultId.isEmpty()) {
      setLabelText(setup.resultStatusLabel, tr("Select a saved result"));
      setLabelText(activeSource, tr("Select a saved result"));
      return;
    }
    const auto catalogIndex =
        setup.resultCombo->findData(resultId, Qt::UserRole);
    const auto refreshCatalogAfterOpen = reloadCatalogAfterOpen;
    if (reloadCatalogAfterOpen) {
      state_->catalogRequests->cancel();
    }
    if (catalogIndex >= 0 &&
        !setup.resultCombo->itemData(catalogIndex, Qt::UserRole + 1).toBool()) {
      setLabelText(
          setup.resultStatusLabel,
          tr("Result unavailable — %1")
              .arg(setup.resultCombo->itemData(catalogIndex, Qt::ToolTipRole)
                       .toString()));
      setLabelText(activeSource, setup.resultStatusLabel->text());
      return;
    }
    state_->resultRequestMade = true;
    if (catalogIndex >= 0) {
      setup.resultCombo->setCurrentIndex(catalogIndex);
    } else {
      setup.resultCombo->setCurrentText(resultId);
    }
    setLabelText(setup.resultStatusLabel,
                 tr("Loading result %1…").arg(resultId));
    setLabelText(activeSource, tr("Loading result %1…").arg(resultId));
    setup.partialLabel->setVisible(false);
    state_->openingResult = true;
    const auto timeframe = setup.resultTimeframeCombo->currentIndex() == 0
                               ? bindings::ResultReplayTimeframe::hourly
                               : bindings::ResultReplayTimeframe::dailyUtc;
    state_->openRequests->requestOpen(
        resultId.toStdString(), timeframe,
        [this, setup, resultId, renderResult, cursorAnchor, activeSource,
         refreshCatalogAfterOpen](
            const bindings::ResultReplayRequests::OpenResult &opened) {
          state_->openingResult = false;
          const auto refreshCatalog =
              refreshCatalogAfterOpen || state_->refreshCatalogAfterOpen;
          state_->refreshCatalogAfterOpen = false;
          if (!opened.ok()) {
            setLabelText(
                setup.resultStatusLabel,
                tr("Cannot open result — %1")
                    .arg(QString::fromStdString(opened.error().message)));
            setLabelText(activeSource, setup.resultStatusLabel->text());
            if (refreshCatalog) {
              state_->reloadCatalog();
            }
            return;
          }
          state_->resultReplay = opened.value();
          const auto range = state_->resultReplay->range();
          const auto firstDate =
              QDateTime::fromMSecsSinceEpoch(
                  core::time::toUnixMillis(range.start), QTimeZone::UTC)
                  .date();
          const auto lastDate =
              QDateTime::fromMSecsSinceEpoch(
                  core::time::toUnixMillis(range.end) - 1, QTimeZone::UTC)
                  .date();
          const QSignalBlocker blockStart{setup.rangeStart};
          const QSignalBlocker blockEnd{setup.rangeEnd};
          setup.rangeStart->setDateRange(firstDate, lastDate);
          setup.rangeEnd->setDateRange(firstDate, lastDate);
          setup.rangeStart->setDate(firstDate);
          setup.rangeEnd->setDate(lastDate);
          setup.rangeStart->setEnabled(true);
          setup.rangeEnd->setEnabled(true);
          state_->rangeFirst = 0;
          state_->rangeEnd = state_->resultReplay->timeline().size();
          state_->resultMode = true;
          if (cursorAnchor.has_value()) {
            restoreReplayCursor(*state_->resultReplay, *cursorAnchor);
          }
          setLabelText(
              setup.resultStatusLabel,
              state_->resultReplay->terminalReason().empty()
                  ? tr("Result %1").arg(resultId)
                  : tr("Result %1 — %2")
                        .arg(resultId,
                             QString::fromStdString(
                                 state_->resultReplay->terminalReason())));
          setLabelText(
              activeSource,
              tr("%1 — %2").arg(setup.resultStatusLabel->text(),
                                setup.resultTimeframeCombo->currentText()));
          renderResult();
          if (refreshCatalog) {
            state_->reloadCatalog();
          }
        });
  };

  QObject::connect(
      setup.openResultButton, &QPushButton::clicked, this, [this, setup]() {
        const auto text = setup.resultCombo->currentText();
        const auto index = setup.resultCombo->currentIndex();
        const auto selectedId =
            index >= 0 && text == setup.resultCombo->itemText(index)
                ? setup.resultCombo->itemData(index, Qt::UserRole).toString()
                : text.trimmed();
        state_->requestOpen(selectedId, std::nullopt, false);
      });
  QObject::connect(
      setup.resultCombo, &QComboBox::activated, this,
      [this, setup](const int index) {
        state_->requestOpen(
            setup.resultCombo->itemData(index, Qt::UserRole).toString(),
            std::nullopt, false);
      });
  QObject::connect(
      setup.resultTimeframeCombo, &QComboBox::currentIndexChanged, this,
      [this](const int) {
        if (!state_->requestedResultId.isEmpty()) {
          const auto *frame = state_->resultReplay == nullptr
                                  ? nullptr
                                  : state_->resultReplay->current();
          state_->requestOpen(
              state_->requestedResultId,
              frame == nullptr
                  ? std::nullopt
                  : std::optional<core::Timestamp>{frame->candle.ts},
              false);
        }
      });

  QObject::connect(
      playback.seekSlider, &QSlider::valueChanged, this,
      [this, stopPlayback, renderResult](const int index) {
        if (!state_->resultMode || state_->resultReplay == nullptr ||
            index < 0 || static_cast<std::size_t>(index) < state_->rangeFirst ||
            static_cast<std::size_t>(index) >= state_->rangeEnd ||
            static_cast<std::size_t>(index) ==
                state_->resultReplay->currentIndex()) {
          return;
        }
        stopPlayback();
        if (state_->resultReplay->seek(static_cast<std::size_t>(index))) {
          renderResult();
        }
      });

  const auto applyRange = [this, setup, stopPlayback, renderResult] {
    if (state_->resultReplay == nullptr) {
      return;
    }
    stopPlayback();
    const auto start = setup.rangeStart->date().startOfDay(QTimeZone::UTC);
    const auto end =
        setup.rangeEnd->date().addDays(1).startOfDay(QTimeZone::UTC);
    setup.rangeStart->setMaximumDate(setup.rangeEnd->date());
    setup.rangeEnd->setMinimumDate(setup.rangeStart->date());
    const auto frames = state_->resultReplay->timeline();
    const auto boundary = [frames](const QDateTime &date) -> std::size_t {
      if (frames.empty()) {
        return 0;
      }
      const auto timestamp =
          core::time::fromUnixMillis(date.toMSecsSinceEpoch());
      const auto frame = std::ranges::lower_bound(
          frames, timestamp, {}, [](const bindings::ResultReplayFrame &value) {
            return value.candle.ts;
          });
      return static_cast<std::size_t>(frame - frames.begin());
    };
    state_->rangeFirst = boundary(start);
    state_->rangeEnd = boundary(end);
    state_->chartedResultReplay = nullptr;
    if (state_->rangeFirst < state_->rangeEnd) {
      (void)state_->resultReplay->seek(state_->rangeFirst);
      setLabelText(setup.resultStatusLabel,
                   tr("Result %1").arg(state_->requestedResultId));
    } else {
      setLabelText(setup.resultStatusLabel, tr("No bars in this replay range"));
    }
    renderResult();
  };
  QObject::connect(setup.rangeStart, &QDateEdit::dateChanged, this, applyRange);
  QObject::connect(setup.rangeEnd, &QDateEdit::dateChanged, this, applyRange);
  renderResult();
  setLabelText(activeSource, tr("Select a saved result"));

  state_->reloadCatalog = [this, setup, recoveryNotices,
                           updateReplayModeSource] {
    state_->catalogRequests->requestCatalog(
        [this, setup, recoveryNotices, updateReplayModeSource](
            const bindings::ResultReplayRequests::CatalogResult &catalog) {
          if (!catalog.ok()) {
            state_->resultCatalogError =
                tr("Cannot load saved results — %1")
                    .arg(QString::fromStdString(catalog.error().message));
            if (!state_->resultRequestMade) {
              setLabelText(setup.resultStatusLabel,
                           *state_->resultCatalogError);
              updateReplayModeSource();
            }
            return;
          }
          state_->resultCatalogError.reset();
          recoveryNotices->present(catalog.value().notices);
          const auto activeResultId =
              state_->requestedResultId.isEmpty()
                  ? setup.resultCombo->currentData(Qt::UserRole).toString()
                  : state_->requestedResultId;
          appendResultCatalogEntries(setup.resultCombo,
                                     catalog.value().entries);
          if (!state_->resultRequestMade) {
            if (state_->resultMode) {
              setLabelText(setup.resultStatusLabel,
                           catalog.value().entries.empty()
                               ? tr("No saved Backtest results")
                               : tr("Select a saved Backtest result"));
            }
            updateReplayModeSource();
          } else {
            const auto index =
                setup.resultCombo->findData(activeResultId, Qt::UserRole);
            if (index >= 0) {
              setup.resultCombo->setCurrentIndex(index);
            }
          }
        });
  };
  state_->reloadCatalog();
}

ReplayTab::~ReplayTab() = default;

void ReplayTab::focusInEvent(QFocusEvent *event) {
  QWidget::focusInEvent(event);
  focusIndicator_->setGeometry(rect());
  focusIndicator_->show();
  focusIndicator_->raise();
}

void ReplayTab::focusOutEvent(QFocusEvent *event) {
  focusIndicator_->hide();
  QWidget::focusOutEvent(event);
}

void ReplayTab::resizeEvent(QResizeEvent *event) {
  QWidget::resizeEvent(event);
  focusIndicator_->setGeometry(rect());
  focusIndicator_->raise();
}

void ReplayTab::showEvent(QShowEvent *event) {
  QWidget::showEvent(event);
  focusIndicator_->setGeometry(rect());
  if (hasFocus()) {
    focusIndicator_->show();
    focusIndicator_->raise();
  }
  if (state_->openingResult) {
    state_->refreshCatalogAfterOpen = true;
  } else {
    state_->reloadCatalog();
  }
}

void ReplayTab::openResult(const QString &resultId) {
  if (state_->requestOpen) {
    state_->requestOpen(resultId, std::nullopt, true);
  }
}

void ReplayTab::closeResultIfId(const QString &resultId) {
  if (state_->requestedResultId != resultId) {
    return;
  }
  state_->catalogRequests->cancel();
  openResult({});
  if (auto *selector = findChild<QComboBox *>("replayResultCombo");
      selector != nullptr) {
    const auto index = selector->findData(resultId, Qt::UserRole);
    if (index >= 0) {
      selector->removeItem(index);
    }
    selector->setCurrentIndex(-1);
  }
}

} // namespace bte::frontend

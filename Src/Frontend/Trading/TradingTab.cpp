#include "Bte/Frontend/TradingTab.h"

#include "Bte/Bindings/TradingIndicators.h"
#include "Bte/Bindings/TradingStart.h"
#include "Bte/Core/Bar.h"
#include "Bte/Core/Cancellation.h"
#include "Bte/Core/Result.h"
#include "Bte/Core/Time.h"
#include "Bte/Frontend/ExecutionSlot.h"
#include "Bte/Frontend/IChartView.h"
#include "Bte/Frontend/QtChartsCandlestickView.h"
#include "DesktopTabStyle.h"
#include "SymbolPicker.h"

#include <QAbstractItemView>
#include <QComboBox>
#include <QDateEdit>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFuture> // IWYU pragma: keep
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QList>
#include <QMenu>
#include <QMessageBox>
#include <QPoint>
#include <QPushButton>
#include <QRandomGenerator>
#include <QSettings>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QTimer>
#include <QToolButton>
#include <QVariant>
#include <QtConcurrent/QtConcurrentRun>
#include <QtCore/Qt>
#include <QtCore/qabstractitemmodel.h>
#include <QtCore/qcontainerfwd.h>
#include <QtCore/qmetatype.h>
#include <QtGlobal>
#include <QtGui/qaction.h>
#include <qflags.h> // IWYU pragma: keep

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <compare>
#include <cstddef>
#include <cstdlib> // IWYU pragma: keep
#include <filesystem>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <tuple> // IWYU pragma: keep
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace bte::frontend {
namespace {

void appendHistoryRow(QTableWidget &table, const QStringList &values) {
  const auto row = table.rowCount();
  table.insertRow(row);
  for (auto column = 0; column < values.size(); ++column) {
    auto *item =
        std::make_unique<QTableWidgetItem>(values.at(column)).release();
    item->setFlags(item->flags() & ~Qt::ItemIsEditable);
    table.setItem(row, column, item);
  }
  table.scrollToBottom();
}

QTableWidget *makeHistoryTable(QWidget *parent, const QString &objectName,
                               const QStringList &headers) {
  auto *table = std::make_unique<QTableWidget>(parent).release();
  table->setObjectName(objectName);
  table->setColumnCount(static_cast<int>(headers.size()));
  table->setHorizontalHeaderLabels(headers);
  table->verticalHeader()->hide();
  table->setEditTriggers(QAbstractItemView::NoEditTriggers);
  table->setSelectionBehavior(QAbstractItemView::SelectRows);
  table->setAlternatingRowColors(true);
  table->setSortingEnabled(false);
  table->horizontalHeader()->setStretchLastSection(true);
  table->setMinimumHeight(116);
  return table;
}

QString indicatorTitle(const bte::bindings::TradingIndicatorId indicatorId) {
  using bte::bindings::TradingIndicatorId;
  switch (indicatorId) {
  case TradingIndicatorId::sma20:
    return QObject::tr("SMA 20");
  case TradingIndicatorId::sma50:
    return QObject::tr("SMA 50");
  case TradingIndicatorId::ema20:
    return QObject::tr("EMA 20");
  case TradingIndicatorId::bollinger20:
    return QObject::tr("Bollinger Bands 20, 2");
  case TradingIndicatorId::macd:
    return QObject::tr("MACD 12, 26, 9");
  case TradingIndicatorId::rsi14:
    return QObject::tr("RSI 14");
  case TradingIndicatorId::stochastic14:
    return QObject::tr("Stochastic 14, 3");
  }
  return QObject::tr("Indicator");
}

std::string
indicatorSeriesId(const bte::bindings::TradingIndicatorId indicatorId,
                  const bte::bindings::TradingIndicatorOutput output) {
  return std::to_string(static_cast<unsigned>(indicatorId)) + ":" +
         std::to_string(static_cast<unsigned>(output));
}

QString
indicatorPreferenceKey(const bte::bindings::TradingIndicatorId indicatorId) {
  return QString{"Trading/Indicators/%1"}.arg(
      static_cast<unsigned>(indicatorId));
}

QString
indicatorOutputName(const bte::bindings::TradingIndicatorId indicatorId,
                    const bte::bindings::TradingIndicatorOutput output) {
  using bte::bindings::TradingIndicatorId;
  using bte::bindings::TradingIndicatorOutput;
  if (indicatorId == TradingIndicatorId::bollinger20) {
    switch (output) {
    case TradingIndicatorOutput::upper:
      return QObject::tr("Upper");
    case TradingIndicatorOutput::middle:
      return QObject::tr("Middle");
    case TradingIndicatorOutput::lower:
      return QObject::tr("Lower");
    default:
      break;
    }
  }
  if (indicatorId == TradingIndicatorId::macd) {
    switch (output) {
    case TradingIndicatorOutput::value:
      return QObject::tr("MACD");
    case TradingIndicatorOutput::signal:
      return QObject::tr("Signal");
    case TradingIndicatorOutput::histogram:
      return QObject::tr("Histogram");
    default:
      break;
    }
  }
  if (indicatorId == TradingIndicatorId::stochastic14) {
    return output == TradingIndicatorOutput::percentK ? QObject::tr("%K")
                                                      : QObject::tr("%D");
  }
  return indicatorTitle(indicatorId);
}

std::string
indicatorPaneId(const bte::bindings::TradingIndicatorId indicatorId) {
  using bte::bindings::TradingIndicatorId;
  switch (indicatorId) {
  case TradingIndicatorId::macd:
    return "MACD";
  case TradingIndicatorId::rsi14:
    return "RSI";
  case TradingIndicatorId::stochastic14:
    return "Stochastic";
  default:
    return "price";
  }
}

std::vector<bte::bindings::TradingIndicatorOutput>
indicatorOutputs(const bte::bindings::TradingIndicatorId indicatorId) {
  using bte::bindings::TradingIndicatorId;
  using bte::bindings::TradingIndicatorOutput;
  switch (indicatorId) {
  case TradingIndicatorId::bollinger20:
    return {TradingIndicatorOutput::upper, TradingIndicatorOutput::middle,
            TradingIndicatorOutput::lower};
  case TradingIndicatorId::macd:
    return {TradingIndicatorOutput::value, TradingIndicatorOutput::signal,
            TradingIndicatorOutput::histogram};
  case TradingIndicatorId::stochastic14:
    return {TradingIndicatorOutput::percentK, TradingIndicatorOutput::percentD};
  default:
    return {TradingIndicatorOutput::value};
  }
}

} // namespace

struct TradingTab::State final {
  State(std::filesystem::path results, std::filesystem::path store,
        std::string snapshot)
      : resultStore{std::move(results)}, dataStore{std::move(store)},
        snapshotId{std::move(snapshot)} {}
  std::filesystem::path resultStore;
  std::filesystem::path dataStore;
  std::shared_ptr<ExecutionSlot> executionSlot;
  std::string snapshotId;
  QComboBox *symbol = nullptr;
  QDateEdit *date = nullptr;
  QComboBox *speed = nullptr;
  QPushButton *play = nullptr;
  QPushButton *step = nullptr;
  QPushButton *endSession = nullptr;
  QPushButton *saveSession = nullptr;
  QPushButton *discardSession = nullptr;
  QPushButton *sessions = nullptr;
  QPushButton *newSession = nullptr;
  QPushButton *revealDate = nullptr;
  QPushButton *startDate = nullptr;
  QPushButton *randomDay = nullptr;
  QToolButton *indicatorsButton = nullptr;
  QMenu *indicatorsMenu = nullptr;
  QLabel *status = nullptr;
  QLabel *dataWarning = nullptr;
  QDoubleSpinBox *capital = nullptr;
  QDoubleSpinBox *cashPercent = nullptr;
  QDoubleSpinBox *stopLoss = nullptr;
  QDoubleSpinBox *takeProfit = nullptr;
  QSpinBox *quantity = nullptr;
  QComboBox *sizeMode = nullptr;
  QPushButton *buy = nullptr;
  QPushButton *sellShort = nullptr;
  QPushButton *close = nullptr;
  QPushButton *cancelOrder = nullptr;
  QPushButton *setProtection = nullptr;
  QPushButton *removeProtection = nullptr;
  QLabel *accountSummary = nullptr;
  QTabWidget *historyTabs = nullptr;
  QTableWidget *ordersTable = nullptr;
  QTableWidget *fillsTable = nullptr;
  QTableWidget *closedTradesTable = nullptr;
  QTableWidget *equityCurveTable = nullptr;
  QtChartsCandlestickView *chart = nullptr;
  QTimer *timer = nullptr;
  QFutureWatcher<bte::core::Result<bte::bindings::TradingData>> *watcher =
      nullptr;
  std::unique_ptr<bte::bindings::TradingData> data;
  std::unique_ptr<bte::bindings::TradingSession> execution;
  std::unique_ptr<bte::bindings::TradingIndicators> indicators;
  std::unordered_map<bte::bindings::TradingIndicatorId, QAction *>
      indicatorActions;
  std::size_t windowStart = 0;
  std::size_t reached = 0;
  std::size_t startBarIndex = 0;
  std::optional<int> pendingOrderRow;
  std::optional<std::size_t> entryBarIndex;
  bool blind = false;
  bool playing = false;
  bool orderPending = false;
  bool updatingProtectionControls = false;
  bool readOnlyReview = false;
  bool reviewWasBlind = false;
  bool reviewIsDraft = false;
  bool currentDraftResolved = false;
  QString reviewResultId;
};

TradingTab::TradingTab(std::filesystem::path dataStore, std::string snapshotId,
                       QWidget *parent)
    : TradingTab({}, std::move(dataStore), std::move(snapshotId), parent) {}

TradingTab::TradingTab(std::filesystem::path resultStore,
                       std::filesystem::path dataStore, std::string snapshotId,
                       QWidget *parent)
    : QWidget{parent}, state_{std::make_unique<State>(std::move(resultStore),
                                                      std::move(dataStore),
                                                      std::move(snapshotId))} {
  setObjectName("tradingTab");
  setAccessibleName(tr("Simulated Trading"));
  setStyleSheet(desktopTabStyleSheet());
  auto *layout = std::make_unique<QVBoxLayout>(this).release();
  layout->setContentsMargins(16, 12, 16, 12);
  layout->setSpacing(10);
  auto *title =
      std::make_unique<QLabel>(tr("Simulated Trading"), this).release();
  title->setObjectName("tradingPageTitle");
  layout->addWidget(title);
  state_->dataWarning = std::make_unique<QLabel>(this).release();
  state_->dataWarning->setObjectName("tradingDataWarningLabel");
  state_->dataWarning->setWordWrap(true);
  state_->dataWarning->setVisible(false);
  layout->addWidget(state_->dataWarning);

  auto *setup = std::make_unique<QHBoxLayout>().release();
  state_->symbol = std::make_unique<QComboBox>(this).release();
  state_->symbol->setObjectName("tradingSymbolCombo");
  state_->symbol->setAccessibleName(tr("Symbol"));
  state_->date = std::make_unique<QDateEdit>(this).release();
  state_->date->setObjectName("tradingStartDateEdit");
  state_->date->setAccessibleName(tr("Replay start date"));
  state_->date->setCalendarPopup(true);
  state_->date->setDisplayFormat("yyyy-MM-dd");
  state_->date->setDate(QDate{2024, 1, 1});
  state_->capital = std::make_unique<QDoubleSpinBox>(this).release();
  state_->capital->setObjectName("tradingCapitalSpinBox");
  state_->capital->setAccessibleName(tr("Initial capital in US dollars"));
  state_->capital->setPrefix("$ ");
  state_->capital->setDecimals(2);
  state_->capital->setRange(0.01, 1'000'000'000.00);
  state_->capital->setValue(10'000.00);
  state_->startDate =
      std::make_unique<QPushButton>(tr("Select Date"), this).release();
  state_->startDate->setObjectName("tradingSelectDateButton");
  state_->sessions =
      std::make_unique<QPushButton>(tr("Sessions"), this).release();
  state_->sessions->setObjectName("tradingSessionsButton");
  state_->newSession =
      std::make_unique<QPushButton>(tr("New Session"), this).release();
  state_->newSession->setObjectName("tradingNewSessionButton");
  state_->revealDate =
      std::make_unique<QPushButton>(tr("Reveal Date"), this).release();
  state_->revealDate->setObjectName("tradingRevealDateButton");
  state_->revealDate->hide();
  state_->randomDay =
      std::make_unique<QPushButton>(tr("Random Day (Blind)"), this).release();
  state_->randomDay->setObjectName("tradingRandomDayButton");
  setup->addWidget(state_->symbol, 1);
  setup->addWidget(state_->capital);
  setup->addWidget(state_->date);
  setup->addWidget(state_->startDate);
  setup->addWidget(state_->randomDay);
  setup->addWidget(state_->sessions);
  setup->addWidget(state_->newSession);
  setup->addWidget(state_->revealDate);
  state_->indicatorsButton = std::make_unique<QToolButton>(this).release();
  state_->indicatorsButton->setObjectName("tradingIndicatorsButton");
  state_->indicatorsButton->setText(tr("Indicators"));
  state_->indicatorsButton->setPopupMode(QToolButton::InstantPopup);
  state_->indicatorsMenu =
      std::make_unique<QMenu>(state_->indicatorsButton).release();
  state_->indicatorsButton->setMenu(state_->indicatorsMenu);
  setup->addWidget(state_->indicatorsButton);
  layout->addLayout(setup);

  auto *controls = std::make_unique<QHBoxLayout>().release();
  state_->play = std::make_unique<QPushButton>(tr("Play"), this).release();
  state_->play->setObjectName("tradingPlayButton");
  state_->step = std::make_unique<QPushButton>(tr("Step"), this).release();
  state_->step->setObjectName("tradingStepButton");
  state_->speed = std::make_unique<QComboBox>(this).release();
  state_->speed->setObjectName("tradingSpeedCombo");
  state_->speed->addItems({"1×", "2×", "5×"});
  state_->status =
      std::make_unique<QLabel>(tr("Choose a symbol and start date."), this)
          .release();
  state_->status->setObjectName("tradingStatusLabel");
  state_->status->setWordWrap(true);
  controls->addWidget(state_->play);
  controls->addWidget(state_->step);
  state_->endSession =
      std::make_unique<QPushButton>(tr("End Session"), this).release();
  state_->endSession->setObjectName("tradingEndSessionButton");
  controls->addWidget(state_->endSession);
  state_->saveSession =
      std::make_unique<QPushButton>(tr("Save Session"), this).release();
  state_->saveSession->setObjectName("tradingSaveSessionButton");
  state_->discardSession =
      std::make_unique<QPushButton>(tr("Discard Session"), this).release();
  state_->discardSession->setObjectName("tradingDiscardSessionButton");
  controls->addWidget(state_->saveSession);
  controls->addWidget(state_->discardSession);
  controls->addWidget(state_->speed);
  controls->addWidget(state_->status, 1);
  layout->addLayout(controls);

  auto *workspace = std::make_unique<QHBoxLayout>().release();
  state_->chart = std::make_unique<QtChartsCandlestickView>(this).release();
  state_->chart->setObjectName("tradingChart");
  state_->chart->setAccessibleName(tr("Simulated Trading chart"));
  workspace->addWidget(state_->chart, 4);
  auto *ticket = std::make_unique<QVBoxLayout>().release();
  auto *ticketTitle =
      std::make_unique<QLabel>(tr("Order Ticket"), this).release();
  ticketTitle->setObjectName("tradingOrderTicketTitle");
  ticket->addWidget(ticketTitle);
  state_->quantity = std::make_unique<QSpinBox>(this).release();
  state_->quantity->setObjectName("tradingQuantitySpinBox");
  state_->quantity->setAccessibleName(tr("Order quantity in whole shares"));
  state_->quantity->setRange(1, 1'000'000'000);
  state_->quantity->setValue(1);
  state_->sizeMode = std::make_unique<QComboBox>(this).release();
  state_->sizeMode->setObjectName("tradingSizeModeCombo");
  state_->sizeMode->setAccessibleName(tr("Order size mode"));
  state_->sizeMode->addItems({tr("Shares"), tr("% of cash")});
  ticket->addWidget(state_->sizeMode);
  ticket->addWidget(state_->quantity);
  state_->cashPercent = std::make_unique<QDoubleSpinBox>(this).release();
  state_->cashPercent->setObjectName("tradingCashPercentSpinBox");
  state_->cashPercent->setAccessibleName(tr("Percent of available cash"));
  state_->cashPercent->setSuffix(" %");
  state_->cashPercent->setDecimals(2);
  state_->cashPercent->setRange(0.01, 100.00);
  state_->cashPercent->setValue(100.00);
  state_->cashPercent->setVisible(false);
  ticket->addWidget(state_->cashPercent);
  state_->buy = std::make_unique<QPushButton>(tr("Buy"), this).release();
  state_->buy->setObjectName("tradingBuyButton");
  ticket->addWidget(state_->buy);
  state_->sellShort =
      std::make_unique<QPushButton>(tr("Sell Short"), this).release();
  state_->sellShort->setObjectName("tradingSellShortButton");
  ticket->addWidget(state_->sellShort);
  state_->close =
      std::make_unique<QPushButton>(tr("Close Position"), this).release();
  state_->close->setObjectName("tradingCloseButton");
  ticket->addWidget(state_->close);
  state_->cancelOrder =
      std::make_unique<QPushButton>(tr("Cancel Working Order"), this).release();
  state_->cancelOrder->setObjectName("tradingCancelOrderButton");
  ticket->addWidget(state_->cancelOrder);
  state_->stopLoss = std::make_unique<QDoubleSpinBox>(this).release();
  state_->stopLoss->setObjectName("tradingStopLossSpinBox");
  state_->stopLoss->setAccessibleName(tr("Stop Loss price"));
  state_->stopLoss->setPrefix(tr("Stop $ "));
  state_->stopLoss->setRange(0.0, 1'000'000'000.00);
  state_->stopLoss->setDecimals(2);
  ticket->addWidget(state_->stopLoss);
  state_->takeProfit = std::make_unique<QDoubleSpinBox>(this).release();
  state_->takeProfit->setObjectName("tradingTakeProfitSpinBox");
  state_->takeProfit->setAccessibleName(tr("Take Profit price"));
  state_->takeProfit->setPrefix(tr("Target $ "));
  state_->takeProfit->setRange(0.0, 1'000'000'000.00);
  state_->takeProfit->setDecimals(2);
  ticket->addWidget(state_->takeProfit);
  state_->setProtection =
      std::make_unique<QPushButton>(tr("Set Protection"), this).release();
  state_->setProtection->setObjectName("tradingSetProtectionButton");
  ticket->addWidget(state_->setProtection);
  state_->removeProtection =
      std::make_unique<QPushButton>(tr("Remove Protection"), this).release();
  state_->removeProtection->setObjectName("tradingRemoveProtectionButton");
  ticket->addWidget(state_->removeProtection);
  state_->accountSummary =
      std::make_unique<QLabel>(tr("Start a session to see account values."),
                               this)
          .release();
  state_->accountSummary->setObjectName("tradingAccountSummary");
  state_->accountSummary->setWordWrap(true);
  ticket->addWidget(state_->accountSummary);
  ticket->addStretch(1);
  workspace->addLayout(ticket, 1);
  auto *workspacePage = std::make_unique<QWidget>(this).release();
  workspacePage->setLayout(workspace);
  state_->historyTabs = std::make_unique<QTabWidget>(this).release();
  state_->historyTabs->setObjectName("tradingHistoryTabs");
  state_->ordersTable =
      makeHistoryTable(this, "tradingOrdersTable",
                       {tr("Time"), tr("Side"), tr("Quantity"), tr("Type"),
                        tr("Status"), tr("Estimate / Reason")});
  state_->fillsTable = makeHistoryTable(this, "tradingFillsTable",
                                        {tr("Time"), tr("Side"), tr("Quantity"),
                                         tr("Fill Price"), tr("Notional")});
  state_->closedTradesTable = makeHistoryTable(
      this, "tradingClosedTradesTable",
      {tr("Entry / Exit"), tr("Quantity"), tr("Net P&L"), tr("Result")});
  state_->equityCurveTable = makeHistoryTable(
      this, "tradingEquityCurveTable",
      {tr("Time"), tr("Cash"), tr("Equity"), tr("Position"), tr("P&L")});
  state_->historyTabs->addTab(state_->ordersTable, tr("Orders"));
  state_->historyTabs->addTab(state_->fillsTable, tr("Fills"));
  state_->historyTabs->addTab(state_->closedTradesTable, tr("Closed Trades"));
  state_->historyTabs->addTab(state_->equityCurveTable, tr("Equity Curve"));
  auto *verticalSplit =
      std::make_unique<QSplitter>(Qt::Vertical, this).release();
  verticalSplit->setObjectName("tradingWorkspaceSplitter");
  verticalSplit->addWidget(workspacePage);
  verticalSplit->addWidget(state_->historyTabs);
  verticalSplit->setStretchFactor(0, 4);
  verticalSplit->setStretchFactor(1, 1);
  verticalSplit->setSizes({560, 180});
  layout->addWidget(verticalSplit, 1);
  state_->timer = std::make_unique<QTimer>(this).release();
  state_->timer->setTimerType(Qt::PreciseTimer);
  state_->watcher =
      std::make_unique<
          QFutureWatcher<bte::core::Result<bte::bindings::TradingData>>>(this)
          .release();

  connectWorkspaceControls();
  configureIndicatorMenu();
  state_->play->setEnabled(false);
  state_->step->setEnabled(false);
  state_->endSession->setEnabled(false);
  state_->saveSession->setEnabled(false);
  state_->discardSession->setEnabled(false);
  state_->capital->setEnabled(true);
  state_->quantity->setEnabled(false);
  state_->sizeMode->setEnabled(false);
  state_->cashPercent->setEnabled(false);
  state_->buy->setEnabled(false);
  state_->sellShort->setEnabled(false);
  state_->close->setEnabled(false);
  state_->cancelOrder->setEnabled(false);
  state_->stopLoss->setEnabled(false);
  state_->takeProfit->setEnabled(false);
  state_->setProtection->setEnabled(false);
  state_->removeProtection->setEnabled(false);
  state_->startDate->setEnabled(!state_->snapshotId.empty());
  state_->randomDay->setEnabled(!state_->snapshotId.empty());
  state_->sessions->setEnabled(!state_->resultStore.empty());
  state_->indicatorsButton->setEnabled(!state_->snapshotId.empty());
}

namespace {
constexpr int playbackInterval(const int index) {
  constexpr std::array intervals{1000, 500, 200};
  return intervals.at(static_cast<std::size_t>(index));
}
} // namespace

void TradingTab::connectWorkspaceControls() {
  connect(state_->startDate, &QPushButton::clicked, this,
          &TradingTab::loadSelectedDate);
  connect(state_->randomDay, &QPushButton::clicked, this,
          &TradingTab::loadRandomDay);
  connect(state_->sessions, &QPushButton::clicked, this,
          &TradingTab::showSessions);
  connect(state_->newSession, &QPushButton::clicked, this,
          &TradingTab::beginNewSession);
  connect(state_->revealDate, &QPushButton::clicked, this,
          &TradingTab::revealSessionDate);
  connect(state_->step, &QPushButton::clicked, this,
          &TradingTab::advanceOneBar);
  connect(state_->endSession, &QPushButton::clicked, this,
          &TradingTab::endSession);
  connect(state_->saveSession, &QPushButton::clicked, this,
          &TradingTab::saveSession);
  connect(state_->discardSession, &QPushButton::clicked, this,
          &TradingTab::discardSession);
  connect(state_->buy, &QPushButton::clicked, this,
          [this] { submitEntry(false); });
  connect(state_->sellShort, &QPushButton::clicked, this,
          [this] { submitEntry(true); });
  connect(state_->close, &QPushButton::clicked, this, &TradingTab::submitClose);
  connect(state_->setProtection, &QPushButton::clicked, this,
          &TradingTab::submitProtection);
  connect(state_->removeProtection, &QPushButton::clicked, this,
          &TradingTab::removeProtection);
  connect(state_->cancelOrder, &QPushButton::clicked, this,
          &TradingTab::cancelWorkingOrder);
  connect(state_->sizeMode, qOverload<int>(&QComboBox::currentIndexChanged),
          this, [this](const int index) {
            const bool usePercent = index == 1;
            state_->quantity->setVisible(!usePercent);
            state_->cashPercent->setVisible(usePercent);
            if (state_->execution) {
              updateAccountSummary();
            }
          });
  const auto pauseForProtectionEdit = [this] {
    if (state_->updatingProtectionControls) {
      return;
    }
    state_->timer->stop();
    state_->playing = false;
    state_->play->setText(tr("Play"));
  };
  connect(state_->stopLoss, qOverload<double>(&QDoubleSpinBox::valueChanged),
          this, pauseForProtectionEdit);
  connect(state_->takeProfit, qOverload<double>(&QDoubleSpinBox::valueChanged),
          this, pauseForProtectionEdit);
  connect(state_->play, &QPushButton::clicked, this, [this] {
    state_->playing = !state_->playing;
    state_->play->setText(state_->playing ? tr("Pause") : tr("Play"));
    if (state_->playing) {
      const auto interval = playbackInterval(state_->speed->currentIndex());
      state_->timer->start(interval);
    } else {
      state_->timer->stop();
    }
  });
  connect(state_->timer, &QTimer::timeout, this, &TradingTab::advanceOneBar);
  connect(state_->watcher, &QFutureWatcherBase::finished, this,
          &TradingTab::onLoaded);
  connect(state_->speed, qOverload<int>(&QComboBox::currentIndexChanged), this,
          [this](const int index) {
            if (state_->playing) {
              state_->timer->start(playbackInterval(index));
            }
          });
  connect(state_->chart, &QtChartsCandlestickView::protectionDragStarted, this,
          &TradingTab::pausePlayback);
  connect(state_->chart, &QtChartsCandlestickView::protectionPriceDropped, this,
          &TradingTab::applyProtectionDrop);
}

void TradingTab::cancelWorkingOrder() {
  pausePlayback();
  if (!state_->execution || !state_->orderPending) {
    return;
  }
  const auto canceled = state_->execution->cancelWorkingOrder();
  if (!canceled.ok()) {
    state_->status->setText(
        tr("Order cancellation failed: %1")
            .arg(QString::fromStdString(canceled.error().message)));
    updateAccountSummary();
    return;
  }
  state_->orderPending = false;
  if (const auto row = state_->pendingOrderRow; row.has_value()) {
    state_->ordersTable->item(*row, 4)->setText(tr("Canceled"));
    state_->ordersTable->item(*row, 5)->setText(
        tr("User canceled before evaluation"));
    state_->pendingOrderRow.reset();
  }
  updateAccountSummary();
  state_->status->setText(tr("Working order canceled."));
}

void TradingTab::applyProtectionDrop(bool isStopLoss, double price) {
  if (!state_->execution || state_->orderPending) {
    updateAccountSummary();
    return;
  }
  const auto current = state_->execution->snapshot();
  auto stop = current.stopLossNanodollars;
  auto target = current.takeProfitNanodollars;
  const auto snappedPrice =
      std::llround(price * 100.0) * std::int64_t{10'000'000};
  if (isStopLoss) {
    stop = snappedPrice;
  } else {
    target = snappedPrice;
  }
  const auto accepted = state_->execution->setProtection(stop, target);
  if (!accepted.ok()) {
    state_->status->setText(
        tr("Protection edit rejected: %1")
            .arg(QString::fromStdString(accepted.error().message)));
    updateAccountSummary();
    return;
  }
  updateAccountSummary();
}

void TradingTab::configureIndicatorMenu() {
  constexpr std::array indicatorIds{
      bte::bindings::TradingIndicatorId::sma20,
      bte::bindings::TradingIndicatorId::sma50,
      bte::bindings::TradingIndicatorId::ema20,
      bte::bindings::TradingIndicatorId::bollinger20,
      bte::bindings::TradingIndicatorId::macd,
      bte::bindings::TradingIndicatorId::rsi14,
      bte::bindings::TradingIndicatorId::stochastic14};
  for (const auto indicatorId : indicatorIds) {
    auto *action =
        state_->indicatorsMenu->addAction(indicatorTitle(indicatorId));
    action->setCheckable(true);
    action->setEnabled(false);
    state_->indicatorActions.emplace(indicatorId, action);
    connect(
        action, &QAction::toggled, this,
        [this, indicatorId, action](const bool enabled) {
          if (!state_->indicators || !state_->data) {
            action->setChecked(false);
            return;
          }
          state_->timer->stop();
          state_->playing = false;
          state_->play->setText(tr("Play"));
          QSettings{}.setValue(indicatorPreferenceKey(indicatorId), enabled);
          if (!enabled) {
            disableIndicator(indicatorId);
            return;
          }
          auto enabledPoints = state_->indicators->enable(indicatorId);
          if (!enabledPoints.ok()) {
            action->setChecked(false);
            state_->status->setText(tr("Unable to enable indicator: %1")
                                        .arg(QString::fromStdString(
                                            enabledPoints.error().message)));
            return;
          }
          displayIndicator(indicatorId, enabledPoints.value());
        });
  }
}

void TradingTab::disableIndicator(
    bte::bindings::TradingIndicatorId indicatorId) {
  state_->indicators->disable(indicatorId);
  constexpr std::array outputs{bte::bindings::TradingIndicatorOutput::value,
                               bte::bindings::TradingIndicatorOutput::signal,
                               bte::bindings::TradingIndicatorOutput::histogram,
                               bte::bindings::TradingIndicatorOutput::upper,
                               bte::bindings::TradingIndicatorOutput::middle,
                               bte::bindings::TradingIndicatorOutput::lower,
                               bte::bindings::TradingIndicatorOutput::percentK,
                               bte::bindings::TradingIndicatorOutput::percentD};
  for (const auto output : outputs) {
    state_->chart->removeIndicatorSeries(
        indicatorSeriesId(indicatorId, output));
  }
}

void TradingTab::displayIndicator(
    bte::bindings::TradingIndicatorId indicatorId,
    const std::vector<bte::bindings::TradingIndicatorPoint> &indicatorPoints) {
  std::unordered_map<bte::bindings::TradingIndicatorOutput,
                     std::vector<QPointF>>
      seriesPoints;
  for (const auto output : indicatorOutputs(indicatorId)) {
    seriesPoints.try_emplace(output);
  }
  for (const auto &point : indicatorPoints) {
    const auto bar = std::lower_bound(state_->data->bars.begin(),
                                      state_->data->bars.end(), point.timestamp,
                                      [](const bte::core::Bar &candidate,
                                         const bte::core::Timestamp timestamp) {
                                        return candidate.ts < timestamp;
                                      });
    if (bar == state_->data->bars.end() || bar->ts != point.timestamp) {
      continue;
    }
    const auto absoluteIndex = static_cast<std::size_t>(
        std::distance(state_->data->bars.begin(), bar));
    if (absoluteIndex < state_->windowStart) {
      continue;
    }
    constexpr double hourMilliseconds = 3'600'000.0;
    const auto displayIndex = absoluteIndex - state_->windowStart;
    seriesPoints[point.output].emplace_back(
        static_cast<double>(displayIndex) * hourMilliseconds, point.value);
  }
  for (auto &[output, points] : seriesPoints) {
    std::optional<std::pair<double, double>> fixedRange;
    if (indicatorId == bte::bindings::TradingIndicatorId::rsi14 ||
        indicatorId == bte::bindings::TradingIndicatorId::stochastic14) {
      fixedRange = std::pair{0.0, 100.0};
    }
    state_->chart->setIndicatorSeries(
        indicatorSeriesId(indicatorId, output), indicatorPaneId(indicatorId),
        indicatorOutputName(indicatorId, output), points, fixedRange);
  }
}

TradingTab::~TradingTab() {
  if (state_->executionSlot != nullptr) {
    state_->executionSlot->release(this);
  }
}

void TradingTab::setSymbolModel(QAbstractItemModel *model) {
  state_->symbol->setModel(model);
  internal::configureSymbolPicker(*state_->symbol);
  const auto updateAvailability = [this] {
    if (state_->watcher->isRunning() || state_->execution ||
        state_->readOnlyReview) {
      return;
    }
    const auto wasAvailable = state_->startDate->isEnabled();
    const auto canSelect =
        !state_->snapshotId.empty() && state_->symbol->count() > 0;
    state_->symbol->setEnabled(canSelect);
    state_->startDate->setEnabled(canSelect);
    state_->randomDay->setEnabled(canSelect);
    if (!canSelect && !state_->snapshotId.empty()) {
      state_->status->setText(tr(
          "Waiting for verified snapshot symbols before starting a session."));
    } else if (canSelect && !wasAvailable) {
      state_->status->setText(tr("Choose a symbol and start date."));
    }
  };
  connect(model, &QAbstractItemModel::modelReset, this, updateAvailability);
  connect(model, &QAbstractItemModel::rowsInserted, this,
          [updateAvailability](const QModelIndex &, int, int) {
            updateAvailability();
          });
  connect(model, &QAbstractItemModel::rowsRemoved, this,
          [updateAvailability](const QModelIndex &, int, int) {
            updateAvailability();
          });
  updateAvailability();
}

void TradingTab::setDataSnapshot(const QString &snapshotId) {
  state_->snapshotId = snapshotId.toStdString();
  const auto available =
      !state_->snapshotId.empty() && state_->symbol->count() > 0;
  state_->startDate->setEnabled(available);
  state_->randomDay->setEnabled(available);
}

void TradingTab::setSelectedSymbol(const QString &symbol) {
  if (state_->watcher->isRunning() || state_->execution ||
      state_->readOnlyReview) {
    return;
  }
  const auto index = state_->symbol->findText(symbol);
  if (index >= 0) {
    state_->symbol->setCurrentIndex(index);
  }
}

void TradingTab::setExecutionSlot(std::shared_ptr<ExecutionSlot> slot) {
  state_->executionSlot = std::move(slot);
}

bool TradingTab::prepareForShutdown() {
  if (!state_->execution || state_->execution->resultId().empty() ||
      state_->currentDraftResolved) {
    return true;
  }
  if (state_->execution->persistenceFailed()) {
    QMessageBox dialog{
        QMessageBox::Critical, tr("Simulated Trading recording failed"),
        tr("Trading stopped at the last committed checkpoint. Close and reopen "
           "the app to recover this session as an interrupted draft."),
        QMessageBox::NoButton, this};
    auto *keepEditing =
        dialog.addButton(tr("Keep Editing"), QMessageBox::RejectRole);
    auto *recover =
        dialog.addButton(tr("Close and Recover"), QMessageBox::DestructiveRole);
    dialog.setDefaultButton(qobject_cast<QPushButton *>(keepEditing));
    dialog.setEscapeButton(qobject_cast<QPushButton *>(keepEditing));
    dialog.exec();
    return dialog.clickedButton() == recover;
  }
  QMessageBox dialog{QMessageBox::Warning,
                     tr("Simulated Trading session not saved"),
                     tr("This session is recorded as a draft. End the session "
                        "and save or discard it before closing."),
                     QMessageBox::NoButton, this};
  auto *keepEditing =
      dialog.addButton(tr("Keep Editing"), QMessageBox::RejectRole);
  auto *save = dialog.addButton(tr("End and Save"), QMessageBox::AcceptRole);
  auto *discard =
      dialog.addButton(tr("End and Discard"), QMessageBox::DestructiveRole);
  dialog.setDefaultButton(qobject_cast<QPushButton *>(keepEditing));
  dialog.setEscapeButton(qobject_cast<QPushButton *>(keepEditing));
  dialog.exec();
  if (dialog.clickedButton() == keepEditing) {
    return false;
  }
  if (dialog.clickedButton() != save && dialog.clickedButton() != discard) {
    return false;
  }
  if (!state_->execution->snapshot().isEnded) {
    const auto ended = state_->execution->end();
    if (!ended.ok()) {
      updateAccountSummary();
      QMessageBox::critical(this, tr("Unable to end session"),
                            QString::fromStdString(ended.error().message));
      return false;
    }
  }
  if (dialog.clickedButton() == save) {
    const auto saved = state_->execution->save();
    if (!saved.ok()) {
      QMessageBox::critical(this, tr("Unable to save session"),
                            QString::fromStdString(saved.error().message));
      return false;
    }
  } else {
    const auto discarded = state_->execution->discard();
    if (!discarded.ok()) {
      QMessageBox::critical(this, tr("Unable to discard session"),
                            QString::fromStdString(discarded.error().message));
      return false;
    }
  }
  state_->currentDraftResolved = true;
  return true;
}

void TradingTab::showSessions() {
  if (state_->resultStore.empty()) {
    return;
  }
  auto sessions = bte::bindings::listTradingSessions(state_->resultStore,
                                                     state_->dataStore);
  if (!sessions.ok()) {
    state_->status->setText(
        tr("Unable to load sessions: %1")
            .arg(QString::fromStdString(sessions.error().message)));
    return;
  }
  QDialog dialog{this};
  dialog.setWindowTitle(tr("Simulated Trading Sessions"));
  dialog.resize(680, 400);
  auto *layout = std::make_unique<QVBoxLayout>(&dialog).release();
  auto *table = std::make_unique<QTableWidget>(&dialog).release();
  table->setObjectName("tradingSessionsTable");
  table->setColumnCount(4);
  table->setHorizontalHeaderLabels(
      {tr("Name"), tr("Status"), tr("Type"), tr("Availability")});
  table->horizontalHeader()->setStretchLastSection(true);
  table->verticalHeader()->hide();
  table->setSelectionBehavior(QAbstractItemView::SelectRows);
  table->setSelectionMode(QAbstractItemView::SingleSelection);
  table->setEditTriggers(QAbstractItemView::NoEditTriggers);
  for (const auto &session : sessions.value()) {
    const auto row = table->rowCount();
    table->insertRow(row);
    auto name = std::make_unique<QTableWidgetItem>(
        session.summary.displayName.empty()
            ? QString::fromStdString(session.summary.resultId)
            : QString::fromStdString(session.summary.displayName));
    name->setData(Qt::UserRole,
                  QString::fromStdString(session.summary.resultId));
    table->setItem(row, 0, name.release());
    const auto statusText = [status = session.summary.status] {
      using bte::results::RunStatus;
      switch (status) {
      case RunStatus::running:
        return TradingTab::tr("Running");
      case RunStatus::completed:
        return TradingTab::tr("Completed");
      case RunStatus::failed:
        return TradingTab::tr("Failed");
      case RunStatus::canceled:
        return TradingTab::tr("Canceled");
      case RunStatus::interrupted:
        return TradingTab::tr("Interrupted");
      case RunStatus::incomplete:
        return TradingTab::tr("Incomplete");
      }
      return TradingTab::tr("Unknown");
    }();
    table->setItem(row, 1,
                   std::make_unique<QTableWidgetItem>(statusText).release());
    table->setItem(row, 2,
                   std::make_unique<QTableWidgetItem>(
                       session.isDraft ? tr("Draft") : tr("Saved"))
                       .release());
    table->setItem(row, 3,
                   std::make_unique<QTableWidgetItem>(session.summary.available
                                                          ? tr("Available")
                                                          : tr("Unavailable"))
                       .release());
  }
  layout->addWidget(table);
  auto *buttons =
      std::make_unique<QDialogButtonBox>(QDialogButtonBox::Close, &dialog)
          .release();
  layout->addWidget(buttons);
  connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
  connect(table, &QTableWidget::cellDoubleClicked, &dialog,
          [this, &dialog, table](const int row, const int) {
            const auto resultId =
                table->item(row, 0)->data(Qt::UserRole).toString();
            openSavedSession(resultId);
            if (table->item(row, 3)->text() == tr("Available") &&
                state_->readOnlyReview) {
              dialog.accept();
            }
          });
  dialog.exec();
}

void TradingTab::openSavedSession(const QString &resultId) {
  if (state_->resultStore.empty() || resultId.isEmpty()) {
    return;
  }
  if (state_->watcher->isRunning()) {
    state_->status->setText(tr("Wait for the session to finish loading."));
    return;
  }
  if (state_->execution && !state_->execution->snapshot().isEnded) {
    state_->status->setText(
        tr("End the current session before opening a saved session."));
    return;
  }
  const auto review = bte::bindings::openTradingSession(
      state_->resultStore, state_->dataStore, resultId.toStdString());
  if (!review.ok()) {
    state_->status->setText(
        tr("Unable to open session: %1")
            .arg(QString::fromStdString(review.error().message)));
    return;
  }
  displaySessionReview(resultId, review.value());
}

void TradingTab::displaySessionReview(
    const QString &resultId,
    const bte::bindings::TradingSessionReview &review) {
  const auto &opened = review.opened;
  const auto &tradingDescriptor = opened.result.trading;
  if (!tradingDescriptor.has_value()) {
    state_->status->setText(tr("Session has no Simulated Trading metadata."));
    return;
  }
  const auto &sessionMetadata = *tradingDescriptor;
  const auto &sourceBars = opened.selection.bars;
  if (sourceBars.empty()) {
    state_->status->setText(tr("Session contains no historical bars."));
    return;
  }
  std::size_t lastReached = sessionMetadata.resolvedStartBarIndex;
  for (const auto &record : opened.result.tradingRecords) {
    if (const auto *portfolio =
            std::get_if<bte::results::TradingPortfolioRecord>(
                &record.payload)) {
      lastReached = std::max(
          lastReached, static_cast<std::size_t>(portfolio->sourceBarIndex));
    }
  }
  lastReached = std::min(lastReached, sourceBars.size() - 1U);
  const auto startIndex =
      std::min(static_cast<std::size_t>(sessionMetadata.resolvedStartBarIndex),
               lastReached);
  const auto windowStart = startIndex;
  std::vector<bte::core::Bar> reachedBars;
  reachedBars.reserve(lastReached + 1U);
  for (std::size_t index = 0; index <= lastReached; ++index) {
    const auto &bar = sourceBars[index];
    reachedBars.push_back(
        {.ts = bar.timestamp,
         .open = static_cast<double>(bar.openNanodollars) / 1'000'000'000.0,
         .high = static_cast<double>(bar.highNanodollars) / 1'000'000'000.0,
         .low = static_cast<double>(bar.lowNanodollars) / 1'000'000'000.0,
         .close = static_cast<double>(bar.closeNanodollars) / 1'000'000'000.0,
         .volume = static_cast<double>(bar.volumeMicroshares) / 1'000'000.0});
  }
  state_->readOnlyReview = true;
  state_->reviewIsDraft = review.isDraft;
  state_->data =
      std::make_unique<bte::bindings::TradingData>(bte::bindings::TradingData{
          .bars = std::move(reachedBars),
          .identity = opened.result.descriptor.dataSelection,
          .researchWarning = {}});
  state_->execution.reset();
  state_->indicators.reset();
  state_->reviewResultId = resultId;
  state_->reviewWasBlind = sessionMetadata.startMode ==
                           bte::results::TradingStartMode::randomDayBlind;
  const auto revealValue = QSettings{}.value("Trading/RevealDate/" + resultId);
  const auto revealed =
      revealValue.metaType().id() == QMetaType::Bool && revealValue.toBool();
  state_->blind = state_->reviewWasBlind && !revealed;
  state_->revealDate->setText(revealed ? tr("Date Revealed")
                                       : tr("Reveal Date"));
  state_->revealDate->setEnabled(!revealed);
  state_->startBarIndex = startIndex;
  state_->windowStart = windowStart;
  state_->reached = lastReached - windowStart + 1U;
  const std::vector<bte::core::Bar> window{
      state_->data->bars.begin() + static_cast<std::ptrdiff_t>(windowStart),
      state_->data->bars.end()};
  state_->chart->clearMarkers();
  state_->chart->setBarWindow(window);
  state_->chart->setReachedBarCount(state_->reached);
  state_->chart->setBlindDateMask(state_->blind, startIndex - windowStart);
  state_->chart->followLatest();
  state_->symbol->setCurrentText(
      QString::fromStdString(opened.result.descriptor.universe.front()));
  state_->symbol->setEnabled(false);
  state_->date->hide();
  state_->startDate->hide();
  state_->randomDay->hide();
  state_->indicatorsButton->setEnabled(false);
  state_->play->setEnabled(false);
  state_->step->setEnabled(false);
  state_->endSession->hide();
  state_->saveSession->setVisible(state_->reviewIsDraft);
  state_->saveSession->setEnabled(state_->reviewIsDraft);
  state_->discardSession->setVisible(state_->reviewIsDraft);
  state_->discardSession->setEnabled(state_->reviewIsDraft);
  state_->sessions->setEnabled(!state_->reviewIsDraft);
  state_->newSession->setEnabled(true);
  state_->revealDate->setVisible(state_->reviewWasBlind);
  state_->buy->setEnabled(false);
  state_->sellShort->setEnabled(false);
  state_->close->setEnabled(false);
  state_->cancelOrder->setEnabled(false);
  state_->sizeMode->setEnabled(false);
  state_->quantity->setEnabled(false);
  state_->cashPercent->setEnabled(false);
  state_->stopLoss->setEnabled(false);
  state_->takeProfit->setEnabled(false);
  state_->setProtection->setEnabled(false);
  state_->removeProtection->setEnabled(false);
  displayReviewHistory(review);
  if (state_->blind) {
    state_->status->setText(
        tr("Blind session review · Read only · Dates are hidden"));
  } else if (state_->reviewWasBlind) {
    state_->status->setText(
        tr("Blind session review · Read only · Date revealed"));
  } else {
    state_->status->setText(tr("Session review · Read only"));
  }
}

namespace {
QString reviewOrderType(bte::results::TradingOrderType type) {
  using OrderType = bte::results::TradingOrderType;
  switch (type) {
  case OrderType::market:
    return TradingTab::tr("Market");
  case OrderType::stop:
    return TradingTab::tr("Stop");
  case OrderType::limit:
    return TradingTab::tr("Limit");
  }
  return {};
}

QString reviewOrderStatus(bte::results::TradingOrderStatus status) {
  using OrderStatus = bte::results::TradingOrderStatus;
  switch (status) {
  case OrderStatus::working:
    return TradingTab::tr("Working");
  case OrderStatus::filled:
    return TradingTab::tr("Filled");
  case OrderStatus::canceled:
    return TradingTab::tr("Canceled");
  case OrderStatus::rejected:
    return TradingTab::tr("Rejected");
  }
  return {};
}
} // namespace

void TradingTab::displayReviewHistory(
    const bte::bindings::TradingSessionReview &review) {
  const auto &opened = review.opened;
  state_->ordersTable->setRowCount(0);
  state_->fillsTable->setRowCount(0);
  state_->closedTradesTable->setRowCount(0);
  state_->equityCurveTable->setRowCount(0);
  const auto dollars = [](const std::int64_t value) {
    return QString{"$%1"}.arg(static_cast<double>(value) / 1'000'000.0, 0, 'f',
                              2);
  };
  std::optional<QString> entryTime;
  std::int64_t realizedBefore = 0;
  std::unordered_map<std::string, bte::results::TradingOrderRole> orderRoles;
  for (std::size_t recordIndex = 0;
       recordIndex < opened.result.tradingRecords.size(); ++recordIndex) {
    const auto &record = opened.result.tradingRecords[recordIndex];
    const auto bar = std::lower_bound(
        state_->data->bars.begin(), state_->data->bars.end(), record.timestamp,
        [](const bte::core::Bar &candidate,
           const bte::core::Timestamp timestamp) {
          return candidate.ts < timestamp;
        });
    const auto barIndex = static_cast<std::size_t>(
        std::distance(state_->data->bars.begin(), bar));
    const auto time = historyTimeLabel(barIndex);
    if (const auto *order =
            std::get_if<bte::results::TradingOrderRecord>(&record.payload)) {
      orderRoles[order->orderId] = order->role;
      appendHistoryRow(
          *state_->ordersTable,
          {time,
           order->side == bte::results::OrderSide::buy ? tr("Buy") : tr("Sell"),
           order->quantityShares.has_value()
               ? QString::number(order->quantityShares.value())
               : QString{},
           reviewOrderType(order->type), reviewOrderStatus(order->status),
           order->reason.has_value()
               ? QString::fromStdString(order->reason.value())
               : QString{}});
    } else if (const auto *fill = std::get_if<bte::results::TradingFillRecord>(
                   &record.payload)) {
      const auto candle = static_cast<std::size_t>(fill->sourceBarIndex);
      const std::array marker{
          ChartMarker{.timestamp = record.timestamp,
                      .price = static_cast<double>(fill->priceNanodollars) /
                               1'000'000'000.0,
                      .isBuy = fill->side == bte::results::OrderSide::buy,
                      .candleTimestamp = record.timestamp}};
      state_->chart->appendMarkers(marker);
      appendHistoryRow(
          *state_->fillsTable,
          {historyTimeLabel(candle),
           fill->side == bte::results::OrderSide::buy ? tr("Buy") : tr("Sell"),
           QString::number(fill->quantityShares),
           dollars(fill->priceNanodollars / 1000),
           dollars(fill->notionalMicrodollars)});
      if (orderRoles[fill->orderId] == bte::results::TradingOrderRole::entry) {
        entryTime = historyTimeLabel(candle);
      } else {
        appendReviewedClose(opened.result.tradingRecords, recordIndex,
                            entryTime.value_or(tr("Unknown")), realizedBefore);
        entryTime.reset();
      }
    } else if (const auto *portfolio =
                   std::get_if<bte::results::TradingPortfolioRecord>(
                       &record.payload)) {
      realizedBefore = portfolio->realizedPnlMicrodollars;
      appendHistoryRow(*state_->equityCurveTable,
                       {time, dollars(portfolio->cashMicrodollars),
                        dollars(portfolio->equityMicrodollars),
                        QString::number(portfolio->positionShares),
                        dollars(portfolio->totalPnlMicrodollars)});
      state_->accountSummary->setText(
          tr("Cash %1 · Equity %2 · Position %3 · Realized P&L %4 · Unrealized "
             "P&L %5")
              .arg(dollars(portfolio->cashMicrodollars))
              .arg(dollars(portfolio->equityMicrodollars))
              .arg(portfolio->positionShares)
              .arg(dollars(portfolio->realizedPnlMicrodollars))
              .arg(dollars(portfolio->unrealizedPnlMicrodollars)));
    }
  }
}

void TradingTab::appendReviewedClose(
    const std::vector<bte::results::TradingRecord> &records,
    std::size_t recordIndex, const QString &entryTime,
    const std::int64_t realizedBefore) {
  const auto &fill =
      std::get<bte::results::TradingFillRecord>(records[recordIndex].payload);
  const auto time =
      historyTimeLabel(static_cast<std::size_t>(fill.sourceBarIndex));
  const auto dollars = [](const std::int64_t value) {
    return QString{"$%1"}.arg(static_cast<double>(value) / 1'000'000.0, 0, 'f',
                              2);
  };
  const auto followingPortfolio = std::find_if(
      records.begin() + static_cast<std::ptrdiff_t>(recordIndex + 1U),
      records.end(), [](const auto &candidate) {
        return std::holds_alternative<bte::results::TradingPortfolioRecord>(
            candidate.payload);
      });
  if (followingPortfolio != records.end()) {
    const auto realized = std::get<bte::results::TradingPortfolioRecord>(
                              followingPortfolio->payload)
                              .realizedPnlMicrodollars;
    const auto netPnl = realized - realizedBefore;
    appendHistoryRow(*state_->closedTradesTable,
                     {QString{"%1 → %2"}.arg(entryTime, time),
                      QString::number(fill.quantityShares), dollars(netPnl),
                      netPnl >= 0 ? tr("Profit") : tr("Loss")});
  }
}

void TradingTab::revealSessionDate() {
  if (!state_->readOnlyReview || !state_->reviewWasBlind ||
      state_->reviewResultId.isEmpty()) {
    return;
  }
  const auto answer = QMessageBox::question(
      this, tr("Reveal Blind Session Date?"),
      tr("This will reveal the actual historical dates for this blind practice "
         "session. The choice is saved for this result."),
      QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
  if (answer != QMessageBox::Yes) {
    return;
  }
  QSettings settings;
  settings.setValue("Trading/RevealDate/" + state_->reviewResultId, true);
  settings.sync();
  if (settings.status() != QSettings::NoError) {
    state_->status->setText(tr("Unable to save the reveal preference."));
    return;
  }
  openSavedSession(state_->reviewResultId);
}

void TradingTab::loadSelectedDate() { beginLoad(false); }
void TradingTab::loadRandomDay() { beginLoad(true); }

void TradingTab::beginLoad(const bool randomDay) {
  if (state_->watcher->isRunning()) {
    return;
  }
  if (state_->symbol->currentText().trimmed().isEmpty()) {
    state_->status->setText(
        tr("Select a stock from the verified snapshot first."));
    return;
  }
  state_->timer->stop();
  state_->playing = false;
  state_->play->setText(tr("Play"));
  state_->symbol->setEnabled(false);
  state_->date->setEnabled(false);
  state_->capital->setEnabled(false);
  state_->startDate->setEnabled(false);
  state_->randomDay->setEnabled(false);
  state_->sessions->setEnabled(false);
  state_->newSession->setEnabled(false);
  state_->status->setText(tr("Loading immutable hourly bars…"));
  state_->blind = randomDay;
  const bte::bindings::TradingDataRequest request{
      .dataStore = state_->dataStore,
      .snapshotId = state_->snapshotId,
      .symbol = state_->symbol->currentText().toStdString()};
  state_->watcher->setFuture(QtConcurrent::run(&bte::bindings::loadTradingData,
                                               request,
                                               bte::core::CancellationToken{}));
}

void TradingTab::onLoaded() {
  const auto canSelect =
      !state_->snapshotId.empty() && state_->symbol->count() > 0;
  state_->symbol->setEnabled(canSelect);
  state_->date->setEnabled(true);
  state_->capital->setEnabled(true);
  state_->startDate->setEnabled(canSelect);
  state_->randomDay->setEnabled(canSelect);
  state_->sessions->setEnabled(!state_->resultStore.empty());
  state_->newSession->setEnabled(true);
  auto loaded = state_->watcher->result();
  if (!loaded.ok()) {
    state_->data.reset();
    state_->chart->setBarWindow({});
    state_->chart->setReachedBarCount(0);
    state_->status->setText(
        tr("Unable to load session data: %1")
            .arg(QString::fromStdString(loaded.error().message)));
    state_->play->setEnabled(false);
    state_->step->setEnabled(false);
    return;
  }
  state_->data =
      std::make_unique<bte::bindings::TradingData>(std::move(loaded).value());
  state_->dataWarning->setText(
      QString::fromStdString(state_->data->researchWarning));
  state_->dataWarning->setVisible(!state_->data->researchWarning.empty());
  bte::core::Result<bte::bindings::TradingStart> start = bte::core::makeError(
      bte::core::ErrorCode::internal, "Start selection was not performed");
  if (state_->blind) {
    start = bte::bindings::chooseRandomTradingDay(
        state_->data->bars, QRandomGenerator::global()->generate64());
  } else {
    using namespace std::chrono;
    const auto selectedDate = state_->date->date();
    const auto requested = bte::core::Timestamp{
        sys_days{year{selectedDate.year()} /
                 month{static_cast<unsigned>(selectedDate.month())} /
                 day{static_cast<unsigned>(selectedDate.day())}}};
    start = bte::bindings::resolveTradingDate(state_->data->bars, requested);
  }
  if (!start.ok()) {
    state_->status->setText(
        tr("No eligible start: %1")
            .arg(QString::fromStdString(start.error().message)));
    state_->data.reset();
    state_->play->setEnabled(false);
    state_->step->setEnabled(false);
    return;
  }
  const auto initialCapital = static_cast<std::int64_t>(
      std::llround(state_->capital->value() * 1'000'000.0));
  if (state_->executionSlot != nullptr &&
      !state_->executionSlot->tryAcquire(this)) {
    state_->status->setText(
        tr("Another Backtest or Simulated Trading session is "
           "using the execution slot."));
    state_->data.reset();
    state_->play->setEnabled(false);
    state_->step->setEnabled(false);
    return;
  }
  auto execution =
      state_->resultStore.empty()
          ? bte::bindings::TradingSession::start(
                state_->data->bars, start.value().barIndex, initialCapital)
          : bte::bindings::TradingSession::startRecorded(
                state_->data->bars, start.value().barIndex, initialCapital,
                state_->resultStore, state_->dataStore, state_->data->identity,
                state_->symbol->currentText().toStdString(),
                state_->blind ? bte::results::TradingStartMode::randomDayBlind
                              : bte::results::TradingStartMode::selectedDate);
  if (!execution.ok()) {
    if (state_->executionSlot != nullptr) {
      state_->executionSlot->release(this);
    }
    state_->status->setText(
        tr("Unable to start session: %1")
            .arg(QString::fromStdString(execution.error().message)));
    state_->data.reset();
    state_->play->setEnabled(false);
    state_->step->setEnabled(false);
    return;
  }
  state_->execution = std::move(execution).value();
  auto indicators = bte::bindings::TradingIndicators::start(
      state_->data->bars, start.value().barIndex);
  if (!indicators.ok()) {
    state_->status->setText(
        tr("Unable to initialize indicators: %1")
            .arg(QString::fromStdString(indicators.error().message)));
    state_->execution.reset();
    state_->data.reset();
    if (state_->executionSlot != nullptr) {
      state_->executionSlot->release(this);
    }
    return;
  }
  state_->indicators = std::move(indicators).value();
  state_->capital->setEnabled(false);
  state_->symbol->setEnabled(false);
  state_->date->setEnabled(false);
  state_->startDate->setEnabled(false);
  state_->randomDay->setEnabled(false);
  state_->sessions->setEnabled(false);
  state_->newSession->setEnabled(false);
  state_->windowStart = start.value().barIndex;
  state_->startBarIndex = start.value().barIndex;
  const std::vector<bte::core::Bar> window{
      state_->data->bars.begin() +
          static_cast<std::ptrdiff_t>(state_->windowStart),
      state_->data->bars.begin() +
          static_cast<std::ptrdiff_t>(start.value().barIndex + 1U)};
  state_->chart->setBlindDateMask(state_->blind);
  state_->chart->setBarWindow(window);
  state_->reached = start.value().barIndex - state_->windowStart + 1U;
  state_->chart->setReachedBarCount(state_->reached);
  state_->chart->followLatest();
  for (const auto &entry : state_->indicatorActions) {
    auto *action = entry.second;
    if (action->isChecked()) {
      const QSignalBlocker blocker{action};
      action->setChecked(false);
    }
    action->setEnabled(true);
  }
  for (const auto &[indicatorId, action] : state_->indicatorActions) {
    if (QSettings{}
            .value(indicatorPreferenceKey(indicatorId), false)
            .toBool()) {
      action->setChecked(true);
    }
  }
  state_->play->setEnabled(true);
  state_->step->setEnabled(true);
  state_->endSession->setEnabled(true);
  state_->saveSession->setEnabled(false);
  state_->discardSession->setEnabled(false);
  state_->quantity->setEnabled(true);
  state_->sizeMode->setEnabled(true);
  state_->buy->setEnabled(true);
  updateAccountSummary();
  appendEquityPoint(state_->execution->snapshot());
  updateStatus();
}

void TradingTab::advanceOneBar() {
  if (!state_->data || !state_->execution) {
    return;
  }
  const auto before = state_->execution->snapshot();
  const auto advanced = state_->execution->advance();
  if (!advanced.ok()) {
    state_->timer->stop();
    state_->playing = false;
    state_->play->setText(tr("Play"));
    state_->status->setText(
        tr("Unable to advance session: %1")
            .arg(QString::fromStdString(advanced.error().message)));
    updateAccountSummary();
    return;
  }
  state_->orderPending = false;
  state_->reached = advanced.value().currentBarIndex - state_->windowStart + 1U;
  state_->chart->appendBar(
      state_->data->bars[advanced.value().currentBarIndex]);
  state_->play->setEnabled(advanced.value().hasNextBar);
  state_->step->setEnabled(advanced.value().hasNextBar);
  state_->endSession->setEnabled(advanced.value().hasNextBar);
  if (!advanced.value().hasNextBar) {
    pausePlayback();
    state_->sessions->setEnabled(!state_->resultStore.empty());
    state_->newSession->setEnabled(true);
    if (state_->executionSlot != nullptr) {
      state_->executionSlot->release(this);
    }
  }
  const bool hasFinishedDraft =
      !advanced.value().hasNextBar && !state_->execution->resultId().empty();
  state_->saveSession->setEnabled(hasFinishedDraft);
  state_->discardSession->setEnabled(hasFinishedDraft);
  const auto &after = advanced.value();
  advanceIndicators(after.currentBarIndex);
  appendExecutionHistory(before, after);
  appendEquityPoint(after);
  updateAccountSummary();
  updateStatus();
  if (advanced.value().lastOrderRejectedInsufficientCash) {
    state_->status->setText(
        tr("Order rejected: available cash is insufficient."));
  } else if (advanced.value().protectionAmbiguityWarning) {
    state_->status->setText(
        tr("Stop and target both touched; the stop executed."));
  }
}

void TradingTab::advanceIndicators(std::size_t currentBarIndex) {
  const auto indicatorPoints =
      state_->indicators->advance(state_->data->bars.at(currentBarIndex));
  if (indicatorPoints.ok()) {
    constexpr double hourMilliseconds = 3'600'000.0;
    for (const auto &point : indicatorPoints.value()) {
      const auto bar = std::lower_bound(
          state_->data->bars.begin(), state_->data->bars.end(), point.timestamp,
          [](const bte::core::Bar &candidate,
             const bte::core::Timestamp timestamp) {
            return candidate.ts < timestamp;
          });
      if (bar == state_->data->bars.end() || bar->ts != point.timestamp) {
        continue;
      }
      const auto absoluteIndex = static_cast<std::size_t>(
          std::distance(state_->data->bars.begin(), bar));
      if (absoluteIndex < state_->windowStart) {
        continue;
      }
      const auto displayIndex = absoluteIndex - state_->windowStart;
      state_->chart->appendIndicatorPoint(
          indicatorSeriesId(point.id, point.output),
          QPointF{static_cast<double>(displayIndex) * hourMilliseconds,
                  point.value});
    }
  } else {
    state_->timer->stop();
    state_->playing = false;
    state_->play->setText(tr("Play"));
    state_->status->setText(
        tr("Indicator update failed: %1")
            .arg(QString::fromStdString(indicatorPoints.error().message)));
  }
}

void TradingTab::appendExecutionHistory(
    const bte::bindings::TradingAccount &before,
    const bte::bindings::TradingAccount &after) {
  for (const auto &fill : after.fills) {
    const auto bar = std::lower_bound(state_->data->bars.begin(),
                                      state_->data->bars.end(), fill.timestamp,
                                      [](const bte::core::Bar &candidate,
                                         const bte::core::Timestamp timestamp) {
                                        return candidate.ts < timestamp;
                                      });
    const auto barIndex = static_cast<std::size_t>(
        std::distance(state_->data->bars.begin(), bar));
    const auto time = historyTimeLabel(barIndex);
    const std::array marker{ChartMarker{
        .timestamp = fill.timestamp,
        .price = static_cast<double>(fill.priceNanodollars) / 1'000'000'000.0,
        .isBuy = fill.isBuy,
        .candleTimestamp = fill.timestamp}};
    state_->chart->appendMarkers(marker);
    const auto dollars = [](const std::int64_t value) {
      return QString{"$%1"}.arg(static_cast<double>(value) / 1'000'000.0, 0,
                                'f', 2);
    };
    appendHistoryRow(*state_->fillsTable,
                     {time, fill.isBuy ? tr("Buy") : tr("Sell"),
                      QString::number(fill.quantityShares),
                      dollars(fill.priceNanodollars / 1000),
                      dollars(fill.amountMicrodollars)});
  }
  if (const auto row = state_->pendingOrderRow; row.has_value()) {
    auto *status = state_->ordersTable->item(*row, 4);
    if (after.lastOrderRejectedInsufficientCash) {
      status->setText(tr("Rejected"));
      state_->ordersTable->item(*row, 5)->setText(
          tr("Insufficient cash at execution open"));
    } else if (after.protectionFilled) {
      status->setText(tr("Canceled"));
      state_->ordersTable->item(*row, 5)->setText(
          tr("Protective exit took priority"));
    } else if (!after.fills.empty()) {
      status->setText(tr("Filled"));
      state_->ordersTable->item(*row, 5)->setText(tr("See Fills"));
    }
    state_->pendingOrderRow.reset();
  }
  if (after.positionShares == 0 && before.positionShares != 0) {
    appendHistoryRow(*state_->closedTradesTable,
                     {tr("%1 → %2")
                          .arg(historyTimeLabel(state_->entryBarIndex.value_or(
                              before.currentBarIndex)))
                          .arg(historyTimeLabel(after.currentBarIndex)),
                      QString::number(std::abs(before.positionShares)),
                      QString{"$%1"}.arg(
                          static_cast<double>(after.realizedPnlMicrodollars -
                                              before.realizedPnlMicrodollars) /
                              1'000'000.0,
                          0, 'f', 2),
                      tr("Closed")});
    state_->entryBarIndex.reset();
  } else if (before.positionShares == 0 && after.positionShares != 0) {
    state_->entryBarIndex = after.currentBarIndex;
  }
}

void TradingTab::pausePlayback() {
  state_->timer->stop();
  state_->playing = false;
  state_->play->setText(tr("Play"));
}

void TradingTab::endSession() {
  if (!state_->execution) {
    return;
  }
  state_->timer->stop();
  state_->playing = false;
  state_->play->setText(tr("Play"));
  const auto ended = state_->execution->end();
  if (!ended.ok()) {
    state_->status->setText(
        tr("Unable to end session: %1")
            .arg(QString::fromStdString(ended.error().message)));
    updateAccountSummary();
    return;
  }
  if (state_->executionSlot != nullptr) {
    state_->executionSlot->release(this);
  }
  if (const auto row = state_->pendingOrderRow; row.has_value()) {
    state_->ordersTable->item(*row, 4)->setText(tr("Canceled"));
    state_->ordersTable->item(*row, 5)->setText(
        tr("Session ended before execution"));
    state_->pendingOrderRow.reset();
  }
  state_->orderPending = false;
  state_->play->setEnabled(false);
  state_->step->setEnabled(false);
  state_->endSession->setEnabled(false);
  state_->sessions->setEnabled(!state_->resultStore.empty());
  state_->newSession->setEnabled(true);
  const bool hasFinishedDraft = !state_->execution->resultId().empty();
  state_->saveSession->setEnabled(hasFinishedDraft);
  state_->discardSession->setEnabled(hasFinishedDraft);
  updateAccountSummary();
  updateStatus();
}

void TradingTab::saveSession() {
  if (state_->readOnlyReview && state_->reviewIsDraft &&
      !state_->reviewResultId.isEmpty()) {
    const auto saved = bte::bindings::publishTradingDraft(
        state_->resultStore, state_->dataStore,
        state_->reviewResultId.toStdString());
    if (!saved.ok()) {
      state_->status->setText(
          tr("Unable to save session: %1")
              .arg(QString::fromStdString(saved.error().message)));
      return;
    }
    state_->reviewIsDraft = false;
    state_->currentDraftResolved = true;
    state_->saveSession->setVisible(false);
    state_->discardSession->setVisible(false);
    state_->sessions->setEnabled(true);
    state_->newSession->setEnabled(true);
    state_->status->setText(tr("Session saved to Results."));
    return;
  }
  if (!state_->execution || state_->execution->resultId().empty()) {
    return;
  }
  const auto saved = state_->execution->save();
  if (!saved.ok()) {
    state_->status->setText(
        tr("Unable to save session: %1")
            .arg(QString::fromStdString(saved.error().message)));
    return;
  }
  state_->saveSession->setEnabled(false);
  state_->discardSession->setEnabled(false);
  state_->newSession->setEnabled(true);
  state_->currentDraftResolved = true;
  state_->status->setText(tr("Session saved to Results."));
}

void TradingTab::discardSession() {
  if (state_->readOnlyReview && state_->reviewIsDraft &&
      !state_->reviewResultId.isEmpty()) {
    const auto discarded = bte::bindings::discardTradingDraft(
        state_->resultStore, state_->dataStore,
        state_->reviewResultId.toStdString());
    if (!discarded.ok()) {
      state_->status->setText(
          tr("Unable to discard session: %1")
              .arg(QString::fromStdString(discarded.error().message)));
      return;
    }
    state_->reviewIsDraft = false;
    state_->currentDraftResolved = true;
    state_->discardSession->setVisible(false);
    state_->saveSession->setVisible(false);
    state_->sessions->setEnabled(true);
    state_->newSession->setEnabled(true);
    state_->status->setText(tr("Session discarded."));
    return;
  }
  if (!state_->execution || state_->execution->resultId().empty()) {
    return;
  }
  const auto discarded = state_->execution->discard();
  if (!discarded.ok()) {
    state_->status->setText(
        tr("Unable to discard session: %1")
            .arg(QString::fromStdString(discarded.error().message)));
    return;
  }
  state_->saveSession->setEnabled(false);
  state_->discardSession->setEnabled(false);
  state_->newSession->setEnabled(true);
  state_->currentDraftResolved = true;
  state_->status->setText(tr("Session discarded."));
}

void TradingTab::beginNewSession() {
  if (state_->readOnlyReview && state_->reviewIsDraft) {
    state_->status->setText(tr(
        "Save or discard the reviewed draft before starting another session."));
    return;
  }
  if (state_->execution && !state_->execution->snapshot().isEnded) {
    state_->status->setText(
        tr("End the current session before starting another."));
    return;
  }
  if (state_->execution && !state_->execution->resultId().empty() &&
      (state_->saveSession->isEnabled() ||
       state_->discardSession->isEnabled())) {
    state_->status->setText(
        tr("Save or discard the finished session before starting another."));
    return;
  }
  state_->timer->stop();
  state_->playing = false;
  state_->play->setText(tr("Play"));
  state_->execution.reset();
  if (state_->executionSlot != nullptr) {
    state_->executionSlot->release(this);
  }
  state_->currentDraftResolved = false;
  state_->indicators.reset();
  state_->data.reset();
  state_->blind = false;
  state_->readOnlyReview = false;
  state_->reviewWasBlind = false;
  state_->reviewIsDraft = false;
  state_->reviewResultId.clear();
  state_->orderPending = false;
  state_->pendingOrderRow.reset();
  state_->entryBarIndex.reset();
  state_->ordersTable->setRowCount(0);
  state_->fillsTable->setRowCount(0);
  state_->closedTradesTable->setRowCount(0);
  state_->equityCurveTable->setRowCount(0);
  state_->chart->clearMarkers();
  state_->chart->setBarWindow({});
  state_->chart->setReachedBarCount(0);
  state_->chart->setBlindDateMask(false);
  state_->symbol->setEnabled(true);
  state_->date->show();
  state_->date->setEnabled(true);
  state_->startDate->show();
  state_->startDate->setEnabled(!state_->snapshotId.empty());
  state_->randomDay->show();
  state_->randomDay->setEnabled(!state_->snapshotId.empty());
  state_->indicatorsButton->setEnabled(!state_->snapshotId.empty());
  state_->revealDate->hide();
  state_->revealDate->setText(tr("Reveal Date"));
  state_->revealDate->setEnabled(true);
  state_->newSession->setEnabled(true);
  state_->sessions->setEnabled(!state_->resultStore.empty());
  state_->play->setEnabled(false);
  state_->step->setEnabled(false);
  state_->endSession->show();
  state_->endSession->setEnabled(false);
  state_->saveSession->show();
  state_->saveSession->setEnabled(false);
  state_->discardSession->show();
  state_->discardSession->setEnabled(false);
  state_->capital->setEnabled(true);
  state_->quantity->setEnabled(false);
  state_->sizeMode->setEnabled(false);
  state_->cashPercent->setEnabled(false);
  state_->buy->setEnabled(false);
  state_->sellShort->setEnabled(false);
  state_->close->setEnabled(false);
  state_->cancelOrder->setEnabled(false);
  state_->stopLoss->setEnabled(false);
  state_->takeProfit->setEnabled(false);
  state_->setProtection->setEnabled(false);
  state_->removeProtection->setEnabled(false);
  state_->accountSummary->setText(tr("Start a session to see account values."));
  state_->status->setText(tr("Choose a symbol and start date."));
}

void TradingTab::submitEntry(const bool isShort) {
  pausePlayback();
  if (!state_->execution || state_->orderPending) {
    return;
  }
  const auto accepted = [this, isShort] {
    if (state_->sizeMode->currentIndex() == 0) {
      const auto quantity = state_->quantity->value();
      return isShort ? state_->execution->sellShort(quantity)
                     : state_->execution->buy(quantity);
    }
    const auto percent = static_cast<std::int32_t>(
        std::llround(state_->cashPercent->value() * 100.0));
    return isShort ? state_->execution->sellShortByCashPercent(percent)
                   : state_->execution->buyByCashPercent(percent);
  }();
  if (!accepted.ok()) {
    state_->status->setText(
        (isShort ? tr("Short sale rejected: %1") : tr("Buy rejected: %1"))
            .arg(QString::fromStdString(accepted.error().message)));
    updateAccountSummary();
    return;
  }
  state_->orderPending = true;
  state_->cashPercent->setEnabled(false);
  state_->sizeMode->setEnabled(false);
  const auto queued = state_->execution->snapshot();
  const auto estimatedCost =
      static_cast<double>(queued.reservedCashMicrodollars) / 1'000'000.0;
  state_->buy->setEnabled(false);
  state_->sellShort->setEnabled(false);
  state_->close->setEnabled(false);
  state_->cancelOrder->setEnabled(true);
  appendHistoryRow(
      *state_->ordersTable,
      {historyTimeLabel(state_->windowStart + state_->reached - 1U),
       isShort ? tr("Sell Short") : tr("Buy"),
       QString::number(queued.queuedQuantityShares), tr("Market"),
       tr("Working"),
       tr("Estimated cost %1")
           .arg(QString{"$%1"}.arg(estimatedCost, 0, 'f', 2))});
  state_->pendingOrderRow = state_->ordersTable->rowCount() - 1;
  state_->status->setText(
      (isShort
           ? tr("Market short sale queued: %1 shares, estimated margin $%2. "
                "It will be evaluated at the next actual bar open.")
           : tr("Market buy queued: %1 shares, estimated cost $%2. It will be "
                "evaluated at the next actual bar open."))
          .arg(static_cast<qlonglong>(queued.queuedQuantityShares))
          .arg(estimatedCost, 0, 'f', 2));
}

void TradingTab::submitClose() {
  pausePlayback();
  if (!state_->execution || state_->orderPending) {
    return;
  }
  const auto accepted = state_->execution->closePosition();
  if (!accepted.ok()) {
    state_->status->setText(
        tr("Close rejected: %1")
            .arg(QString::fromStdString(accepted.error().message)));
    updateAccountSummary();
    return;
  }
  state_->orderPending = true;
  state_->buy->setEnabled(false);
  state_->sellShort->setEnabled(false);
  state_->close->setEnabled(false);
  state_->stopLoss->setEnabled(false);
  state_->takeProfit->setEnabled(false);
  state_->setProtection->setEnabled(false);
  state_->removeProtection->setEnabled(false);
  state_->cancelOrder->setEnabled(true);
  const auto queued = state_->execution->snapshot();
  appendHistoryRow(
      *state_->ordersTable,
      {historyTimeLabel(state_->windowStart + state_->reached - 1U),
       queued.positionShares < 0 ? tr("Buy to Cover") : tr("Sell"),
       QString::number(queued.queuedQuantityShares), tr("Market Close"),
       tr("Working"), tr("Full position")});
  state_->pendingOrderRow = state_->ordersTable->rowCount() - 1;
  state_->status->setText(
      tr("Market close queued for the next actual bar open."));
}

void TradingTab::submitProtection() {
  if (!state_->execution || state_->orderPending ||
      (state_->stopLoss->value() <= 0.0 &&
       state_->takeProfit->value() <= 0.0)) {
    return;
  }
  state_->timer->stop();
  state_->playing = false;
  state_->play->setText(tr("Play"));
  const auto stop = state_->stopLoss->value() > 0.0
                        ? std::optional<std::int64_t>{std::llround(
                              state_->stopLoss->value() * 1'000'000'000.0)}
                        : std::nullopt;
  const auto target = state_->takeProfit->value() > 0.0
                          ? std::optional<std::int64_t>{std::llround(
                                state_->takeProfit->value() * 1'000'000'000.0)}
                          : std::nullopt;
  const auto accepted = state_->execution->setProtection(stop, target);
  if (!accepted.ok()) {
    state_->status->setText(
        tr("Protection rejected: %1")
            .arg(QString::fromStdString(accepted.error().message)));
    updateAccountSummary();
    return;
  }
  state_->status->setText(tr("Protection accepted for the next actual bar."));
  updateAccountSummary();
}

void TradingTab::removeProtection() {
  pausePlayback();
  if (!state_->execution || state_->orderPending) {
    return;
  }
  const auto accepted =
      state_->execution->setProtection(std::nullopt, std::nullopt);
  if (!accepted.ok()) {
    state_->status->setText(
        tr("Protection removal rejected: %1")
            .arg(QString::fromStdString(accepted.error().message)));
    updateAccountSummary();
    return;
  }
  state_->stopLoss->setValue(0.0);
  state_->takeProfit->setValue(0.0);
  state_->status->setText(tr("Protection removed."));
  updateAccountSummary();
}

void TradingTab::updateAccountSummary() {
  if (!state_->execution) {
    return;
  }
  const auto account = state_->execution->snapshot();
  const auto recordingAvailable = !state_->execution->persistenceFailed();
  state_->chart->setProtectionPrices(
      account.stopLossNanodollars.has_value()
          ? std::optional<double>{static_cast<double>(
                                      account.stopLossNanodollars.value()) /
                                  1'000'000'000.0}
          : std::nullopt,
      account.takeProfitNanodollars.has_value()
          ? std::optional<double>{static_cast<double>(
                                      account.takeProfitNanodollars.value()) /
                                  1'000'000'000.0}
          : std::nullopt);
  const auto dollars = [](const std::int64_t microdollars) {
    return QString{"$%1"}.arg(static_cast<double>(microdollars) / 1'000'000.0,
                              0, 'f', 2);
  };
  auto summary = tr("Cash: %1\nEquity: %2\nPosition: %3 shares\nRealized P&L: "
                    "%4\nUnrealized P&L: %5")
                     .arg(dollars(account.cashMicrodollars))
                     .arg(dollars(account.equityMicrodollars))
                     .arg(static_cast<qlonglong>(account.positionShares))
                     .arg(dollars(account.realizedPnlMicrodollars))
                     .arg(dollars(account.unrealizedPnlMicrodollars));
  state_->updatingProtectionControls = true;
  if (account.stopLossNanodollars.has_value()) {
    const auto price =
        static_cast<double>(account.stopLossNanodollars.value()) /
        1'000'000'000.0;
    summary += tr("\nStop Loss: $%1").arg(price, 0, 'f', 2);
    state_->stopLoss->setValue(price);
  } else {
    state_->stopLoss->setValue(0.0);
  }
  if (account.hasWorkingOrder) {
    summary += tr("\nWorking order: %1 shares · reserved $%2")
                   .arg(static_cast<qlonglong>(account.queuedQuantityShares))
                   .arg(static_cast<double>(account.reservedCashMicrodollars) /
                            1'000'000.0,
                        0, 'f', 2);
  }
  if (account.takeProfitNanodollars.has_value()) {
    const auto price =
        static_cast<double>(account.takeProfitNanodollars.value()) /
        1'000'000'000.0;
    summary += tr("\nTake Profit: $%1").arg(price, 0, 'f', 2);
    state_->takeProfit->setValue(price);
  } else {
    state_->takeProfit->setValue(0.0);
  }
  state_->updatingProtectionControls = false;
  if (account.protectionAmbiguityWarning) {
    summary += tr("\nBoth protection levels touched; stop priority applied.");
  }
  if (!recordingAvailable) {
    summary += tr("\nRecording failed. Trading is paused; close and reopen "
                  "the app to recover the last committed checkpoint.");
    state_->timer->stop();
    state_->playing = false;
    state_->play->setText(tr("Play"));
    state_->play->setEnabled(false);
    state_->step->setEnabled(false);
    state_->endSession->setEnabled(false);
  }
  state_->accountSummary->setText(summary);
  if (account.isEnded) {
    state_->endSession->setEnabled(false);
  }
  if (!account.isEnded) {
    state_->endSession->setEnabled(account.hasNextBar && recordingAvailable);
  }
  const bool canTrade =
      account.hasNextBar && !state_->orderPending && recordingAvailable;
  state_->buy->setEnabled(canTrade && account.positionShares == 0 &&
                          !account.hasWorkingOrder);
  state_->sellShort->setEnabled(canTrade && account.positionShares == 0 &&
                                !account.hasWorkingOrder);
  state_->close->setEnabled(canTrade && account.positionShares != 0);
  state_->cancelOrder->setEnabled(canTrade && account.hasWorkingOrder);
  const bool canSize =
      canTrade && account.positionShares == 0 && !account.hasWorkingOrder;
  state_->quantity->setEnabled(canSize &&
                               state_->sizeMode->currentIndex() == 0);
  state_->sizeMode->setEnabled(canSize);
  state_->cashPercent->setEnabled(canSize &&
                                  state_->sizeMode->currentIndex() == 1);
  const bool canProtect = canTrade && account.positionShares != 0;
  state_->stopLoss->setEnabled(canProtect);
  state_->takeProfit->setEnabled(canProtect);
  state_->setProtection->setEnabled(canProtect);
  state_->removeProtection->setEnabled(
      canProtect && (account.stopLossNanodollars.has_value() ||
                     account.takeProfitNanodollars.has_value()));
}

void TradingTab::updateStatus() {
  if (!state_->data) {
    return;
  }
  if (state_->execution) {
    const auto account = state_->execution->snapshot();
    if (account.isEnded) {
      if (account.terminalReason == "UserEnded") {
        state_->status->setText(
            state_->blind ? tr("Blind session ended · Date remains hidden")
                          : tr("Session ended by user"));
      } else {
        state_->status->setText(
            state_->blind
                ? tr("Blind session reached its data end · Date remains hidden")
                : tr("Session reached the end of available data"));
      }
      return;
    }
  }
  if (state_->blind) {
    state_->status->setText(tr("Blind practice · %1 bars revealed")
                                .arg(static_cast<qulonglong>(state_->reached)));
    return;
  }
  const auto absoluteIndex = state_->windowStart + state_->reached - 1U;
  state_->status->setText(
      tr("Selected-date replay · %1 bars revealed · %2 UTC")
          .arg(static_cast<qulonglong>(state_->reached))
          .arg(QString::fromStdString(bte::core::time::toIso8601(
              state_->data->bars.at(absoluteIndex).ts))));
}

QString TradingTab::historyTimeLabel(const std::size_t barIndex) const {
  if (!state_->data || barIndex >= state_->data->bars.size()) {
    return tr("Unknown");
  }
  if (!state_->blind) {
    return QString::fromStdString(
        bte::core::time::toIso8601(state_->data->bars[barIndex].ts));
  }
  const auto origin = std::chrono::floor<std::chrono::days>(
      state_->data->bars[state_->startBarIndex].ts);
  const auto current =
      std::chrono::floor<std::chrono::days>(state_->data->bars[barIndex].ts);
  const auto relativeDay = (current - origin).count();
  const auto relativeBar = barIndex >= state_->startBarIndex
                               ? barIndex - state_->startBarIndex + 1U
                               : state_->startBarIndex - barIndex;
  return tr("Day %1 · Bar %2")
      .arg(static_cast<qlonglong>(relativeDay))
      .arg(static_cast<qulonglong>(relativeBar));
}

void TradingTab::appendEquityPoint(
    const bte::bindings::TradingAccount &account) {
  if (state_->data) {
    const auto initialCapital = static_cast<std::int64_t>(
        std::llround(state_->capital->value() * 1'000'000.0));
    const auto formatDollars = [](const std::int64_t value) {
      return QString{"$%1"}.arg(static_cast<double>(value) / 1'000'000.0, 0,
                                'f', 2);
    };
    appendHistoryRow(
        *state_->equityCurveTable,
        {historyTimeLabel(account.currentBarIndex),
         formatDollars(account.cashMicrodollars),
         formatDollars(account.equityMicrodollars),
         QString::number(account.positionShares),
         formatDollars(account.equityMicrodollars - initialCapital)});
  }
}

} // namespace bte::frontend

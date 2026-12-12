#include "Bte/Frontend/ManualTradingTab.h"

#include "Bte/Bindings/ManualTradingStart.h"
#include "Bte/Core/Time.h"
#include "Bte/Frontend/QtChartsCandlestickView.h"

#include <QComboBox>
#include <QDateEdit>
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QRandomGenerator>
#include <QTimer>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace bte::frontend {

struct ManualTradingTab::State final {
  State(std::filesystem::path store, std::string snapshot)
      : dataStore{std::move(store)}, snapshotId{std::move(snapshot)} {}
  std::filesystem::path dataStore;
  std::string snapshotId;
  QComboBox *symbol = nullptr;
  QDateEdit *date = nullptr;
  QComboBox *speed = nullptr;
  QPushButton *play = nullptr;
  QPushButton *step = nullptr;
  QPushButton *startDate = nullptr;
  QPushButton *randomDay = nullptr;
  QLabel *status = nullptr;
  QtChartsCandlestickView *chart = nullptr;
  QTimer *timer = nullptr;
  QFutureWatcher<bte::core::Result<bte::bindings::ManualTradingData>> *watcher =
      nullptr;
  std::optional<bte::bindings::ManualTradingData> data;
  std::size_t windowStart = 0;
  std::size_t reached = 0;
  bool blind = false;
  bool playing = false;
};

ManualTradingTab::ManualTradingTab(std::filesystem::path dataStore,
                                   std::string snapshotId, QWidget *parent)
    : QWidget{parent},
      state_{std::make_unique<State>(std::move(dataStore),
                                     std::move(snapshotId))} {
  setObjectName("manualTradingTab");
  setAccessibleName(tr("Manual Trading"));
  auto *layout = std::make_unique<QVBoxLayout>(this).release();
  layout->setContentsMargins(16, 12, 16, 12);
  layout->setSpacing(10);

  auto *setup = std::make_unique<QHBoxLayout>().release();
  state_->symbol = std::make_unique<QComboBox>(this).release();
  state_->symbol->setObjectName("manualTradingSymbolCombo");
  state_->symbol->setAccessibleName(tr("Symbol"));
  state_->date = std::make_unique<QDateEdit>(this).release();
  state_->date->setObjectName("manualTradingStartDateEdit");
  state_->date->setCalendarPopup(true);
  state_->date->setDisplayFormat("yyyy-MM-dd");
  state_->date->setDate(QDate{2024, 1, 1});
  state_->startDate = std::make_unique<QPushButton>(tr("Select Date"), this).release();
  state_->startDate->setObjectName("manualTradingSelectDateButton");
  state_->randomDay =
      std::make_unique<QPushButton>(tr("Random Day (Blind)"), this).release();
  state_->randomDay->setObjectName("manualTradingRandomDayButton");
  setup->addWidget(state_->symbol, 1);
  setup->addWidget(state_->date);
  setup->addWidget(state_->startDate);
  setup->addWidget(state_->randomDay);
  layout->addLayout(setup);

  auto *controls = std::make_unique<QHBoxLayout>().release();
  state_->play = std::make_unique<QPushButton>(tr("Play"), this).release();
  state_->play->setObjectName("manualTradingPlayButton");
  state_->step = std::make_unique<QPushButton>(tr("Step"), this).release();
  state_->step->setObjectName("manualTradingStepButton");
  state_->speed = std::make_unique<QComboBox>(this).release();
  state_->speed->setObjectName("manualTradingSpeedCombo");
  state_->speed->addItems({"1×", "2×", "5×"});
  state_->status =
      std::make_unique<QLabel>(tr("Choose a symbol and start date."), this).release();
  state_->status->setObjectName("manualTradingStatusLabel");
  state_->status->setAccessibleName(tr("Manual Trading status"));
  state_->status->setWordWrap(true);
  controls->addWidget(state_->play);
  controls->addWidget(state_->step);
  controls->addWidget(state_->speed);
  controls->addWidget(state_->status, 1);
  layout->addLayout(controls);

  state_->chart =
      std::make_unique<QtChartsCandlestickView>(this).release();
  state_->chart->setObjectName("manualTradingChart");
  state_->chart->setAccessibleName(tr("Manual Trading chart"));
  layout->addWidget(state_->chart, 1);
  state_->timer = std::make_unique<QTimer>(this).release();
  state_->timer->setTimerType(Qt::PreciseTimer);
  state_->watcher =
      std::make_unique<QFutureWatcher<
          bte::core::Result<bte::bindings::ManualTradingData>>>(this)
          .release();

  connect(state_->startDate, &QPushButton::clicked, this,
          &ManualTradingTab::loadSelectedDate);
  connect(state_->randomDay, &QPushButton::clicked, this,
          &ManualTradingTab::loadRandomDay);
  connect(state_->step, &QPushButton::clicked, this,
          &ManualTradingTab::advanceOneBar);
  connect(state_->play, &QPushButton::clicked, this, [this] {
    state_->playing = !state_->playing;
    state_->play->setText(state_->playing ? tr("Pause") : tr("Play"));
    if (state_->playing) {
      const auto interval = state_->speed->currentIndex() == 0
                                ? 1000
                                : (state_->speed->currentIndex() == 1 ? 500 : 200);
      state_->timer->start(interval);
    } else {
      state_->timer->stop();
    }
  });
  connect(state_->timer, &QTimer::timeout, this,
          &ManualTradingTab::advanceOneBar);
  connect(state_->watcher, &QFutureWatcherBase::finished, this,
          &ManualTradingTab::onLoaded);
  connect(state_->speed, qOverload<int>(&QComboBox::currentIndexChanged), this,
          [this](const int index) {
            if (state_->playing) {
              state_->timer->start(index == 0 ? 1000 : (index == 1 ? 500 : 200));
            }
          });
  state_->play->setEnabled(false);
  state_->step->setEnabled(false);
  state_->startDate->setEnabled(!state_->snapshotId.empty());
  state_->randomDay->setEnabled(!state_->snapshotId.empty());
}

ManualTradingTab::~ManualTradingTab() = default;

void ManualTradingTab::setSymbols(const QStringList &symbols) {
  state_->symbol->clear();
  state_->symbol->addItems(symbols);
}

void ManualTradingTab::setSelectedSymbol(const QString &symbol) {
  const auto index = state_->symbol->findText(symbol);
  if (index >= 0) {
    state_->symbol->setCurrentIndex(index);
  }
}

void ManualTradingTab::loadSelectedDate() { beginLoad(false); }
void ManualTradingTab::loadRandomDay() { beginLoad(true); }

void ManualTradingTab::beginLoad(const bool randomDay) {
  if (state_->watcher->isRunning() || state_->symbol->currentText().isEmpty()) {
    return;
  }
  state_->timer->stop();
  state_->playing = false;
  state_->play->setText(tr("Play"));
  state_->startDate->setEnabled(false);
  state_->randomDay->setEnabled(false);
  state_->status->setText(tr("Loading immutable hourly bars…"));
  state_->blind = randomDay;
  const auto store = state_->dataStore;
  const auto snapshot = state_->snapshotId;
  const auto symbol = state_->symbol->currentText().toStdString();
  state_->watcher->setFuture(QtConcurrent::run([store, snapshot, symbol] {
    return bte::bindings::loadManualTradingData(store, snapshot, symbol);
  }));
}

void ManualTradingTab::onLoaded() {
  state_->startDate->setEnabled(true);
  state_->randomDay->setEnabled(true);
  auto loaded = state_->watcher->result();
  if (!loaded.ok()) {
    state_->data.reset();
    state_->chart->setBarWindow({});
    state_->chart->setReachedBarCount(0);
    state_->status->setText(tr("Unable to load session data: %1")
                                .arg(QString::fromStdString(loaded.error().message)));
    state_->play->setEnabled(false);
    state_->step->setEnabled(false);
    return;
  }
  state_->data = std::move(loaded).value();
  bte::core::Result<bte::bindings::ManualTradingStart> start =
      bte::core::makeError(bte::core::ErrorCode::internal,
                           "Start selection was not performed");
  if (state_->blind) {
    start = bte::bindings::chooseRandomManualTradingDay(
        state_->data->bars, QRandomGenerator::global()->generate64());
  } else {
    using namespace std::chrono;
    const auto selectedDate = state_->date->date();
    const auto requested = bte::core::Timestamp{
        sys_days{year{selectedDate.year()} /
                 month{static_cast<unsigned>(selectedDate.month())} /
                 day{static_cast<unsigned>(selectedDate.day())}}};
    start = bte::bindings::resolveManualTradingDate(state_->data->bars,
                                                     requested);
  }
  if (!start.ok()) {
    state_->status->setText(tr("No eligible start: %1")
                                .arg(QString::fromStdString(start.error().message)));
    state_->data.reset();
    state_->play->setEnabled(false);
    state_->step->setEnabled(false);
    return;
  }
  state_->windowStart = start.value().barIndex > 200U
                            ? start.value().barIndex - 200U
                            : 0U;
  const std::vector<bte::core::Bar> window{
      state_->data->bars.begin() +
          static_cast<std::ptrdiff_t>(state_->windowStart),
      state_->data->bars.end()};
  state_->chart->setBarWindow(window);
  state_->reached = start.value().barIndex - state_->windowStart + 1U;
  state_->chart->setReachedBarCount(state_->reached);
  state_->chart->setBlindDateMask(
      state_->blind, start.value().barIndex - state_->windowStart);
  state_->chart->followLatest();
  state_->play->setEnabled(true);
  state_->step->setEnabled(true);
  updateStatus();
}

void ManualTradingTab::advanceOneBar() {
  if (!state_->data.has_value() ||
      state_->reached >= state_->data->bars.size() - state_->windowStart) {
    state_->timer->stop();
    state_->playing = false;
    state_->play->setText(tr("Play"));
    return;
  }
  ++state_->reached;
  state_->chart->setReachedBarCount(state_->reached);
  updateStatus();
}

void ManualTradingTab::updateStatus() {
  if (!state_->data.has_value()) {
    return;
  }
  if (state_->blind) {
    state_->status->setText(
        tr("Blind practice · %1 bars revealed")
            .arg(static_cast<qulonglong>(state_->reached)));
    return;
  }
  const auto absoluteIndex = state_->windowStart + state_->reached - 1U;
  state_->status->setText(
      tr("Selected-date replay · %1 bars revealed · %2 UTC")
          .arg(static_cast<qulonglong>(state_->reached))
          .arg(QString::fromStdString(
              bte::core::time::toIso8601(state_->data->bars.at(absoluteIndex).ts))));
}

} // namespace bte::frontend

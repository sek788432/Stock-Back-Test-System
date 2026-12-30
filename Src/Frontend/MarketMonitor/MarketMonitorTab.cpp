#include "Bte/Frontend/MarketMonitorTab.h"

#include "DesktopTabStyle.h"
#include "MarketMonitorProtocol.h"

#include <QAbstractItemView>
#include <QByteArray>
#include <QColor>
#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHash>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QObject>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QTableWidget>
#include <QTimer>
#include <QToolButton>
#include <QVariant>
#include <QtCore/Qt>
#include <QtCore/qchar.h>
#include <QtCore/qcontainerfwd.h>
#include <QtCore/qflags.h>
#include <QtCore/qtenvironmentvariables.h>
#include <QtCore/qtypeinfo.h>
#include <QtGlobal>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <variant>

namespace bte::frontend {
namespace {

enum class MonitorColumn : std::uint8_t {
  symbol = 0,
  wssPrice,
  wssChange,
  session,
  dayVolume,
  wssUpdated,
  barOpen,
  barHigh,
  barLow,
  barClose,
  barVolume,
  barTimestamp,
  barIdentityChange,
  trackStatus,
  count
};

struct SymbolTrackState final {
  bool hasWss = false;
  QString httpStatus;
  QString barChange;
  QString lastErrorDetail;
};

struct AggregateHttpCounts final {
  int failed = 0;
  int healthy = 0;
  int total = 0;
  bool allExhausted = false;
};

QString defaultScriptPath() {
  auto configured = qEnvironmentVariable("BTE_MARKET_MONITOR_SCRIPT");
  if (!configured.isEmpty()) {
    return configured;
  }
  const auto candidate = QDir::current().filePath(
      QStringLiteral("DataFetcher/YahooDualTrackMonitor.py"));
  return QFileInfo::exists(candidate) ? candidate : QString{};
}

QTableWidgetItem *makeReadOnlyItem(const QString &text) {
  auto *item = std::make_unique<QTableWidgetItem>(text).release();
  item->setFlags(item->flags() & ~Qt::ItemIsEditable);
  return item;
}

bool isFailureHttpStatus(const QString &status) {
  return status == QStringLiteral("exhausted") ||
         status == QStringLiteral("failed") ||
         status == QStringLiteral("timeout");
}

bool isWarningState(const QString &stateText) {
  return stateText.startsWith(QStringLiteral("Partial")) ||
         stateText.startsWith(QStringLiteral("Failing")) ||
         stateText.compare(QStringLiteral("degraded"), Qt::CaseInsensitive) ==
             0 ||
         stateText.compare(QStringLiteral("stale"), Qt::CaseInsensitive) == 0;
}

bool isErrorState(const QString &stateText) {
  return stateText.compare(QStringLiteral("exhausted"), Qt::CaseInsensitive) ==
             0 ||
         stateText.compare(QStringLiteral("failed"), Qt::CaseInsensitive) ==
             0 ||
         stateText.compare(QStringLiteral("timeout"), Qt::CaseInsensitive) == 0;
}

QString badgeStyleSheet(const QString &stateText) {
  QString background = QStringLiteral("#111f2f");
  QString border = QStringLiteral("#334e68");
  QString foreground = QStringLiteral("#b8cadb");
  if (stateText == QStringLiteral("Active")) {
    background = QStringLiteral("#0d2a22");
    border = QStringLiteral("#10b981");
    foreground = QStringLiteral("#6ee7b7");
  } else if (stateText == QStringLiteral("Starting")) {
    background = QStringLiteral("#10243a");
    border = QStringLiteral("#38bdf8");
    foreground = QStringLiteral("#bae6fd");
  } else if (isWarningState(stateText)) {
    background = QStringLiteral("#2b2110");
    border = QStringLiteral("#d97706");
    foreground = QStringLiteral("#fcd34d");
  } else if (isErrorState(stateText)) {
    background = QStringLiteral("#2d1519");
    border = QStringLiteral("#ef4444");
    foreground = QStringLiteral("#fca5a5");
  }
  return QStringLiteral(
             "background: %1; border: 1px solid %2; border-radius: 10px; "
             "color: %3; font-size: 12px; font-weight: 600; padding: 3px 10px;")
      .arg(background, border, foreground);
}

QStringList tableHeadersForInterval(const QString &interval) {
  return {
      MarketMonitorTab::tr("Symbol"),
      MarketMonitorTab::tr("WSS Price"),
      MarketMonitorTab::tr("Change"),
      MarketMonitorTab::tr("Session"),
      MarketMonitorTab::tr("Day Vol"),
      MarketMonitorTab::tr("WSS (UTC)"),
      MarketMonitorTab::tr("%1 O").arg(interval),
      MarketMonitorTab::tr("%1 H").arg(interval),
      MarketMonitorTab::tr("%1 L").arg(interval),
      MarketMonitorTab::tr("%1 C").arg(interval),
      MarketMonitorTab::tr("%1 Vol").arg(interval),
      MarketMonitorTab::tr("%1 Bar (UTC)").arg(interval),
      MarketMonitorTab::tr("Bar State"),
      MarketMonitorTab::tr("Status"),
  };
}

template <class... Visitors> struct Overloaded final : Visitors... {
  using Visitors::operator()...;
};
template <class... Visitors> Overloaded(Visitors...) -> Overloaded<Visitors...>;

} // namespace

struct MarketMonitorTab::State final {
  bool platformSupported = true;
  bool running = false;
  bool stopping = false;
  std::uint64_t generation = 0;
  int terminationTimeoutMs = 3000;
  QString activeBarInterval = QStringLiteral("1h");
  QString wssState = QStringLiteral("Idle");
  QString httpState = QStringLiteral("Idle");
  QString globalHttpOverride;
  QString lastGlobalDetail;
  QStringList requestedSymbols;
  QDateTime lastWssAt;
  QDateTime lastHttpAt;
  QHash<QString, int> rowBySymbol;
  QHash<QString, SymbolTrackState> symbolStates;
  MarketMonitorLineBuffer stdoutBuffer;
  QStringList logLines;

  QLineEdit *pythonEdit = nullptr;
  QPushButton *browsePythonButton = nullptr;
  QLineEdit *scriptEdit = nullptr;
  QPushButton *browseScriptButton = nullptr;
  QLineEdit *symbolsEdit = nullptr;
  QComboBox *barIntervalCombo = nullptr;
  QDoubleSpinBox *intervalSpin = nullptr;
  QDoubleSpinBox *timeoutSpin = nullptr;
  QDoubleSpinBox *staleSpin = nullptr;
  QPushButton *startButton = nullptr;
  QPushButton *stopButton = nullptr;
  QToolButton *settingsToggleButton = nullptr;
  QGroupBox *configGroup = nullptr;
  QPushButton *clearLogButton = nullptr;
  QLabel *statusLabel = nullptr;
  QLabel *wssStateLabel = nullptr;
  QLabel *httpStateLabel = nullptr;
  QTableWidget *table = nullptr;
  QPlainTextEdit *logView = nullptr;
  QProcess *process = nullptr;
  QTimer *staleTimer = nullptr;

  [[nodiscard]] bool hasValidConfiguredPaths() const {
    const auto pythonPath = pythonEdit->text().trimmed();
    const QFileInfo pythonInfo{pythonPath};
    const auto scriptPath = scriptEdit->text().trimmed();
    const QFileInfo scriptInfo{scriptPath};
    return !pythonPath.isEmpty() && pythonInfo.exists() &&
           pythonInfo.isFile() && pythonInfo.isExecutable() &&
           !scriptPath.isEmpty() && scriptInfo.exists() && scriptInfo.isFile();
  }

  void setSettingsExpanded(const bool expanded) const {
    configGroup->setVisible(expanded);
    settingsToggleButton->setChecked(expanded);
    settingsToggleButton->setText(
        expanded ? MarketMonitorTab::tr("▾ Developer Settings")
                 : MarketMonitorTab::tr("▸ Developer Settings"));
  }

  void clearLog() {
    logLines.clear();
    logView->clear();
  }

  void appendLog(const QString &line) {
    const auto trimmed = line.trimmed();
    if (trimmed.isEmpty()) {
      return;
    }
    const auto stamp =
        QDateTime::currentDateTimeUtc().toString(QStringLiteral("HH:mm:ss"));
    logLines.push_back(QStringLiteral("[%1Z] %2").arg(stamp, trimmed));
    while (static_cast<std::size_t>(logLines.size()) >
           maxMarketMonitorLogLines) {
      logLines.removeFirst();
    }
    logView->setPlainText(logLines.join(QLatin1Char('\n')));
    if (auto *scrollBar = logView->verticalScrollBar(); scrollBar != nullptr) {
      scrollBar->setValue(scrollBar->maximum());
    }
  }

  void growColumnsToFit() const {
    auto *header = table->horizontalHeader();
    header->setStretchLastSection(false);
    table->resizeColumnsToContents();
    for (auto column = 0; column < static_cast<int>(MonitorColumn::count) - 1;
         ++column) {
      table->setColumnWidth(column, table->columnWidth(column) + 12);
    }
    header->setStretchLastSection(true);
  }

  void updateBarIntervalHeaders(const QString &interval) const {
    table->setHorizontalHeaderLabels(tableHeadersForInterval(interval));
    intervalSpin->setAccessibleName(
        MarketMonitorTab::tr("%1 HTTP poll interval seconds").arg(interval));
    growColumnsToFit();
  }

  [[nodiscard]] AggregateHttpCounts aggregateHttpCounts() const {
    AggregateHttpCounts counts;
    const auto keys =
        requestedSymbols.isEmpty() ? symbolStates.keys() : requestedSymbols;
    counts.total = static_cast<int>(keys.size());
    auto exhausted = 0;
    for (const auto &key : keys) {
      const auto entry = symbolStates.constFind(key);
      if (entry == symbolStates.constEnd()) {
        continue;
      }
      if (isFailureHttpStatus(entry->httpStatus)) {
        ++counts.failed;
        if (entry->httpStatus == QStringLiteral("exhausted")) {
          ++exhausted;
        }
      } else if (entry->httpStatus == QStringLiteral("received") ||
                 !entry->barChange.isEmpty()) {
        ++counts.healthy;
      }
    }
    counts.allExhausted = (counts.total > 0 && exhausted == counts.total);
    return counts;
  }

  [[nodiscard]] QString
  computeHttpStateText(const AggregateHttpCounts &counts) const {
    if (!globalHttpOverride.isEmpty()) {
      return globalHttpOverride;
    }
    if (counts.failed == 0) {
      if (counts.healthy > 0) {
        return QStringLiteral("Active");
      }
      return running ? QStringLiteral("Starting") : QStringLiteral("Idle");
    }
    if (counts.healthy > 0) {
      return QStringLiteral("Partial (%1/%2 failed)")
          .arg(counts.failed)
          .arg(counts.total);
    }
    if (counts.allExhausted) {
      return QStringLiteral("Exhausted");
    }
    return QStringLiteral("Failing (%1/%2)")
        .arg(counts.failed)
        .arg(counts.total);
  }

  void updateTrackLabels() {
    const auto counts = aggregateHttpCounts();
    httpState = computeHttpStateText(counts);
    wssStateLabel->setText(QStringLiteral("WSS: %1").arg(wssState));
    wssStateLabel->setStyleSheet(badgeStyleSheet(wssState));
    httpStateLabel->setText(
        QStringLiteral("%1 HTTP: %2").arg(activeBarInterval, httpState));
    httpStateLabel->setStyleSheet(badgeStyleSheet(httpState));
  }

  void updateLiveStatusBanner() const {
    if (!running) {
      return;
    }
    const auto counts = aggregateHttpCounts();
    const auto symbolsText = requestedSymbols.isEmpty()
                                 ? MarketMonitorTab::tr("selected symbols")
                                 : requestedSymbols.join(QStringLiteral(", "));
    const auto detailSuffix =
        lastGlobalDetail.isEmpty()
            ? QString{}
            : QStringLiteral(" (%1)").arg(lastGlobalDetail);
    if (counts.failed > 0 && counts.healthy > 0) {
      statusLabel->setText(
          MarketMonitorTab::tr("Monitoring %1 — partial (%2/%3 %4 HTTP failed)")
              .arg(symbolsText)
              .arg(counts.failed)
              .arg(counts.total)
              .arg(activeBarInterval));
      return;
    }
    if (!globalHttpOverride.isEmpty() ||
        wssState == QStringLiteral("degraded") ||
        wssState == QStringLiteral("stale")) {
      statusLabel->setText(
          MarketMonitorTab::tr("Monitoring %1 — WSS: %2 · %3 HTTP: %4%5")
              .arg(symbolsText, wssState, activeBarInterval, httpState,
                   detailSuffix));
      return;
    }
    if (wssState == QStringLiteral("Active") &&
        httpState == QStringLiteral("Active")) {
      statusLabel->setText(
          MarketMonitorTab::tr("Monitoring %1 — WSS + %2 HTTP active")
              .arg(symbolsText, activeBarInterval));
      return;
    }
    if (wssState == QStringLiteral("Active")) {
      statusLabel->setText(
          MarketMonitorTab::tr(
              "Monitoring %1 — WSS active · waiting for %2 HTTP")
              .arg(symbolsText, activeBarInterval));
      return;
    }
    if (httpState == QStringLiteral("Active")) {
      statusLabel->setText(
          MarketMonitorTab::tr(
              "Monitoring %1 — %2 HTTP active · waiting for WSS")
              .arg(symbolsText, activeBarInterval));
      return;
    }
    if (counts.failed > 0) {
      statusLabel->setText(
          MarketMonitorTab::tr("Monitoring %1 — %2 HTTP %3")
              .arg(symbolsText, activeBarInterval, httpState.toLower()));
    }
  }

  void updateRowStatus(const int row, const QString &symbolKey) const {
    const auto sym = symbolStates.value(symbolKey);
    QStringList parts;
    if (sym.hasWss) {
      parts.push_back(wssState == QStringLiteral("degraded") ||
                              wssState == QStringLiteral("stale")
                          ? QStringLiteral("WSS %1").arg(wssState)
                          : QStringLiteral("WSS ok"));
    }
    if (isFailureHttpStatus(sym.httpStatus)) {
      parts.push_back(
          QStringLiteral("%1 %2").arg(activeBarInterval, sym.httpStatus));
    } else if (!sym.barChange.isEmpty()) {
      parts.push_back(
          QStringLiteral("%1 %2").arg(activeBarInterval, sym.barChange));
    } else if (sym.httpStatus == QStringLiteral("received")) {
      parts.push_back(QStringLiteral("%1 ok").arg(activeBarInterval));
    }
    auto *item = table->item(row, static_cast<int>(MonitorColumn::trackStatus));
    item->setText(parts.isEmpty() ? QStringLiteral("Waiting")
                                  : parts.join(QStringLiteral(" · ")));
    if (isFailureHttpStatus(sym.httpStatus)) {
      item->setForeground(QColor(QStringLiteral("#fca5a5")));
      item->setBackground(QColor(QStringLiteral("#2d1519")));
      item->setToolTip(sym.lastErrorDetail.isEmpty()
                           ? QStringLiteral("HTTP track failure")
                           : sym.lastErrorDetail);
    } else if (wssState == QStringLiteral("degraded") ||
               wssState == QStringLiteral("stale")) {
      item->setForeground(QColor(QStringLiteral("#fcd34d")));
      item->setBackground(QColor(QStringLiteral("#2b2110")));
      item->setToolTip(lastGlobalDetail);
    } else {
      item->setForeground(QColor(QStringLiteral("#dce9f5")));
      item->setData(Qt::BackgroundRole, QVariant{});
      item->setToolTip(QString{});
    }
  }

  void refreshAllRowStatuses() const {
    for (auto it = rowBySymbol.constBegin(); it != rowBySymbol.constEnd();
         ++it) {
      updateRowStatus(it.value(), it.key());
    }
  }

  int ensureRow(const QString &symbol) {
    const auto key = symbol.toUpper();
    if (const auto existing = rowBySymbol.find(key);
        existing != rowBySymbol.end()) {
      return existing.value();
    }
    const auto row = table->rowCount();
    table->insertRow(row);
    table->setItem(row, static_cast<int>(MonitorColumn::symbol),
                   makeReadOnlyItem(symbol));
    for (auto column = 1; column < static_cast<int>(MonitorColumn::count);
         ++column) {
      table->setItem(row, column, makeReadOnlyItem(QStringLiteral("N/A")));
    }
    rowBySymbol.insert(key, row);
    growColumnsToFit();
    return row;
  }

  void applyChangeColor(const int row,
                        const MarketMonitorTickPreview &tick) const {
    auto *item = table->item(row, static_cast<int>(MonitorColumn::wssChange));
    const auto basis =
        tick.change.has_value() ? tick.change : tick.changePercent;
    if (!basis.has_value()) {
      item->setForeground(QColor(QStringLiteral("#dce9f5")));
      return;
    }
    if (basis.value() > 0.0) {
      item->setForeground(QColor(QStringLiteral("#34d399")));
    } else if (basis.value() < 0.0) {
      item->setForeground(QColor(QStringLiteral("#f87171")));
    } else {
      item->setForeground(QColor(QStringLiteral("#dce9f5")));
    }
  }

  void applyTickPreview(const MarketMonitorTickPreview &tick) {
    const auto key = tick.symbol.toUpper();
    const auto row = ensureRow(tick.symbol);
    table->item(row, static_cast<int>(MonitorColumn::wssPrice))
        ->setText(formatMarketMonitorPrice(tick.price));
    table->item(row, static_cast<int>(MonitorColumn::wssChange))
        ->setText(
            formatMarketMonitorSignedDelta(tick.change, tick.changePercent));
    applyChangeColor(row, tick);
    table->item(row, static_cast<int>(MonitorColumn::session))
        ->setText(formatMarketMonitorSession(tick.session));
    table->item(row, static_cast<int>(MonitorColumn::dayVolume))
        ->setText(formatMarketMonitorInteger(tick.dayVolume));
    auto *updatedItem =
        table->item(row, static_cast<int>(MonitorColumn::wssUpdated));
    updatedItem->setText(formatMarketMonitorCompactUtc(tick.receivedAt, false));
    updatedItem->setToolTip(tick.receivedAt);

    symbolStates[key].hasWss = true;
    lastWssAt = QDateTime::currentDateTimeUtc();
    wssState = QStringLiteral("Active");
    lastGlobalDetail.clear();
    updateRowStatus(row, key);
    updateTrackLabels();
    updateLiveStatusBanner();
    growColumnsToFit();
  }

  void applyMinuteBar(const MarketMonitorMinuteBar &bar) {
    if (!bar.barInterval.isEmpty() && bar.barInterval != activeBarInterval) {
      activeBarInterval = bar.barInterval;
      updateBarIntervalHeaders(activeBarInterval);
    }
    const auto key = bar.symbol.toUpper();
    const auto row = ensureRow(bar.symbol);
    table->item(row, static_cast<int>(MonitorColumn::barOpen))
        ->setText(formatMarketMonitorPrice(bar.open));
    table->item(row, static_cast<int>(MonitorColumn::barHigh))
        ->setText(formatMarketMonitorPrice(bar.high));
    table->item(row, static_cast<int>(MonitorColumn::barLow))
        ->setText(formatMarketMonitorPrice(bar.low));
    table->item(row, static_cast<int>(MonitorColumn::barClose))
        ->setText(formatMarketMonitorPrice(bar.close));
    table->item(row, static_cast<int>(MonitorColumn::barVolume))
        ->setText(formatMarketMonitorVolume(bar.volume));
    auto *tsItem =
        table->item(row, static_cast<int>(MonitorColumn::barTimestamp));
    tsItem->setText(formatMarketMonitorCompactUtc(bar.providerTimestamp, true));
    tsItem->setToolTip(bar.providerTimestamp);
    const auto change =
        bar.change.isEmpty() ? QStringLiteral("new") : bar.change;
    table->item(row, static_cast<int>(MonitorColumn::barIdentityChange))
        ->setText(formatMarketMonitorChangeState(bar.symbolIdentity, change));

    auto &sym = symbolStates[key];
    sym.httpStatus = QStringLiteral("received");
    sym.barChange = change;
    sym.lastErrorDetail.clear();
    globalHttpOverride.clear();
    lastGlobalDetail.clear();
    lastHttpAt = QDateTime::currentDateTimeUtc();
    updateRowStatus(row, key);
    updateTrackLabels();
    updateLiveStatusBanner();
    growColumnsToFit();
  }

  void applyHttpTrackStatus(const MarketMonitorTrackStatus &statusEvent) {
    if (!statusEvent.barInterval.isEmpty() &&
        statusEvent.barInterval != activeBarInterval) {
      activeBarInterval = statusEvent.barInterval;
      updateBarIntervalHeaders(activeBarInterval);
    }
    const auto detailSuffix =
        statusEvent.detail.isEmpty()
            ? QString{}
            : QStringLiteral(": %1").arg(statusEvent.detail);
    if (!statusEvent.symbol.isEmpty()) {
      const auto key = statusEvent.symbol.toUpper();
      const auto row = ensureRow(statusEvent.symbol);
      auto &sym = symbolStates[key];
      sym.httpStatus = statusEvent.status;
      if (statusEvent.status == QStringLiteral("received")) {
        sym.lastErrorDetail.clear();
        globalHttpOverride.clear();
        lastHttpAt = QDateTime::currentDateTimeUtc();
      } else if (!statusEvent.detail.isEmpty()) {
        sym.lastErrorDetail = statusEvent.detail;
      }
      updateRowStatus(row, key);
      if (!statusEvent.detail.isEmpty() ||
          isFailureHttpStatus(statusEvent.status) ||
          statusEvent.status == QStringLiteral("degraded")) {
        appendLog(QStringLiteral("%1 HTTP %2 %3%4")
                      .arg(activeBarInterval, statusEvent.symbol,
                           statusEvent.status, detailSuffix));
      }
      return;
    }
    if (statusEvent.status == QStringLiteral("degraded")) {
      globalHttpOverride = QStringLiteral("Degraded");
      lastGlobalDetail = statusEvent.detail;
    } else if (statusEvent.status == QStringLiteral("exhausted")) {
      globalHttpOverride = QStringLiteral("Exhausted");
      lastGlobalDetail = statusEvent.detail;
    } else if (statusEvent.status == QStringLiteral("stale")) {
      globalHttpOverride = QStringLiteral("stale");
      lastGlobalDetail = statusEvent.detail;
    } else if (statusEvent.status == QStringLiteral("received") ||
               statusEvent.status == QStringLiteral("ok")) {
      globalHttpOverride.clear();
      lastGlobalDetail.clear();
    }
    if (!statusEvent.detail.isEmpty() ||
        isFailureHttpStatus(statusEvent.status) ||
        statusEvent.status == QStringLiteral("degraded") ||
        statusEvent.status == QStringLiteral("stale")) {
      appendLog(QStringLiteral("%1 HTTP %2%3")
                    .arg(activeBarInterval, statusEvent.status, detailSuffix));
    }
  }

  void applyTrackStatus(const MarketMonitorTrackStatus &statusEvent) {
    if (statusEvent.track == QStringLiteral("wss")) {
      wssState = statusEvent.status;
      if (!statusEvent.detail.isEmpty()) {
        lastGlobalDetail = statusEvent.detail;
        appendLog(QStringLiteral("WSS %1: %2")
                      .arg(statusEvent.status, statusEvent.detail));
      }
      refreshAllRowStatuses();
    } else if (statusEvent.track == QStringLiteral("http_1m") ||
               statusEvent.track == QStringLiteral("http_bar")) {
      applyHttpTrackStatus(statusEvent);
    } else {
      const auto suffix = statusEvent.detail.isEmpty()
                              ? QString{}
                              : QStringLiteral(": %1").arg(statusEvent.detail);
      appendLog(QStringLiteral("Monitor %1%2").arg(statusEvent.status, suffix));
    }
    updateTrackLabels();
    updateLiveStatusBanner();
  }

  void setControlsRunning(const bool isRunning) {
    running = isRunning;
    pythonEdit->setEnabled(platformSupported && !isRunning);
    browsePythonButton->setEnabled(platformSupported && !isRunning);
    scriptEdit->setEnabled(platformSupported && !isRunning);
    browseScriptButton->setEnabled(platformSupported && !isRunning);
    symbolsEdit->setEnabled(platformSupported && !isRunning);
    barIntervalCombo->setEnabled(platformSupported && !isRunning);
    intervalSpin->setEnabled(platformSupported && !isRunning);
    timeoutSpin->setEnabled(platformSupported && !isRunning);
    staleSpin->setEnabled(platformSupported && !isRunning);
    startButton->setEnabled(platformSupported && !isRunning);
    stopButton->setEnabled(isRunning);
    if (isRunning) {
      staleTimer->start(1000);
    } else {
      staleTimer->stop();
    }
  }

  void resetProcessToIdle(const QString &statusMessage) {
    stopping = false;
    stdoutBuffer.clear();
    lastWssAt = {};
    lastHttpAt = {};
    setControlsRunning(false);
    statusLabel->setText(statusMessage);
    if (wssState == QStringLiteral("Active") ||
        wssState == QStringLiteral("Starting")) {
      wssState = QStringLiteral("Idle");
    }
    if (globalHttpOverride.isEmpty()) {
      const auto counts = aggregateHttpCounts();
      if (counts.failed == 0) {
        symbolStates.clear();
      }
    }
    updateTrackLabels();
  }

  void buildToolbar(QWidget *content, QVBoxLayout *layout) {
    auto *toolbar = std::make_unique<QHBoxLayout>().release();
    toolbar->setSpacing(8);

    symbolsEdit = std::make_unique<QLineEdit>(content).release();
    symbolsEdit->setObjectName(QStringLiteral("marketMonitorSymbolsEdit"));
    symbolsEdit->setAccessibleName(MarketMonitorTab::tr("Symbols to monitor"));
    symbolsEdit->setPlaceholderText(MarketMonitorTab::tr("AAPL, NVDA, MSFT"));

    startButton = std::make_unique<QPushButton>(
                      MarketMonitorTab::tr("Start Monitor"), content)
                      .release();
    startButton->setObjectName(QStringLiteral("marketMonitorStartButton"));
    startButton->setAccessibleName(
        MarketMonitorTab::tr("Start dual-track monitor"));

    stopButton =
        std::make_unique<QPushButton>(MarketMonitorTab::tr("Stop"), content)
            .release();
    stopButton->setObjectName(QStringLiteral("marketMonitorStopButton"));
    stopButton->setAccessibleName(
        MarketMonitorTab::tr("Stop dual-track monitor"));
    stopButton->setEnabled(false);

    settingsToggleButton = std::make_unique<QToolButton>(content).release();
    settingsToggleButton->setObjectName(
        QStringLiteral("marketMonitorSettingsToggleButton"));
    settingsToggleButton->setAccessibleName(
        MarketMonitorTab::tr("Toggle developer settings"));
    settingsToggleButton->setCheckable(true);

    wssStateLabel = std::make_unique<QLabel>(content).release();
    wssStateLabel->setObjectName(QStringLiteral("marketMonitorWssStateLabel"));
    httpStateLabel = std::make_unique<QLabel>(content).release();
    httpStateLabel->setObjectName(
        QStringLiteral("marketMonitorHttpStateLabel"));

    toolbar->addWidget(
        std::make_unique<QLabel>(MarketMonitorTab::tr("Symbols"), content)
            .release());
    toolbar->addWidget(symbolsEdit, 1);
    toolbar->addWidget(startButton);
    toolbar->addWidget(stopButton);
    toolbar->addWidget(settingsToggleButton);
    toolbar->addSpacing(6);
    toolbar->addWidget(wssStateLabel);
    toolbar->addWidget(httpStateLabel);
    layout->addLayout(toolbar);
  }

  void buildConfigGroup(QWidget *content, QVBoxLayout *layout) {
    configGroup = std::make_unique<QGroupBox>(
                      MarketMonitorTab::tr("Developer Settings"), content)
                      .release();
    configGroup->setObjectName(QStringLiteral("marketMonitorConfigGroup"));
    auto *configGrid = std::make_unique<QGridLayout>(configGroup).release();
    configGrid->setHorizontalSpacing(10);
    configGrid->setVerticalSpacing(8);

    pythonEdit = std::make_unique<QLineEdit>(configGroup).release();
    pythonEdit->setObjectName(QStringLiteral("marketMonitorPythonEdit"));
    pythonEdit->setAccessibleName(
        MarketMonitorTab::tr("External Python executable path"));
    pythonEdit->setPlaceholderText(MarketMonitorTab::tr(
        "Path to external Python 3.12+ with DataFetcher requirements"));
    pythonEdit->setText(qEnvironmentVariable("BTE_MARKET_MONITOR_PYTHON"));

    browsePythonButton = std::make_unique<QPushButton>(
                             MarketMonitorTab::tr("Browse..."), configGroup)
                             .release();
    browsePythonButton->setObjectName(
        QStringLiteral("marketMonitorBrowsePythonButton"));
    browsePythonButton->setAccessibleName(
        MarketMonitorTab::tr("Browse external Python executable"));

    scriptEdit = std::make_unique<QLineEdit>(configGroup).release();
    scriptEdit->setObjectName(QStringLiteral("marketMonitorScriptEdit"));
    scriptEdit->setAccessibleName(
        MarketMonitorTab::tr("Dual-track monitor script path"));
    scriptEdit->setPlaceholderText(
        MarketMonitorTab::tr("Path to DataFetcher/YahooDualTrackMonitor.py"));
    scriptEdit->setText(defaultScriptPath());

    browseScriptButton = std::make_unique<QPushButton>(
                             MarketMonitorTab::tr("Browse..."), configGroup)
                             .release();
    browseScriptButton->setObjectName(
        QStringLiteral("marketMonitorBrowseScriptButton"));
    browseScriptButton->setAccessibleName(
        MarketMonitorTab::tr("Browse monitor script file"));

    barIntervalCombo = std::make_unique<QComboBox>(configGroup).release();
    barIntervalCombo->setObjectName(
        QStringLiteral("marketMonitorBarIntervalCombo"));
    barIntervalCombo->setAccessibleName(
        MarketMonitorTab::tr("HTTP K-line bar interval"));
    barIntervalCombo->addItem(MarketMonitorTab::tr("1h (Hourly, default)"),
                              QStringLiteral("1h"));
    barIntervalCombo->addItem(MarketMonitorTab::tr("1m (Minute, optional)"),
                              QStringLiteral("1m"));

    intervalSpin = std::make_unique<QDoubleSpinBox>(configGroup).release();
    intervalSpin->setObjectName(QStringLiteral("marketMonitorIntervalSpin"));
    intervalSpin->setRange(1.0, 3600.0);
    intervalSpin->setDecimals(1);
    intervalSpin->setSuffix(MarketMonitorTab::tr(" s"));
    intervalSpin->setValue(60.0);

    timeoutSpin = std::make_unique<QDoubleSpinBox>(configGroup).release();
    timeoutSpin->setObjectName(QStringLiteral("marketMonitorTimeoutSpin"));
    timeoutSpin->setAccessibleName(
        MarketMonitorTab::tr("Request timeout seconds"));
    timeoutSpin->setRange(1.0, 120.0);
    timeoutSpin->setDecimals(1);
    timeoutSpin->setSuffix(MarketMonitorTab::tr(" s"));
    timeoutSpin->setValue(10.0);

    staleSpin = std::make_unique<QDoubleSpinBox>(configGroup).release();
    staleSpin->setObjectName(QStringLiteral("marketMonitorStaleSpin"));
    staleSpin->setAccessibleName(
        MarketMonitorTab::tr("Stale threshold seconds"));
    staleSpin->setRange(5.0, 3600.0);
    staleSpin->setDecimals(1);
    staleSpin->setSuffix(MarketMonitorTab::tr(" s"));
    staleSpin->setValue(90.0);

    configGrid->addWidget(
        std::make_unique<QLabel>(MarketMonitorTab::tr("Python Executable"),
                                 configGroup)
            .release(),
        0, 0);
    configGrid->addWidget(pythonEdit, 0, 1, 1, 6);
    configGrid->addWidget(browsePythonButton, 0, 7);
    configGrid->addWidget(
        std::make_unique<QLabel>(MarketMonitorTab::tr("Monitor Script"),
                                 configGroup)
            .release(),
        1, 0);
    configGrid->addWidget(scriptEdit, 1, 1, 1, 6);
    configGrid->addWidget(browseScriptButton, 1, 7);
    configGrid->addWidget(std::make_unique<QLabel>(
                              MarketMonitorTab::tr("Bar Interval"), configGroup)
                              .release(),
                          2, 0);
    configGrid->addWidget(barIntervalCombo, 2, 1);
    configGrid->addWidget(
        std::make_unique<QLabel>(MarketMonitorTab::tr("Poll Interval"),
                                 configGroup)
            .release(),
        2, 2);
    configGrid->addWidget(intervalSpin, 2, 3);
    configGrid->addWidget(
        std::make_unique<QLabel>(MarketMonitorTab::tr("Timeout"), configGroup)
            .release(),
        2, 4);
    configGrid->addWidget(timeoutSpin, 2, 5);
    configGrid->addWidget(
        std::make_unique<QLabel>(MarketMonitorTab::tr("Stale Threshold"),
                                 configGroup)
            .release(),
        2, 6);
    configGrid->addWidget(staleSpin, 2, 7);
    layout->addWidget(configGroup);
  }

  void handleStartClicked() {
    if (!platformSupported || running) {
      return;
    }
    const auto pythonPath = pythonEdit->text().trimmed();
    const QFileInfo pythonInfo{pythonPath};
    if (pythonPath.isEmpty() || !pythonInfo.exists() || !pythonInfo.isFile() ||
        !pythonInfo.isExecutable()) {
      setSettingsExpanded(true);
      statusLabel->setText(MarketMonitorTab::tr(
          "Unable to start: configure an existing executable external "
          "Python path (no system-Python or bundled-runtime fallback)."));
      return;
    }
    const auto scriptPath = scriptEdit->text().trimmed();
    const QFileInfo scriptInfo{scriptPath};
    if (scriptPath.isEmpty() || !scriptInfo.exists() || !scriptInfo.isFile()) {
      setSettingsExpanded(true);
      statusLabel->setText(MarketMonitorTab::tr(
          "Unable to start: monitor script path does not exist."));
      return;
    }
    const auto symbols = parseMarketMonitorSymbols(symbolsEdit->text());
    if (!symbols.has_value()) {
      statusLabel->setText(MarketMonitorTab::tr(
          "Unable to start: provide one or more unique valid symbols "
          "(comma or space separated)."));
      return;
    }

    activeBarInterval = barIntervalCombo->currentData().toString();
    if (activeBarInterval.isEmpty()) {
      activeBarInterval = QStringLiteral("1h");
    }
    updateBarIntervalHeaders(activeBarInterval);
    stdoutBuffer.clear();
    rowBySymbol.clear();
    symbolStates.clear();
    requestedSymbols.clear();
    for (const auto &symbol : symbols.value()) {
      requestedSymbols.push_back(symbol.toUpper());
    }
    table->setRowCount(0);
    clearLog();
    globalHttpOverride.clear();
    lastGlobalDetail.clear();
    lastWssAt = QDateTime::currentDateTimeUtc();
    lastHttpAt = lastWssAt;
    wssState = QStringLiteral("Starting");
    updateTrackLabels();

    QStringList arguments{QStringLiteral("-B"), scriptPath};
    arguments.append(symbols.value());
    arguments.push_back(QStringLiteral("--bar-interval"));
    arguments.push_back(activeBarInterval);
    arguments.push_back(QStringLiteral("--interval"));
    arguments.push_back(QString::number(intervalSpin->value(), 'f', 1));
    arguments.push_back(QStringLiteral("--timeout"));
    arguments.push_back(QString::number(timeoutSpin->value(), 'f', 1));
    arguments.push_back(QStringLiteral("--stale-seconds"));
    arguments.push_back(QString::number(staleSpin->value(), 'f', 1));

    ++generation;
    stopping = false;
    setControlsRunning(true);
    statusLabel->setText(
        MarketMonitorTab::tr("Starting dual-track monitor (%1) for %2...")
            .arg(activeBarInterval,
                 symbols.value().join(QStringLiteral(", "))));
    appendLog(QStringLiteral("Launching %1 (%2) for %3")
                  .arg(QFileInfo{scriptPath}.fileName(), activeBarInterval,
                       symbols.value().join(QStringLiteral(", "))));
    process->start(pythonPath, arguments);
  }

  void handleStaleTimeout() {
    if (!running) {
      return;
    }
    const auto now = QDateTime::currentDateTimeUtc();
    const auto staleMs = static_cast<qint64>(staleSpin->value() * 1000.0);
    const auto httpStaleMs =
        std::max(static_cast<qint64>(intervalSpin->value() * 2000.0), staleMs);
    auto changed = false;
    if (lastWssAt.isValid() && wssState == QStringLiteral("Active") &&
        lastWssAt.msecsTo(now) >= staleMs) {
      wssState = QStringLiteral("stale");
      lastGlobalDetail = QStringLiteral("no WSS tick within threshold");
      changed = true;
    }
    if (lastHttpAt.isValid() && httpState == QStringLiteral("Active") &&
        lastHttpAt.msecsTo(now) >= httpStaleMs) {
      globalHttpOverride = QStringLiteral("stale");
      lastGlobalDetail =
          QStringLiteral("no %1 bar within threshold").arg(activeBarInterval);
      changed = true;
    }
    if (changed) {
      refreshAllRowStatuses();
      updateTrackLabels();
      updateLiveStatusBanner();
    }
  }

  bool drainStdout(MarketMonitorTab *owner) {
    const auto chunk = process->readAllStandardOutput();
    if (chunk.isEmpty()) {
      return true;
    }
    const auto parsedChunk = stdoutBuffer.append(chunk);
    if (parsedChunk.overflowed) {
      appendLog(
          QStringLiteral("Protocol overflow: output exceeded bounded limit."));
      owner->stopMonitoring();
      statusLabel->setText(MarketMonitorTab::tr(
          "Stopped: monitor output exceeded bounded buffer limit."));
      return false;
    }
    for (const auto &line : parsedChunk.lines) {
      handleEvent(parseMarketMonitorJsonLine(line));
    }
    return true;
  }

  void drainStderr() {
    const auto chunk = process->readAllStandardError();
    if (chunk.isEmpty()) {
      return;
    }
    const auto text = QString::fromUtf8(chunk.left(4096));
    for (const auto &line : text.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
      appendLog(QStringLiteral("stderr: %1").arg(line));
    }
  }

  void handleProcessFinished(MarketMonitorTab *owner, const int exitCode,
                             const QProcess::ExitStatus exitStatus) {
    if (stopping || !drainStdout(owner)) {
      return;
    }
    drainStderr();
    QString message;
    if (exitStatus == QProcess::CrashExit) {
      message = MarketMonitorTab::tr("Monitor process crashed (exit code %1).")
                    .arg(exitCode);
    } else if (exitCode == 0) {
      message = MarketMonitorTab::tr("Monitor stopped (exit code 0).");
    } else {
      message =
          MarketMonitorTab::tr("Monitor exited (exit code %1).").arg(exitCode);
    }
    appendLog(message);
    resetProcessToIdle(message);
  }

  void handleEvent(const MarketMonitorEvent &event) {
    std::visit(
        Overloaded{
            [this](const MarketMonitorTickPreview &tick) {
              applyTickPreview(tick);
            },
            [this](const MarketMonitorMinuteBar &bar) { applyMinuteBar(bar); },
            [this](const MarketMonitorTrackStatus &status) {
              applyTrackStatus(status);
            },
            [this](const MarketMonitorParseError &error) {
              appendLog(
                  QStringLiteral("Protocol error: %1").arg(error.message));
              statusLabel->setText(
                  QStringLiteral("Protocol error: %1").arg(error.message));
            },
        },
        event);
  }
};

bool MarketMonitorTab::defaultPlatformSupported() noexcept {
#if defined(Q_OS_WIN)
  return false;
#else
  return true;
#endif
}

MarketMonitorTab::MarketMonitorTab(QWidget *parent)
    : MarketMonitorTab(defaultPlatformSupported(), parent) {}

MarketMonitorTab::MarketMonitorTab(const bool platformSupported,
                                   QWidget *parent)
    : QWidget(parent), state_(std::make_unique<State>()) {
  state_->platformSupported = platformSupported;
  setObjectName(QStringLiteral("marketMonitorTab"));
  setAccessibleName(tr("Market Monitor research polling tab"));
  setStyleSheet(desktopTabStyleSheet());

  auto *outerLayout = std::make_unique<QVBoxLayout>(this).release();
  outerLayout->setContentsMargins(0, 0, 0, 0);

  auto *scrollArea = std::make_unique<QScrollArea>(this).release();
  scrollArea->setObjectName(QStringLiteral("marketMonitorScrollArea"));
  scrollArea->setWidgetResizable(true);
  scrollArea->setFrameShape(QFrame::NoFrame);

  auto *content = std::make_unique<QWidget>(scrollArea).release();
  content->setObjectName(QStringLiteral("marketMonitorScrollContent"));
  auto *layout = std::make_unique<QVBoxLayout>(content).release();
  layout->setContentsMargins(16, 14, 16, 14);
  layout->setSpacing(10);

  auto *title = std::make_unique<QLabel>(
                    tr("Market Monitor (Research Dual-Track)"), content)
                    .release();
  title->setObjectName(QStringLiteral("marketMonitorTitleLabel"));
  layout->addWidget(title);

  auto *notice =
      std::make_unique<QLabel>(
          tr("Research-only unofficial Yahoo source: WebSocket tick preview "
             "(not final OHLCV) + HTTP OHLCV polling (1h default; 1m "
             "optional). "
             "Latency & adjustment basis are unknown. Confirm Yahoo Terms of "
             "Service authorization before connecting; no DuckDB, Backtest, "
             "Trading, or bundled-runtime use (POSIX/macOS developer tool)."),
          content)
          .release();
  notice->setObjectName(QStringLiteral("marketMonitorNoticeLabel"));
  notice->setAccessibleName(
      tr("Yahoo dual-track research warning and authorization notice"));
  notice->setWordWrap(true);
  notice->setStyleSheet(
      QStringLiteral("background: #2b2110; border: 1px solid #b58328; "
                     "border-radius: 6px; color: #f7deb0; padding: 7px 12px;"));
  layout->addWidget(notice);

  state_->buildToolbar(content, layout);
  state_->buildConfigGroup(content, layout);

  state_->statusLabel = std::make_unique<QLabel>(content).release();
  state_->statusLabel->setObjectName(
      QStringLiteral("marketMonitorStatusLabel"));
  state_->statusLabel->setAccessibleName(tr("Market Monitor status"));
  state_->statusLabel->setWordWrap(true);
  layout->addWidget(state_->statusLabel);

  state_->table = std::make_unique<QTableWidget>(content).release();
  state_->table->setObjectName(QStringLiteral("marketMonitorTable"));
  state_->table->setAccessibleName(tr("Dual-track Yahoo watchlist table"));
  state_->table->setColumnCount(static_cast<int>(MonitorColumn::count));
  state_->table->verticalHeader()->hide();
  state_->table->setEditTriggers(QAbstractItemView::NoEditTriggers);
  state_->table->setSelectionBehavior(QAbstractItemView::SelectRows);
  state_->table->setAlternatingRowColors(true);
  state_->table->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
  state_->table->setMinimumHeight(260);
  state_->table->horizontalHeader()->setSectionResizeMode(
      QHeaderView::Interactive);
  state_->table->horizontalHeader()->setStretchLastSection(true);
  state_->updateBarIntervalHeaders(state_->activeBarInterval);
  layout->addWidget(state_->table, 1);

  auto *logGroup =
      std::make_unique<QGroupBox>(tr("Diagnostics Log (Bounded)"), content)
          .release();
  auto *logLayout = std::make_unique<QVBoxLayout>(logGroup).release();
  logLayout->setContentsMargins(10, 8, 10, 8);
  logLayout->setSpacing(6);
  auto *logHeader = std::make_unique<QHBoxLayout>().release();
  auto *logHint =
      std::make_unique<QLabel>(
          tr("Latest 200 entries · Auto-clears on start · Auto-scrolls"),
          logGroup)
          .release();
  logHint->setObjectName(QStringLiteral("marketMonitorLogHintLabel"));
  state_->clearLogButton =
      std::make_unique<QPushButton>(tr("Clear Log"), logGroup).release();
  state_->clearLogButton->setObjectName(
      QStringLiteral("marketMonitorClearLogButton"));
  state_->clearLogButton->setAccessibleName(tr("Clear diagnostics log"));
  logHeader->addWidget(logHint, 1);
  logHeader->addWidget(state_->clearLogButton);
  logLayout->addLayout(logHeader);

  state_->logView = std::make_unique<QPlainTextEdit>(logGroup).release();
  state_->logView->setObjectName(QStringLiteral("marketMonitorLogView"));
  state_->logView->setAccessibleName(tr("Market Monitor diagnostics log"));
  state_->logView->setReadOnly(true);
  state_->logView->setMaximumHeight(132);
  logLayout->addWidget(state_->logView);
  layout->addWidget(logGroup);

  scrollArea->setWidget(content);
  outerLayout->addWidget(scrollArea);

  state_->process = std::make_unique<QProcess>(this).release();
  state_->staleTimer = std::make_unique<QTimer>(this).release();

  state_->setSettingsExpanded(!state_->hasValidConfiguredPaths());
  state_->updateTrackLabels();
  if (!platformSupported) {
    state_->setControlsRunning(false);
    state_->statusLabel->setText(
        tr("Unsupported on Windows — Market Monitor requires a POSIX/macOS "
           "developer environment."));
  } else {
    state_->statusLabel->setText(
        tr("Idle — manual start required; no automatic Yahoo connection."));
  }

  connect(state_->settingsToggleButton, &QToolButton::toggled, this,
          [this](const bool checked) { state_->setSettingsExpanded(checked); });
  connect(state_->barIntervalCombo,
          qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
            if (!state_->running) {
              const auto selected =
                  state_->barIntervalCombo->currentData().toString();
              state_->activeBarInterval =
                  selected.isEmpty() ? QStringLiteral("1h") : selected;
              state_->updateBarIntervalHeaders(state_->activeBarInterval);
              state_->updateTrackLabels();
            }
          });
  connect(state_->clearLogButton, &QPushButton::clicked, this,
          [this] { state_->clearLog(); });
  connect(state_->browsePythonButton, &QPushButton::clicked, this, [this] {
    const auto selected = QFileDialog::getOpenFileName(
        this, tr("Select External Python Executable"));
    if (!selected.isEmpty()) {
      state_->pythonEdit->setText(selected);
    }
  });
  connect(state_->browseScriptButton, &QPushButton::clicked, this, [this] {
    const auto selected = QFileDialog::getOpenFileName(
        this, tr("Select Dual-Track Monitor Script"), QString{},
        tr("Python Scripts (*.py);;All Files (*)"));
    if (!selected.isEmpty()) {
      state_->scriptEdit->setText(selected);
    }
  });
  connect(state_->startButton, &QPushButton::clicked, this,
          [this] { state_->handleStartClicked(); });
  connect(state_->stopButton, &QPushButton::clicked, this,
          [this] { stopMonitoring(); });
  connect(state_->staleTimer, &QTimer::timeout, this,
          [this] { state_->handleStaleTimeout(); });
  connect(state_->process, &QProcess::readyReadStandardOutput, this, [this] {
    if (state_->running) {
      static_cast<void>(state_->drainStdout(this));
    }
  });
  connect(state_->process, &QProcess::readyReadStandardError, this, [this] {
    if (state_->running) {
      state_->drainStderr();
    }
  });
  connect(state_->process, &QProcess::errorOccurred, this,
          [this](const QProcess::ProcessError error) {
            if (!state_->stopping && state_->running &&
                error == QProcess::FailedToStart) {
              state_->appendLog(QStringLiteral("Process failed to start: %1")
                                    .arg(state_->process->errorString()));
              state_->resetProcessToIdle(
                  tr("Failed to start monitor process: %1")
                      .arg(state_->process->errorString()));
            }
          });
  connect(state_->process,
          qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
          [this](const int exitCode, const QProcess::ExitStatus exitStatus) {
            state_->handleProcessFinished(this, exitCode, exitStatus);
          });
}

MarketMonitorTab::~MarketMonitorTab() { stopMonitoring(); }

void MarketMonitorTab::setPythonExecutablePath(const QString &path) {
  state_->pythonEdit->setText(path);
}

void MarketMonitorTab::setScriptPath(const QString &path) {
  state_->scriptEdit->setText(path);
}

void MarketMonitorTab::setBarInterval(const QString &interval) {
  const auto index = state_->barIntervalCombo->findData(interval);
  if (index >= 0) {
    state_->barIntervalCombo->setCurrentIndex(index);
  }
}

void MarketMonitorTab::setTerminationTimeoutMs(const int milliseconds) {
  state_->terminationTimeoutMs = std::max(100, milliseconds);
}

void MarketMonitorTab::stopMonitoring() {
  ++state_->generation;
  state_->stopping = true;
  if (state_->process->state() != QProcess::NotRunning) {
    state_->process->terminate();
    if (!state_->process->waitForFinished(state_->terminationTimeoutMs)) {
      state_->process->kill();
      static_cast<void>(state_->process->waitForFinished(1000));
    }
  }
  state_->wssState = QStringLiteral("Idle");
  state_->globalHttpOverride.clear();
  state_->symbolStates.clear();
  state_->lastGlobalDetail.clear();
  state_->resetProcessToIdle(
      state_->platformSupported
          ? tr("Stopped — manual start required to reconnect.")
          : tr("Unsupported on Windows — Market Monitor requires a "
               "POSIX/macOS developer environment."));
}

bool MarketMonitorTab::prepareForShutdown() {
  stopMonitoring();
  return state_->process->state() == QProcess::NotRunning;
}

} // namespace bte::frontend

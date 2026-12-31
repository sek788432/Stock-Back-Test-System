#include "MarketUpdateController.h"

#include <QChar>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QList>
#include <QProcess>
#include <QRegularExpression>
#include <QTimer>
#include <QtGlobal>
#include <qcontainerfwd.h>

#include <memory>
#include <utility>

namespace bte::app {
namespace {
QString formatRange(const QJsonValue &value) {
  const auto array = value.toArray();
  if (array.size() != 2 || !array[0].isString() || !array[1].isString()) {
    return {};
  }
  const auto first = array[0].toString();
  const auto last = array[1].toString();
  if (first.size() > 80 || last.size() > 80 || first.contains('\n') ||
      last.contains('\n')) {
    return {};
  }
  return first + " to " + last;
}
} // namespace

MarketUpdateController::MarketUpdateController(QString python, QString root,
                                               QString database, QString store,
                                               QString builder, QObject *parent)
    : QObject(parent), python_{std::move(python)}, root_{std::move(root)},
      database_{std::move(database)}, store_{std::move(store)},
      builder_{std::move(builder)} {
  process_ = std::make_unique<QProcess>(this).release();
  timer_ = std::make_unique<QTimer>(this).release();
  timer_->setInterval(60 * 60 * 1000);
  connect(timer_, &QTimer::timeout, this, &MarketUpdateController::beginUpdate);
  connect(process_, &QProcess::readyReadStandardOutput, this,
          &MarketUpdateController::readOutput);
  connect(process_, &QProcess::readyReadStandardError, this,
          [this] { static_cast<void>(process_->readAllStandardError()); });
  connect(process_, &QProcess::errorOccurred, this,
          [this](QProcess::ProcessError) {
            emit statusChanged(tr("Market update process failed."));
          });
  connect(process_, qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
          this, [this](int exitCode, QProcess::ExitStatus status) {
            readOutput();
            if (exitCode != 0 || status != QProcess::NormalExit) {
              emit statusChanged(
                  tr("Market update stopped before completion."));
            }
          });
}

MarketUpdateController::~MarketUpdateController() { stop(); }

void MarketUpdateController::start() {
  if (timer_->isActive()) {
    return;
  }
  timer_->start();
  QTimer::singleShot(0, this, &MarketUpdateController::beginUpdate);
}

void MarketUpdateController::stop() {
  timer_->stop();
  if (process_->state() == QProcess::NotRunning) {
    return;
  }
  process_->terminate();
  if (!process_->waitForFinished(3000)) {
    process_->kill();
    static_cast<void>(process_->waitForFinished(3000));
  }
}

void MarketUpdateController::beginUpdate() {
  if (!timer_->isActive() || process_->state() != QProcess::NotRunning) {
    return;
  }
  buffer_.clear();
  process_->setWorkingDirectory(root_);
  process_->setProgram(python_);
  process_->setArguments({"-B", "-m", "DataFetcher.YahooMarketUpdate",
                          "--db-path", database_, "--snapshot-store", store_,
                          "--snapshot-builder", builder_});
  emit statusChanged(tr("Updating market data in the background…"));
  process_->start();
}

void MarketUpdateController::readOutput() {
  buffer_ += process_->readAllStandardOutput();
  constexpr qsizetype maximumLine = 262144;
  while (true) {
    const auto newline = buffer_.indexOf('\n');
    if (newline < 0) {
      if (buffer_.size() > maximumLine) {
        buffer_.clear();
        process_->kill();
        emit statusChanged(tr("Market update output exceeded its limit."));
      }
      return;
    }
    if (newline > maximumLine) {
      buffer_.clear();
      process_->kill();
      emit statusChanged(tr("Market update output exceeded its limit."));
      return;
    }
    const auto line = buffer_.left(newline).trimmed();
    buffer_.remove(0, newline + 1);
    consumeLine(line);
  }
}

void MarketUpdateController::consumeLine(const QByteArray &line) {
  QJsonParseError error;
  const auto document = QJsonDocument::fromJson(line, &error);
  if (error.error != QJsonParseError::NoError || !document.isObject()) {
    return;
  }
  const auto object = document.object();
  const auto type = object.value("type").toString();
  if (type == "snapshot") {
    const auto snapshotId = object.value("snapshot_id").toString();
    static const QRegularExpression validId{"^[0-9a-f]{64}$"};
    if (validId.match(snapshotId).hasMatch()) {
      emit snapshotReady(snapshotId);
    }
  } else if (type == "progress") {
    const auto symbol = object.value("symbol").toString();
    static const QRegularExpression validSymbol{
        "^[A-Za-z0-9][A-Za-z0-9_.-]{0,63}$"};
    if (!validSymbol.match(symbol).hasMatch()) {
      return;
    }
    const auto history = formatRange(object.value("historical_unverified"));
    const auto outside = formatRange(object.value("outside_recent_window"));
    auto historicalText =
        history.isEmpty()
            ? QString{}
            : tr("Stored history, completeness unverified: %1").arg(history);
    if (!outside.isEmpty()) {
      historicalText += tr("\nOutside recent provider window: %1").arg(outside);
    }
    QStringList recentRanges;
    const auto ranges = object.value("unresolved_ranges").toArray();
    for (const auto &range : ranges) {
      const auto formatted = formatRange(range);
      if (!formatted.isEmpty()) {
        recentRanges.push_back(formatted);
      }
    }
    emit symbolProgress(symbol, historicalText, recentRanges.join("\n"));
    emit statusChanged(tr("Market update: %1").arg(symbol));
  } else if (type == "finished") {
    emit statusChanged(tr("Market update complete; %1 symbols have unverified "
                          "intervals. Historical coverage may be incomplete.")
                           .arg(object.value("unresolved_symbols").toInt()));
  } else if (type == "error") {
    emit statusChanged(
        tr("Market update failed; existing data remains available."));
  }
}

} // namespace bte::app

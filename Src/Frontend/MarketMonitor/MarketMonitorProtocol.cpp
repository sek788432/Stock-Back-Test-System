#include "MarketMonitorProtocol.h"

#include <QDateTime>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QRegularExpression>
#include <QSet>
#include <QtCore/Qt>
#include <QtCore/qchar.h>
#include <QtCore/qcontainerfwd.h>
#include <QtCore/qtypeinfo.h>

#include <cmath>
#include <limits>
#include <utility>

namespace bte::frontend {
namespace {

template <typename Value> struct FieldResult final {
  bool ok = true;
  std::optional<Value> value;
  QString error;
};

FieldResult<double>
readOptionalFiniteDouble(const QJsonObject &object, const QString &key,
                         const bool requirePositive = false,
                         const bool requireNonNegative = false) {
  if (!object.contains(key)) {
    return {};
  }
  const auto field = object.value(key);
  if (field.isNull() || field.isUndefined()) {
    return {};
  }
  if (!field.isDouble()) {
    return {.ok = false,
            .value = std::nullopt,
            .error = QString{"Field '%1' must be a number or null"}.arg(key)};
  }
  const auto number = field.toDouble();
  if (!std::isfinite(number)) {
    return {.ok = false,
            .value = std::nullopt,
            .error = QString{"Field '%1' must be finite"}.arg(key)};
  }
  if (requirePositive && number <= 0.0) {
    return {.ok = false,
            .value = std::nullopt,
            .error = QString{"Field '%1' must be positive"}.arg(key)};
  }
  if (requireNonNegative && number < 0.0) {
    return {.ok = false,
            .value = std::nullopt,
            .error = QString{"Field '%1' must be nonnegative"}.arg(key)};
  }
  return {.ok = true, .value = number, .error = {}};
}

FieldResult<std::int64_t>
readOptionalNonNegativeInt64(const QJsonObject &object, const QString &key) {
  if (!object.contains(key)) {
    return {};
  }
  const auto field = object.value(key);
  if (field.isNull() || field.isUndefined()) {
    return {};
  }
  if (!field.isDouble()) {
    return {.ok = false,
            .value = std::nullopt,
            .error = QString{"Field '%1' must be an integer or null"}.arg(key)};
  }
  const auto number = field.toDouble();
  if (!std::isfinite(number) || number < 0.0 || std::floor(number) != number ||
      number > static_cast<double>(std::numeric_limits<std::int64_t>::max())) {
    return {.ok = false,
            .value = std::nullopt,
            .error =
                QString{"Field '%1' must be a nonnegative integer"}.arg(key)};
  }
  return {.ok = true, .value = static_cast<std::int64_t>(number), .error = {}};
}

FieldResult<int> readOptionalInt(const QJsonObject &object,
                                 const QString &key) {
  const auto wide = readOptionalNonNegativeInt64(object, key);
  if (!wide.ok) {
    return {.ok = false, .value = std::nullopt, .error = wide.error};
  }
  if (!wide.value.has_value()) {
    return {};
  }
  if (wide.value.value() > std::numeric_limits<int>::max()) {
    return {.ok = false,
            .value = std::nullopt,
            .error = QString{"Field '%1' exceeds int range"}.arg(key)};
  }
  return {
      .ok = true, .value = static_cast<int>(wide.value.value()), .error = {}};
}

QString readOptionalString(const QJsonObject &object, const QString &key) {
  const auto field = object.value(key);
  return field.isString() ? field.toString() : QString{};
}

bool isSupportedBarInterval(const QString &interval) {
  return interval == QStringLiteral("1h") || interval == QStringLiteral("1m");
}

} // namespace

MarketMonitorBufferChunk
MarketMonitorLineBuffer::append(const QByteArray &chunk) {
  MarketMonitorBufferChunk result;
  if (chunk.isEmpty()) {
    return result;
  }
  const auto incomingSize = static_cast<std::size_t>(chunk.size());
  const auto currentSize = static_cast<std::size_t>(pending_.size());
  if (incomingSize > maxMarketMonitorBufferBytes ||
      currentSize > maxMarketMonitorBufferBytes - incomingSize) {
    pending_.clear();
    result.overflowed = true;
    return result;
  }
  pending_.append(chunk);
  while (true) {
    const auto newlineIndex = pending_.indexOf('\n');
    if (newlineIndex < 0) {
      break;
    }
    auto line = pending_.left(newlineIndex);
    pending_.remove(0, newlineIndex + 1);
    if (line.endsWith('\r')) {
      line.chop(1);
    }
    if (static_cast<std::size_t>(line.size()) > maxMarketMonitorLineBytes) {
      pending_.clear();
      result.overflowed = true;
      return result;
    }
    if (!line.trimmed().isEmpty()) {
      result.lines.push_back(std::move(line));
    }
  }
  if (static_cast<std::size_t>(pending_.size()) > maxMarketMonitorLineBytes) {
    pending_.clear();
    result.overflowed = true;
  }
  return result;
}

void MarketMonitorLineBuffer::clear() { pending_.clear(); }

std::optional<QStringList> parseMarketMonitorSymbols(const QString &rawInput) {
  static const QRegularExpression separator{QStringLiteral("[\\s,]+")};
  static const QRegularExpression validSymbol{
      QStringLiteral("^[A-Za-z0-9^][A-Za-z0-9.^=_-]{0,31}$")};
  const auto parts = rawInput.split(separator, Qt::SkipEmptyParts);
  if (parts.isEmpty()) {
    return std::nullopt;
  }
  QStringList symbols;
  QSet<QString> seenUpper;
  for (const auto &rawPart : parts) {
    const auto symbol = rawPart.trimmed();
    if (!validSymbol.match(symbol).hasMatch()) {
      return std::nullopt;
    }
    const auto key = symbol.toUpper();
    if (seenUpper.contains(key)) {
      return std::nullopt;
    }
    seenUpper.insert(key);
    symbols.push_back(symbol);
  }
  return symbols;
}

namespace {

MarketMonitorEvent parseTickPreview(const QJsonObject &object) {
  const auto symbol = readOptionalString(object, QStringLiteral("symbol"));
  const auto price =
      readOptionalFiniteDouble(object, QStringLiteral("price"), true);
  if (symbol.isEmpty() || !price.ok || !price.value.has_value()) {
    return MarketMonitorParseError{
        .message = price.error.isEmpty()
                       ? QStringLiteral("Invalid wss_tick_preview event")
                       : price.error};
  }
  const auto change =
      readOptionalFiniteDouble(object, QStringLiteral("change"));
  const auto changePercent =
      readOptionalFiniteDouble(object, QStringLiteral("change_percent"));
  const auto timestampMs =
      readOptionalNonNegativeInt64(object, QStringLiteral("timestamp_ms"));
  const auto dayVolume =
      readOptionalNonNegativeInt64(object, QStringLiteral("day_volume"));
  if (!change.ok) {
    return MarketMonitorParseError{.message = change.error};
  }
  if (!changePercent.ok) {
    return MarketMonitorParseError{.message = changePercent.error};
  }
  if (!timestampMs.ok) {
    return MarketMonitorParseError{.message = timestampMs.error};
  }
  if (!dayVolume.ok) {
    return MarketMonitorParseError{.message = dayVolume.error};
  }
  const auto finalFlag = object.value(QStringLiteral("is_final_ohlcv"));
  if (finalFlag.isBool() && finalFlag.toBool()) {
    return MarketMonitorParseError{
        .message = QStringLiteral("wss_tick_preview cannot be final OHLCV")};
  }
  return MarketMonitorTickPreview{
      .symbol = symbol,
      .price = price.value.value(),
      .change = change.value,
      .changePercent = changePercent.value,
      .timestampMs = timestampMs.value,
      .providerTimestamp =
          readOptionalString(object, QStringLiteral("provider_timestamp")),
      .providerTimestampUnit =
          readOptionalString(object, QStringLiteral("provider_timestamp_unit")),
      .dayVolume = dayVolume.value,
      .session = readOptionalString(object, QStringLiteral("session")),
      .receivedAt = readOptionalString(object, QStringLiteral("received_at")),
      .provenance = readOptionalString(object, QStringLiteral("provenance")),
      .status = readOptionalString(object, QStringLiteral("status")),
      .isFinalOhlcv = false,
  };
}

MarketMonitorEvent parseMinuteBar(const QJsonObject &object) {
  const auto symbol = readOptionalString(object, QStringLiteral("symbol"));
  const auto providerTimestamp =
      readOptionalString(object, QStringLiteral("provider_timestamp"));
  if (symbol.isEmpty() || providerTimestamp.isEmpty()) {
    return MarketMonitorParseError{
        .message = QStringLiteral("Invalid http_1m_bar identity fields")};
  }
  const auto open =
      readOptionalFiniteDouble(object, QStringLiteral("open"), true);
  const auto high =
      readOptionalFiniteDouble(object, QStringLiteral("high"), true);
  const auto low =
      readOptionalFiniteDouble(object, QStringLiteral("low"), true);
  const auto close =
      readOptionalFiniteDouble(object, QStringLiteral("close"), true);
  const auto volume =
      readOptionalFiniteDouble(object, QStringLiteral("volume"), false, true);
  if (!open.ok) {
    return MarketMonitorParseError{.message = open.error};
  }
  if (!high.ok) {
    return MarketMonitorParseError{.message = high.error};
  }
  if (!low.ok) {
    return MarketMonitorParseError{.message = low.error};
  }
  if (!close.ok) {
    return MarketMonitorParseError{.message = close.error};
  }
  if (!volume.ok) {
    return MarketMonitorParseError{.message = volume.error};
  }
  const auto requestedInterval =
      readOptionalString(object, QStringLiteral("requested_interval"));
  const auto explicitBarInterval =
      readOptionalString(object, QStringLiteral("bar_interval"));
  const auto barInterval =
      explicitBarInterval.isEmpty() ? requestedInterval : explicitBarInterval;
  if (!barInterval.isEmpty() && !isSupportedBarInterval(barInterval)) {
    return MarketMonitorParseError{
        .message = QStringLiteral("Unsupported bar_interval value")};
  }
  const auto finalFlag = object.value(QStringLiteral("is_final_ohlcv"));
  return MarketMonitorMinuteBar{
      .symbol = symbol,
      .providerTimestamp = providerTimestamp,
      .observedAt = readOptionalString(object, QStringLiteral("observed_at")),
      .open = open.value,
      .high = high.value,
      .low = low.value,
      .close = close.value,
      .volume = volume.value,
      .source = readOptionalString(object, QStringLiteral("source")),
      .requestedInterval = requestedInterval,
      .barInterval = barInterval,
      .intervalProvenance =
          readOptionalString(object, QStringLiteral("interval_provenance")),
      .status = readOptionalString(object, QStringLiteral("status")),
      .symbolIdentity =
          readOptionalString(object, QStringLiteral("symbol_identity")),
      .change = readOptionalString(object, QStringLiteral("change")),
      .isFinalOhlcv = !finalFlag.isBool() || finalFlag.toBool(),
  };
}

MarketMonitorEvent parseTrackStatus(const QJsonObject &object) {
  const auto track = readOptionalString(object, QStringLiteral("track"));
  const auto status = readOptionalString(object, QStringLiteral("status"));
  if (track.isEmpty() || status.isEmpty()) {
    return MarketMonitorParseError{
        .message = QStringLiteral("Invalid track_status event")};
  }
  const auto barInterval =
      readOptionalString(object, QStringLiteral("bar_interval"));
  if (!barInterval.isEmpty() && !isSupportedBarInterval(barInterval)) {
    return MarketMonitorParseError{
        .message = QStringLiteral("Unsupported bar_interval value")};
  }
  const auto attempt = readOptionalInt(object, QStringLiteral("attempt"));
  const auto rows = readOptionalInt(object, QStringLiteral("rows"));
  if (!attempt.ok) {
    return MarketMonitorParseError{.message = attempt.error};
  }
  if (!rows.ok) {
    return MarketMonitorParseError{.message = rows.error};
  }
  return MarketMonitorTrackStatus{
      .track = track,
      .symbol = readOptionalString(object, QStringLiteral("symbol")),
      .status = status,
      .detail = readOptionalString(object, QStringLiteral("detail")),
      .barInterval = barInterval,
      .attempt = attempt.value,
      .rows = rows.value,
      .observedAt = readOptionalString(object, QStringLiteral("observed_at")),
  };
}

} // namespace

MarketMonitorEvent parseMarketMonitorJsonLine(const QByteArray &line) {
  if (static_cast<std::size_t>(line.size()) > maxMarketMonitorLineBytes) {
    return MarketMonitorParseError{
        .message = QStringLiteral("JSONL line exceeds 64 KiB limit")};
  }
  QJsonParseError parseError;
  const auto document = QJsonDocument::fromJson(line, &parseError);
  if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
    return MarketMonitorParseError{.message =
                                       QStringLiteral("Malformed JSONL event")};
  }
  const auto object = document.object();
  if (object.contains(QStringLiteral("schema_version"))) {
    const auto version = object.value(QStringLiteral("schema_version"));
    if (!version.isDouble() ||
        version.toInt(-1) != expectedMarketMonitorSchemaVersion ||
        std::floor(version.toDouble()) != version.toDouble()) {
      return MarketMonitorParseError{
          .message =
              QStringLiteral("Unsupported Market Monitor schema_version")};
    }
  }
  const auto eventType =
      readOptionalString(object, QStringLiteral("event_type"));
  if (eventType == QStringLiteral("wss_tick_preview")) {
    return parseTickPreview(object);
  }
  if (eventType == QStringLiteral("http_1m_bar") ||
      eventType == QStringLiteral("http_bar")) {
    return parseMinuteBar(object);
  }
  if (eventType == QStringLiteral("track_status")) {
    return parseTrackStatus(object);
  }
  return MarketMonitorParseError{
      .message = QStringLiteral("Unknown Market Monitor event_type")};
}

QString formatMarketMonitorPrice(const std::optional<double> value) {
  if (!value.has_value() || !std::isfinite(value.value())) {
    return QStringLiteral("N/A");
  }
  return QString::number(value.value(), 'f', 2);
}

QString
formatMarketMonitorSignedDelta(const std::optional<double> change,
                               const std::optional<double> changePercent) {
  if (!change.has_value() && !changePercent.has_value()) {
    return QStringLiteral("N/A");
  }
  QStringList parts;
  if (change.has_value() && std::isfinite(change.value())) {
    const auto prefix = change.value() > 0.0 ? QStringLiteral("+") : QString{};
    parts.push_back(prefix + QString::number(change.value(), 'f', 2));
  }
  if (changePercent.has_value() && std::isfinite(changePercent.value())) {
    const auto prefix =
        changePercent.value() > 0.0 ? QStringLiteral("+") : QString{};
    parts.push_back(QStringLiteral("(%1%2%)").arg(
        prefix, QString::number(changePercent.value(), 'f', 2)));
  }
  return parts.isEmpty() ? QStringLiteral("N/A") : parts.join(QLatin1Char(' '));
}

QString formatMarketMonitorInteger(const std::optional<std::int64_t> value) {
  return value.has_value() ? QString::number(value.value())
                           : QStringLiteral("N/A");
}

QString formatMarketMonitorVolume(const std::optional<double> value) {
  if (!value.has_value() || !std::isfinite(value.value())) {
    return QStringLiteral("N/A");
  }
  if (std::floor(value.value()) == value.value()) {
    return QString::number(static_cast<std::int64_t>(value.value()));
  }
  return QString::number(value.value(), 'f', 2);
}

QString formatMarketMonitorSession(const QString &session) {
  if (session == QStringLiteral("pre_market")) {
    return QStringLiteral("Pre-Market");
  }
  if (session == QStringLiteral("regular")) {
    return QStringLiteral("Regular");
  }
  if (session == QStringLiteral("post_market")) {
    return QStringLiteral("Post-Market");
  }
  if (session == QStringLiteral("extended")) {
    return QStringLiteral("Extended");
  }
  if (session == QStringLiteral("overnight")) {
    return QStringLiteral("Overnight");
  }
  return QStringLiteral("Unknown");
}

QString formatMarketMonitorCompactUtc(const QString &isoUtc,
                                      const bool includeDate) {
  if (isoUtc.isEmpty()) {
    return QStringLiteral("N/A");
  }
  const auto parsed = QDateTime::fromString(isoUtc, Qt::ISODateWithMs);
  if (!parsed.isValid()) {
    return isoUtc;
  }
  const auto utc = parsed.toUTC();
  return utc.toString(includeDate ? QStringLiteral("MM-dd HH:mm'Z'")
                                  : QStringLiteral("HH:mm:ss'Z'"));
}

QString formatMarketMonitorChangeState(const QString &identity,
                                       const QString &change) {
  const auto resolvedIdentity =
      identity.isEmpty() ? QStringLiteral("unknown") : identity;
  const auto resolvedChange = change.isEmpty() ? QStringLiteral("new") : change;
  return QStringLiteral("%1 · %2").arg(resolvedIdentity, resolvedChange);
}

} // namespace bte::frontend

#pragma once

#include <QByteArray>
#include <QList>
#include <QString>
#include <QtCore/qcontainerfwd.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <variant>

namespace bte::frontend {

inline constexpr std::size_t maxMarketMonitorLineBytes = 65536U;
inline constexpr std::size_t maxMarketMonitorBufferBytes = 524288U;
inline constexpr std::size_t maxMarketMonitorLogLines = 200U;
inline constexpr int expectedMarketMonitorSchemaVersion = 1;

struct MarketMonitorTickPreview final {
  QString symbol;
  double price = 0.0;
  std::optional<double> change;
  std::optional<double> changePercent;
  std::optional<std::int64_t> timestampMs;
  QString providerTimestamp;
  QString providerTimestampUnit;
  std::optional<std::int64_t> dayVolume;
  QString session;
  QString receivedAt;
  QString provenance;
  QString status;
  bool isFinalOhlcv = false;
};

struct MarketMonitorMinuteBar final {
  QString symbol;
  QString providerTimestamp;
  QString observedAt;
  std::optional<double> open;
  std::optional<double> high;
  std::optional<double> low;
  std::optional<double> close;
  std::optional<double> volume;
  QString source;
  QString requestedInterval;
  QString barInterval;
  QString intervalProvenance;
  QString status;
  QString symbolIdentity;
  QString change;
  bool isFinalOhlcv = false;
};

struct MarketMonitorTrackStatus final {
  QString track;
  QString symbol;
  QString status;
  QString detail;
  QString barInterval;
  std::optional<int> attempt;
  std::optional<int> rows;
  QString observedAt;
};

struct MarketMonitorParseError final {
  QString message;
};

using MarketMonitorEvent =
    std::variant<MarketMonitorTickPreview, MarketMonitorMinuteBar,
                 MarketMonitorTrackStatus, MarketMonitorParseError>;

struct MarketMonitorBufferChunk final {
  QList<QByteArray> lines;
  bool overflowed = false;
};

class MarketMonitorLineBuffer final {
public:
  [[nodiscard]] MarketMonitorBufferChunk append(const QByteArray &chunk);
  void clear();

private:
  QByteArray pending_;
};

[[nodiscard]] std::optional<QStringList>
parseMarketMonitorSymbols(const QString &rawInput);

[[nodiscard]] MarketMonitorEvent
parseMarketMonitorJsonLine(const QByteArray &line);

[[nodiscard]] QString formatMarketMonitorPrice(std::optional<double> value);

[[nodiscard]] QString
formatMarketMonitorSignedDelta(std::optional<double> change,
                               std::optional<double> changePercent);

[[nodiscard]] QString
formatMarketMonitorInteger(std::optional<std::int64_t> value);

[[nodiscard]] QString formatMarketMonitorVolume(std::optional<double> value);

[[nodiscard]] QString formatMarketMonitorSession(const QString &session);

[[nodiscard]] QString formatMarketMonitorCompactUtc(const QString &isoUtc,
                                                    bool includeDate);

[[nodiscard]] QString formatMarketMonitorChangeState(const QString &identity,
                                                     const QString &change);

} // namespace bte::frontend

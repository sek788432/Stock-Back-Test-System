#include "Bte/Frontend/MarketMonitorTab.h"

#include "MarketMonitorProtocol.h"
#include "WaitUntil.h"

#include <QByteArray>
#include <QColor>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFile>
#include <QGroupBox>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QToolButton>
#include <QtCore/Qt>

#include <chrono>
#include <cstdint>
#include <limits>
#include <optional>
#include <variant>

#if !defined(Q_OS_WIN)
#include <csignal>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace {

bool writeExecutableFile(const QString &path, const QByteArray &content) {
  QFile file{path};
  if (!file.open(QIODevice::WriteOnly)) {
    return false;
  }
  if (file.write(content) != static_cast<qint64>(content.size())) {
    return false;
  }
  return file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                             QFileDevice::ExeOwner);
}

QByteArray fakeMonitorScript() {
  return R"(import json, os, signal, sys, time
mode = os.environ.get('BTE_FAKE_MONITOR_MODE', 'dual')
pid_file = os.environ.get('BTE_FAKE_MONITOR_PID_FILE')
args_file = os.environ.get('BTE_FAKE_MONITOR_ARGS_FILE')
if pid_file:
    with open(pid_file, 'w', encoding='utf-8') as handle:
        handle.write(str(os.getpid()))
if args_file:
    with open(args_file, 'w', encoding='utf-8') as handle:
        json.dump(sys.argv[1:], handle)
if mode == 'crash':
    sys.stderr.write('simulated crash\n')
    sys.stderr.flush()
    raise SystemExit(7)
if mode == 'normal_exit':
    sys.stderr.write('   \n\n')
    sys.stderr.flush()
    raise SystemExit(0)
if mode == 'sigkill':
    os.kill(os.getpid(), signal.SIGKILL)
if mode == 'log_flood':
    print(json.dumps({
        'schema_version': 1,
        'event_type': 'track_status',
        'track': 'wss',
        'status': 'degraded',
        'detail': 'ws_down',
    }), flush=True)
    print(json.dumps({
        'schema_version': 1,
        'event_type': 'track_status',
        'track': 'wss',
        'status': 'ok',
    }), flush=True)
    print(json.dumps({
        'schema_version': 1,
        'event_type': 'track_status',
        'track': 'http_bar',
        'status': 'received',
        'bar_interval': '1m',
    }), flush=True)
    for st in ('timeout', 'exhausted', 'degraded', 'stale', 'ok'):
        print(json.dumps({
            'schema_version': 1,
            'event_type': 'track_status',
            'track': 'http_bar',
            'status': st,
            'bar_interval': '1h',
        }), flush=True)
    for i in range(210):
        print(json.dumps({
            'schema_version': 1,
            'event_type': 'track_status',
            'track': 'http_1m',
            'symbol': 'AAPL',
            'status': 'failed',
            'bar_interval': '1h',
            'detail': f'err-{i}',
        }), flush=True)
    raise SystemExit(0)
if mode == 'partial_mixed':
    print(json.dumps({
        'schema_version': 1,
        'event_type': 'track_status',
        'track': 'monitor',
        'status': 'started',
        'bar_interval': '1h',
        'detail': 'symbols=AAPL,INVALIDSYM9999;bar_interval=1h',
    }), flush=True)
    print(json.dumps({
        'schema_version': 1,
        'event_type': 'wss_tick_preview',
        'track': 'wss',
        'symbol': 'AAPL',
        'price': 210.25,
        'change': -1.25,
        'change_percent': -0.59,
        'day_volume': 555000,
        'session': 'regular',
        'received_at': '2026-12-29T16:50:12+00:00',
        'is_final_ohlcv': False,
    }), flush=True)
    print(json.dumps({
        'schema_version': 1,
        'event_type': 'track_status',
        'track': 'http_1m',
        'symbol': 'AAPL',
        'status': 'received',
        'rows': 1,
        'bar_interval': '1h',
    }), flush=True)
    print(json.dumps({
        'schema_version': 1,
        'event_type': 'http_1m_bar',
        'track': 'http_1m',
        'symbol': 'AAPL',
        'open': 209.0,
        'high': 211.0,
        'low': 208.5,
        'close': 210.25,
        'volume': 12000,
        'provider_timestamp': '2026-12-29T16:00:00+00:00',
        'bar_interval': '1h',
        'symbol_identity': 'matched',
        'change': 'new',
        'is_final_ohlcv': True,
    }), flush=True)
    print(json.dumps({
        'schema_version': 1,
        'event_type': 'track_status',
        'track': 'http_1m',
        'symbol': 'INVALIDSYM9999',
        'status': 'failed',
        'attempt': 1,
        'bar_interval': '1h',
        'detail': 'symbol_not_found',
    }), flush=True)
    print(json.dumps({
        'schema_version': 1,
        'event_type': 'track_status',
        'track': 'http_1m',
        'symbol': 'INVALIDSYM9999',
        'status': 'exhausted',
        'bar_interval': '1h',
        'detail': 'symbol_not_found',
    }), flush=True)
    time.sleep(30)
if mode == 'all_exhausted':
    print(json.dumps({
        'schema_version': 1,
        'event_type': 'track_status',
        'track': 'http_1m',
        'symbol': 'INVALIDSYM9999',
        'status': 'exhausted',
        'bar_interval': '1h',
        'detail': 'symbol_not_found',
    }), flush=True)
    time.sleep(30)
if mode == 'msft_clean':
    print(json.dumps({
        'schema_version': 1,
        'event_type': 'http_bar',
        'track': 'http_bar',
        'symbol': 'MSFT',
        'open': 460.0,
        'high': 462.0,
        'low': 459.5,
        'close': 461.5,
        'volume': 900,
        'provider_timestamp': '2026-12-29T16:52:00+00:00',
        'bar_interval': '1m',
        'symbol_identity': 'matched',
        'change': 'new',
        'is_final_ohlcv': True,
    }), flush=True)
    print(json.dumps({
        'schema_version': 1,
        'event_type': 'track_status',
        'track': 'http_1m',
        'symbol': 'MSFT',
        'status': 'received',
        'bar_interval': '1m',
    }), flush=True)
    print(json.dumps({
        'schema_version': 1,
        'event_type': 'wss_tick_preview',
        'track': 'wss',
        'symbol': 'MSFT',
        'price': 461.5,
        'change': 0.0,
        'change_percent': 0.0,
        'received_at': '2026-12-29T16:52:05+00:00',
        'is_final_ohlcv': False,
    }), flush=True)
    time.sleep(30)
if mode == 'quiet_dual':
    print(json.dumps({
        'schema_version': 1,
        'event_type': 'wss_tick_preview',
        'track': 'wss',
        'symbol': 'AAPL',
        'price': 210.25,
        'is_final_ohlcv': False,
    }), flush=True)
    print(json.dumps({
        'schema_version': 1,
        'event_type': 'http_1m_bar',
        'track': 'http_1m',
        'symbol': 'AAPL',
        'open': 209.0,
        'high': 211.0,
        'low': 208.5,
        'close': 210.25,
        'provider_timestamp': '2026-12-29T00:00:00+00:00',
        'bar_interval': '1h',
        'is_final_ohlcv': True,
    }), flush=True)
    time.sleep(30)
    raise SystemExit(0)
if mode == 'oversized':
    sys.stdout.write('{' + ('a' * 600000) + '}\n')
    sys.stdout.flush()
    raise SystemExit(0)
if mode == 'ignore_term':
    signal.signal(signal.SIGTERM, signal.SIG_IGN)
    print(json.dumps({'schema_version': 1, 'event_type': 'track_status', 'track': 'monitor', 'status': 'started'}), flush=True)
    time.sleep(30)
    raise SystemExit(0)
if mode == 'trap_term':
    def handle(_sig, _frame):
        raise SystemExit(0)
    signal.signal(signal.SIGTERM, handle)
    print(json.dumps({'schema_version': 1, 'event_type': 'track_status', 'track': 'monitor', 'status': 'started'}), flush=True)
    time.sleep(30)
    raise SystemExit(0)
print(json.dumps({'schema_version': 1, 'event_type': 'track_status', 'track': 'monitor', 'status': 'started'}), flush=True)
print('not-json', flush=True)
print(json.dumps({
    'schema_version': 1,
    'event_type': 'wss_tick_preview',
    'track': 'wss',
    'symbol': 'AAPL',
    'price': 210.25,
    'change': 2.50,
    'change_percent': 1.20,
    'timestamp_ms': 1766970000000,
    'provider_timestamp': '1766970000000',
    'provider_timestamp_unit': 'unknown',
    'day_volume': 555000,
    'session': 'regular',
    'received_at': '2026-12-29T16:50:12+00:00',
    'provenance': 'yahoo_finance_websocket_via_yfinance',
    'status': 'observed_unverified',
    'is_final_ohlcv': False,
}), flush=True)
print(json.dumps({
    'schema_version': 1,
    'event_type': 'http_1m_bar',
    'track': 'http_1m',
    'symbol': 'AAPL',
    'open': 209.0,
    'high': 211.0,
    'low': 208.5,
    'close': 210.25,
    'volume': None,
    'provider_timestamp': '2026-12-29T16:30:00+00:00',
    'observed_at': '2026-12-29T16:50:13+00:00',
    'source': 'yahoo_yfinance_normalized_history_poll',
    'requested_interval': '1h',
    'bar_interval': '1h',
    'interval_provenance': 'unknown',
    'status': 'unknown',
    'symbol_identity': 'matched',
    'change': 'revised',
    'is_final_ohlcv': True,
}), flush=True)
print(json.dumps({
    'schema_version': 1,
    'event_type': 'track_status',
    'track': 'wss',
    'status': 'degraded',
    'detail': 'wss_exhausted_http_1h_active',
}), flush=True)
time.sleep(30)
)";
}

class MarketMonitorTabTest final : public QObject {
  Q_OBJECT

private slots:
  void protocolParsesSymbolsEventsAndRejectsInvalidPayloads();
  void lineBufferHandlesChunkingCrlfAndOverflow();
  void mountsIdleWithWarningCollapsibleSettingsAndIntervalToggle();
  void rejectsInvalidConfigurationWithoutFallback();
  void rendersDualTrackEventsAndHandlesMalformedOutput();
  void aggregatesPartialFailureDetailAndResetsLogOnRestart();
  void recoversFromOversizedOutputAndCrash();
  void handlesEnvScriptPathLogBoundExitModesAndStartFailure();
  void marksActiveTracksStaleAfterThreshold();
  void stopsTrappedAndIgnoredTermChildrenWithinBound();
};

void MarketMonitorTabTest::
    protocolParsesSymbolsEventsAndRejectsInvalidPayloads() {
  using namespace bte::frontend;

  const auto validSymbols =
      parseMarketMonitorSymbols(QStringLiteral("AAPL, BRK.B"));
  QVERIFY(validSymbols.has_value());
  QCOMPARE(validSymbols.value(), (QStringList{"AAPL", "BRK.B"}));
  QVERIFY(!parseMarketMonitorSymbols(QStringLiteral("   ")).has_value());
  QVERIFY(!parseMarketMonitorSymbols(QStringLiteral("AAPL, aapl")).has_value());
  QVERIFY(!parseMarketMonitorSymbols(QStringLiteral("BAD$SYM")).has_value());

  const auto tickEvent = parseMarketMonitorJsonLine(
      R"({"schema_version":1,"event_type":"wss_tick_preview","symbol":"AAPL","price":210.5,"change":-1.25,"change_percent":-0.59,"day_volume":1234,"session":"regular","is_final_ohlcv":false})");
  QVERIFY(std::holds_alternative<MarketMonitorTickPreview>(tickEvent));
  const auto &tick = std::get<MarketMonitorTickPreview>(tickEvent);
  QCOMPARE(tick.symbol, QStringLiteral("AAPL"));
  QCOMPARE(formatMarketMonitorPrice(tick.price), QStringLiteral("210.50"));
  QCOMPARE(formatMarketMonitorSignedDelta(tick.change, tick.changePercent),
           QStringLiteral("-1.25 (-0.59%)"));
  QCOMPARE(formatMarketMonitorInteger(tick.dayVolume), QStringLiteral("1234"));
  QCOMPARE(formatMarketMonitorSession(tick.session), QStringLiteral("Regular"));

  const auto barEvent = parseMarketMonitorJsonLine(
      R"({"schema_version":1,"event_type":"http_bar","symbol":"AAPL","open":209.0,"high":211.0,"low":208.0,"close":210.0,"volume":null,"provider_timestamp":"2026-12-29T16:30:00+00:00","bar_interval":"1h","symbol_identity":"matched","change":"new","is_final_ohlcv":true})");
  QVERIFY(std::holds_alternative<MarketMonitorMinuteBar>(barEvent));
  const auto &bar = std::get<MarketMonitorMinuteBar>(barEvent);
  QCOMPARE(bar.barInterval, QStringLiteral("1h"));
  QCOMPARE(formatMarketMonitorVolume(bar.volume), QStringLiteral("N/A"));

  const auto badBarInterval = parseMarketMonitorJsonLine(
      R"({"schema_version":1,"event_type":"http_1m_bar","symbol":"AAPL","provider_timestamp":"2026-12-29T16:30:00+00:00","bar_interval":"5m"})");
  QVERIFY(std::holds_alternative<MarketMonitorParseError>(badBarInterval));

  const auto badStatusInterval = parseMarketMonitorJsonLine(
      R"({"schema_version":1,"event_type":"track_status","track":"http_1m","status":"failed","bar_interval":"1d"})");
  QVERIFY(std::holds_alternative<MarketMonitorParseError>(badStatusInterval));

  const auto badFinalTick = parseMarketMonitorJsonLine(
      R"({"schema_version":1,"event_type":"wss_tick_preview","symbol":"AAPL","price":10.0,"is_final_ohlcv":true})");
  QVERIFY(std::holds_alternative<MarketMonitorParseError>(badFinalTick));

  const auto badSchema = parseMarketMonitorJsonLine(
      R"({"schema_version":2,"event_type":"track_status","track":"wss","status":"connected"})");
  QVERIFY(std::holds_alternative<MarketMonitorParseError>(badSchema));
  QVERIFY(std::holds_alternative<MarketMonitorParseError>(
      parseMarketMonitorJsonLine(R"({"schema_version":1.5})")));
  QVERIFY(std::holds_alternative<MarketMonitorParseError>(
      parseMarketMonitorJsonLine(R"({"schema_version":"1"})")));
  QVERIFY(std::holds_alternative<MarketMonitorParseError>(
      parseMarketMonitorJsonLine(R"([1,2,3])")));
  QVERIFY(std::holds_alternative<MarketMonitorParseError>(
      parseMarketMonitorJsonLine(R"({"event_type":"unknown_type"})")));

  // wss_tick_preview validation branches
  QVERIFY(std::holds_alternative<MarketMonitorParseError>(
      parseMarketMonitorJsonLine(
          R"({"event_type":"wss_tick_preview","price":10.0})")));
  QVERIFY(std::holds_alternative<
          MarketMonitorParseError>(parseMarketMonitorJsonLine(
      R"({"event_type":"wss_tick_preview","symbol":"AAPL","price":"bad"})")));
  QVERIFY(std::holds_alternative<
          MarketMonitorParseError>(parseMarketMonitorJsonLine(
      R"({"event_type":"wss_tick_preview","symbol":"AAPL","price":1e400})")));
  QVERIFY(std::holds_alternative<
          MarketMonitorParseError>(parseMarketMonitorJsonLine(
      R"({"event_type":"wss_tick_preview","symbol":"AAPL","price":-1.0})")));
  QVERIFY(std::holds_alternative<
          MarketMonitorParseError>(parseMarketMonitorJsonLine(
      R"({"event_type":"wss_tick_preview","symbol":"AAPL","price":10.0,"change":"bad"})")));
  QVERIFY(std::holds_alternative<
          MarketMonitorParseError>(parseMarketMonitorJsonLine(
      R"({"event_type":"wss_tick_preview","symbol":"AAPL","price":10.0,"change_percent":"bad"})")));
  QVERIFY(std::holds_alternative<
          MarketMonitorParseError>(parseMarketMonitorJsonLine(
      R"({"event_type":"wss_tick_preview","symbol":"AAPL","price":10.0,"timestamp_ms":"bad"})")));
  QVERIFY(std::holds_alternative<
          MarketMonitorParseError>(parseMarketMonitorJsonLine(
      R"({"event_type":"wss_tick_preview","symbol":"AAPL","price":10.0,"timestamp_ms":-5})")));
  QVERIFY(std::holds_alternative<
          MarketMonitorParseError>(parseMarketMonitorJsonLine(
      R"({"event_type":"wss_tick_preview","symbol":"AAPL","price":10.0,"day_volume":1.5})")));

  // http_1m_bar validation branches
  QVERIFY(std::holds_alternative<MarketMonitorParseError>(
      parseMarketMonitorJsonLine(
          R"({"event_type":"http_1m_bar","symbol":"AAPL"})")));
  QVERIFY(std::holds_alternative<
          MarketMonitorParseError>(parseMarketMonitorJsonLine(
      R"({"event_type":"http_1m_bar","symbol":"AAPL","provider_timestamp":"t","open":0.0})")));
  QVERIFY(std::holds_alternative<
          MarketMonitorParseError>(parseMarketMonitorJsonLine(
      R"({"event_type":"http_1m_bar","symbol":"AAPL","provider_timestamp":"t","high":-1.0})")));
  QVERIFY(std::holds_alternative<
          MarketMonitorParseError>(parseMarketMonitorJsonLine(
      R"({"event_type":"http_1m_bar","symbol":"AAPL","provider_timestamp":"t","low":"bad"})")));
  QVERIFY(std::holds_alternative<
          MarketMonitorParseError>(parseMarketMonitorJsonLine(
      R"({"event_type":"http_1m_bar","symbol":"AAPL","provider_timestamp":"t","close":0.0})")));
  QVERIFY(std::holds_alternative<
          MarketMonitorParseError>(parseMarketMonitorJsonLine(
      R"({"event_type":"http_1m_bar","symbol":"AAPL","provider_timestamp":"t","volume":-1.0})")));

  // track_status validation and valid payload branches
  QVERIFY(std::holds_alternative<
          MarketMonitorParseError>(parseMarketMonitorJsonLine(
      R"({"event_type":"wss_tick_preview","symbol":"AAPL","price":null})")));
  QVERIFY(std::holds_alternative<
          MarketMonitorParseError>(parseMarketMonitorJsonLine(
      R"({"event_type":"wss_tick_preview","symbol":"AAPL","price":10.0,"day_volume":-5})")));
  QVERIFY(std::holds_alternative<
          MarketMonitorParseError>(parseMarketMonitorJsonLine(
      R"({"event_type":"wss_tick_preview","symbol":"AAPL","price":10.0,"change":null,"day_volume":null,"is_final_ohlcv":true})")));
  QVERIFY(std::holds_alternative<
          MarketMonitorParseError>(parseMarketMonitorJsonLine(
      R"({"event_type":"http_1m_bar","symbol":"AAPL","provider_timestamp":"t","bar_interval":"5m"})")));
  const auto barFallback = parseMarketMonitorJsonLine(
      R"({"event_type":"http_1m_bar","symbol":"AAPL","provider_timestamp":"t","requested_interval":"1h","is_final_ohlcv":false})");
  QVERIFY(std::holds_alternative<MarketMonitorMinuteBar>(barFallback));
  QCOMPARE(std::get<MarketMonitorMinuteBar>(barFallback).barInterval,
           QStringLiteral("1h"));
  QVERIFY(!std::get<MarketMonitorMinuteBar>(barFallback).isFinalOhlcv);
  const auto barWithoutFinality = parseMarketMonitorJsonLine(
      R"({"event_type":"http_1m_bar","symbol":"AAPL","provider_timestamp":"t"})");
  QVERIFY(std::holds_alternative<MarketMonitorMinuteBar>(barWithoutFinality));
  QVERIFY(!std::get<MarketMonitorMinuteBar>(barWithoutFinality).isFinalOhlcv);
  QVERIFY(std::holds_alternative<MarketMonitorParseError>(
      parseMarketMonitorJsonLine(
          R"({"event_type":"track_status","track":"wss"})")));
  QVERIFY(std::holds_alternative<
          MarketMonitorParseError>(parseMarketMonitorJsonLine(
      R"({"event_type":"track_status","track":"http_1m","status":"ok","bar_interval":"5m"})")));
  QVERIFY(std::holds_alternative<
          MarketMonitorParseError>(parseMarketMonitorJsonLine(
      R"({"event_type":"track_status","track":"wss","status":"ok","attempt":"bad"})")));
  QVERIFY(std::holds_alternative<
          MarketMonitorParseError>(parseMarketMonitorJsonLine(
      R"({"event_type":"track_status","track":"wss","status":"ok","rows":3000000000})")));
  const auto statusOk = parseMarketMonitorJsonLine(
      R"({"event_type":"track_status","track":"http_1m","symbol":"AAPL","status":"ok","bar_interval":"1h","attempt":null,"rows":2})");
  QVERIFY(std::holds_alternative<MarketMonitorTrackStatus>(statusOk));
  QCOMPARE(std::get<MarketMonitorTrackStatus>(statusOk).rows,
           std::optional<int>{2});
  QCOMPARE(std::get<MarketMonitorTrackStatus>(statusOk).barInterval,
           QStringLiteral("1h"));
  QVERIFY(!std::get<MarketMonitorTrackStatus>(statusOk).attempt.has_value());

  // Formatter edge cases
  QCOMPARE(formatMarketMonitorPrice(std::nullopt), QStringLiteral("N/A"));
  QCOMPARE(formatMarketMonitorPrice(std::numeric_limits<double>::quiet_NaN()),
           QStringLiteral("N/A"));
  QCOMPARE(formatMarketMonitorSignedDelta(std::nullopt, std::nullopt),
           QStringLiteral("N/A"));
  QCOMPARE(formatMarketMonitorSignedDelta(
               std::numeric_limits<double>::quiet_NaN(), std::nullopt),
           QStringLiteral("N/A"));
  QCOMPARE(formatMarketMonitorSignedDelta(0.0, -0.5),
           QStringLiteral("0.00 (-0.50%)"));
  QCOMPARE(formatMarketMonitorSignedDelta(1.5, std::nullopt),
           QStringLiteral("+1.50"));
  QCOMPARE(formatMarketMonitorSignedDelta(std::nullopt, 2.25),
           QStringLiteral("(+2.25%)"));
  QCOMPARE(formatMarketMonitorInteger(std::nullopt), QStringLiteral("N/A"));
  QCOMPARE(formatMarketMonitorVolume(std::nullopt), QStringLiteral("N/A"));
  QCOMPARE(formatMarketMonitorVolume(100.0), QStringLiteral("100"));
  QCOMPARE(formatMarketMonitorVolume(12.25), QStringLiteral("12.25"));
  QCOMPARE(formatMarketMonitorSession(QStringLiteral("pre_market")),
           QStringLiteral("Pre-Market"));
  QCOMPARE(formatMarketMonitorSession(QStringLiteral("post_market")),
           QStringLiteral("Post-Market"));
  QCOMPARE(formatMarketMonitorSession(QStringLiteral("extended")),
           QStringLiteral("Extended"));
  QCOMPARE(formatMarketMonitorSession(QStringLiteral("overnight")),
           QStringLiteral("Overnight"));
  QCOMPARE(formatMarketMonitorSession(QStringLiteral("other")),
           QStringLiteral("Unknown"));
  QCOMPARE(formatMarketMonitorCompactUtc(QString{}, false),
           QStringLiteral("N/A"));
  QCOMPARE(formatMarketMonitorCompactUtc(QStringLiteral("not-a-time"), true),
           QStringLiteral("not-a-time"));
  QCOMPARE(formatMarketMonitorCompactUtc(
               QStringLiteral("2026-12-29T16:50:12+00:00"), false),
           QStringLiteral("16:50:12Z"));
  QCOMPARE(formatMarketMonitorCompactUtc(
               QStringLiteral("2026-12-29T16:50:12.250+00:00"), true),
           QStringLiteral("12-29 16:50Z"));
  QCOMPARE(formatMarketMonitorChangeState(QString{}, QString{}),
           QStringLiteral("unknown · new"));
  QCOMPARE(formatMarketMonitorChangeState(QStringLiteral("matched"),
                                          QStringLiteral("revised")),
           QStringLiteral("matched · revised"));

  const auto oversized =
      QByteArray(static_cast<qsizetype>(maxMarketMonitorLineBytes + 1U), 'x');
  QVERIFY(std::holds_alternative<MarketMonitorParseError>(
      parseMarketMonitorJsonLine(oversized)));
}

void MarketMonitorTabTest::lineBufferHandlesChunkingCrlfAndOverflow() {
  bte::frontend::MarketMonitorLineBuffer buffer;
  QVERIFY(!buffer.append(QByteArray{}).overflowed);
  const auto first = buffer.append(QByteArrayLiteral("{\"a\":1}\r\n{\"b\":"));
  QVERIFY(!first.overflowed);
  QCOMPARE(first.lines.size(), 1);
  QCOMPARE(first.lines.first(), QByteArrayLiteral("{\"a\":1}"));

  const auto second = buffer.append(QByteArrayLiteral("2}\n\n"));
  QVERIFY(!second.overflowed);
  QCOMPARE(second.lines.size(), 1);
  QCOMPARE(second.lines.first(), QByteArrayLiteral("{\"b\":2}"));

  const auto oversizedLine = buffer.append(
      QByteArray(
          static_cast<qsizetype>(bte::frontend::maxMarketMonitorLineBytes + 1U),
          'y') +
      '\n');
  QVERIFY(oversizedLine.overflowed);
  buffer.clear();

  const auto oversizedPending = buffer.append(QByteArray(
      static_cast<qsizetype>(bte::frontend::maxMarketMonitorLineBytes + 1U),
      'p'));
  QVERIFY(oversizedPending.overflowed);

  QVERIFY(!buffer.append(QByteArray(60000, 'c')).overflowed);
  QVERIFY(buffer.append(QByteArray(500000, 'd')).overflowed);

  const auto overflow = buffer.append(QByteArray(
      static_cast<qsizetype>(bte::frontend::maxMarketMonitorBufferBytes + 1U),
      'z'));
  QVERIFY(overflow.overflowed);
}

void MarketMonitorTabTest::
    mountsIdleWithWarningCollapsibleSettingsAndIntervalToggle() {
  QTemporaryDir tempDir;
  QVERIFY(tempDir.isValid());
  const auto script = tempDir.filePath("fake.py");
  QVERIFY(writeExecutableFile(script, fakeMonitorScript()));

  // Valid configured paths default Developer Settings to collapsed.
  qputenv("BTE_MARKET_MONITOR_PYTHON",
          QByteArrayLiteral(BTE_TEST_PYTHON_EXECUTABLE));
  qputenv("BTE_MARKET_MONITOR_SCRIPT", script.toUtf8());
  bte::frontend::MarketMonitorTab tab{true};
  const auto *notice = tab.findChild<QLabel *>("marketMonitorNoticeLabel");
  const auto *start = tab.findChild<QPushButton *>("marketMonitorStartButton");
  const auto *stop = tab.findChild<QPushButton *>("marketMonitorStopButton");
  const auto *status = tab.findChild<QLabel *>("marketMonitorStatusLabel");
  const auto *httpState =
      tab.findChild<QLabel *>("marketMonitorHttpStateLabel");
  const auto *configGroup =
      tab.findChild<QGroupBox *>("marketMonitorConfigGroup");
  auto *toggle =
      tab.findChild<QToolButton *>("marketMonitorSettingsToggleButton");
  auto *table = tab.findChild<QTableWidget *>("marketMonitorTable");
  QVERIFY(notice && start && stop && status && httpState && configGroup &&
          toggle && table);
  QVERIFY(notice->text().contains("WebSocket"));
  QVERIFY(notice->text().contains("HTTP"));
  QVERIFY(notice->text().contains("1h default"));
  QVERIFY(notice->text().contains("Terms of Service"));
  QVERIFY(start->isEnabled());
  QVERIFY(!stop->isEnabled());
  QVERIFY(status->text().contains("Idle"));
  QVERIFY(httpState->text().contains("1h HTTP: Idle"));
  QVERIFY(configGroup->isHidden());
  QVERIFY(!toggle->isChecked());
  QCOMPARE(table->horizontalHeaderItem(6)->text(), QStringLiteral("1h O"));

  toggle->click();
  QVERIFY(!configGroup->isHidden());
  QVERIFY(toggle->text().contains("▾"));

  tab.setBarInterval(QStringLiteral("1m"));
  QCOMPARE(table->horizontalHeaderItem(6)->text(), QStringLiteral("1m O"));
  QVERIFY(httpState->text().contains("1m HTTP: Idle"));
  tab.setBarInterval(QStringLiteral("invalid"));
  QVERIFY(httpState->text().contains("1m HTTP: Idle"));
  auto *intervalCombo =
      tab.findChild<QComboBox *>("marketMonitorBarIntervalCombo");
  QVERIFY(intervalCombo != nullptr);
  intervalCombo->setCurrentIndex(0);
  QCOMPARE(table->horizontalHeaderItem(6)->text(), QStringLiteral("1h O"));

  qunsetenv("BTE_MARKET_MONITOR_PYTHON");
  qunsetenv("BTE_MARKET_MONITOR_SCRIPT");

  bte::frontend::MarketMonitorTab unsupported{false};
  const auto *unsupportedStart =
      unsupported.findChild<QPushButton *>("marketMonitorStartButton");
  const auto *unsupportedStatus =
      unsupported.findChild<QLabel *>("marketMonitorStatusLabel");
  const auto *unsupportedConfig =
      unsupported.findChild<QGroupBox *>("marketMonitorConfigGroup");
  QVERIFY(unsupportedStart && unsupportedStatus && unsupportedConfig);
  QVERIFY(!unsupportedStart->isEnabled());
  QVERIFY(unsupportedStatus->text().contains("Windows"));
  QVERIFY(!unsupportedConfig->isHidden());
}

void MarketMonitorTabTest::rejectsInvalidConfigurationWithoutFallback() {
  QTemporaryDir tempDir;
  QVERIFY(tempDir.isValid());
  const auto nonExec = tempDir.filePath("python-nonexec");
  QFile file{nonExec};
  QVERIFY(file.open(QIODevice::WriteOnly));
  file.write("not executable");
  file.close();
  QVERIFY(
      file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner));

  const auto script = tempDir.filePath("fake.py");
  QVERIFY(writeExecutableFile(script, fakeMonitorScript()));

  bte::frontend::MarketMonitorTab tab{true};
  auto *symbols = tab.findChild<QLineEdit *>("marketMonitorSymbolsEdit");
  auto *start = tab.findChild<QPushButton *>("marketMonitorStartButton");
  auto *status = tab.findChild<QLabel *>("marketMonitorStatusLabel");
  auto *configGroup = tab.findChild<QGroupBox *>("marketMonitorConfigGroup");
  QVERIFY(symbols && start && status && configGroup);
  symbols->setText("AAPL");

  tab.setPythonExecutablePath(tempDir.filePath("missing-python"));
  tab.setScriptPath(script);
  start->click();
  QVERIFY(status->text().contains("no system-Python"));
  QVERIFY(!configGroup->isHidden());

  tab.setPythonExecutablePath(nonExec);
  start->click();
  QVERIFY(status->text().contains("no system-Python"));

  tab.setPythonExecutablePath(QStringLiteral(BTE_TEST_PYTHON_EXECUTABLE));
  tab.setScriptPath(tempDir.filePath("missing-script.py"));
  start->click();
  QVERIFY(status->text().contains("script path does not exist"));

  tab.setScriptPath(script);
  symbols->setText("AAPL aapl");
  start->click();
  QVERIFY(status->text().contains("unique valid symbols"));
}

void MarketMonitorTabTest::rendersDualTrackEventsAndHandlesMalformedOutput() {
  QTemporaryDir tempDir;
  QVERIFY(tempDir.isValid());
  const auto script = tempDir.filePath("fake.py");
  const auto argsFile = tempDir.filePath("args.json");
  QVERIFY(writeExecutableFile(script, fakeMonitorScript()));
  qputenv("BTE_FAKE_MONITOR_MODE", "dual");
  qputenv("BTE_FAKE_MONITOR_ARGS_FILE", argsFile.toUtf8());
  qunsetenv("BTE_FAKE_MONITOR_PID_FILE");

  bte::frontend::MarketMonitorTab tab{true};
  tab.setTerminationTimeoutMs(1000);
  tab.setPythonExecutablePath(QStringLiteral(BTE_TEST_PYTHON_EXECUTABLE));
  tab.setScriptPath(script);
  tab.findChild<QLineEdit *>("marketMonitorSymbolsEdit")->setText("AAPL");
  auto *start = tab.findChild<QPushButton *>("marketMonitorStartButton");
  auto *stop = tab.findChild<QPushButton *>("marketMonitorStopButton");
  auto *table = tab.findChild<QTableWidget *>("marketMonitorTable");
  auto *wssState = tab.findChild<QLabel *>("marketMonitorWssStateLabel");
  auto *httpState = tab.findChild<QLabel *>("marketMonitorHttpStateLabel");
  auto *status = tab.findChild<QLabel *>("marketMonitorStatusLabel");
  auto *logView = tab.findChild<QPlainTextEdit *>("marketMonitorLogView");
  QVERIFY(start && stop && table && wssState && httpState && status && logView);

  start->click();
  QVERIFY(bte::test::waitUntil([table, wssState, logView] {
    return table->rowCount() == 1 && wssState->text().contains("degraded") &&
           logView->toPlainText().contains("Protocol error");
  }));
  QCOMPARE(table->item(0, 0)->text(), QStringLiteral("AAPL"));
  QCOMPARE(table->item(0, 1)->text(), QStringLiteral("210.25"));
  QCOMPARE(table->item(0, 2)->text(), QStringLiteral("+2.50 (+1.20%)"));
  QCOMPARE(table->item(0, 2)->foreground().color(),
           QColor(QStringLiteral("#34d399")));
  QCOMPARE(table->item(0, 3)->text(), QStringLiteral("Regular"));
  QCOMPARE(table->item(0, 4)->text(), QStringLiteral("555000"));
  QCOMPARE(table->item(0, 5)->text(), QStringLiteral("16:50:12Z"));
  QCOMPARE(table->item(0, 5)->toolTip(),
           QStringLiteral("2026-12-29T16:50:12+00:00"));
  QCOMPARE(table->item(0, 6)->text(), QStringLiteral("209.00"));
  QCOMPARE(table->item(0, 9)->text(), QStringLiteral("210.25"));
  QCOMPARE(table->item(0, 10)->text(), QStringLiteral("N/A"));
  QCOMPARE(table->item(0, 11)->text(), QStringLiteral("12-29 16:30Z"));
  QCOMPARE(table->item(0, 12)->text(), QStringLiteral("matched · revised"));
  QCOMPARE(table->item(0, 13)->text(),
           QStringLiteral("WSS degraded · 1h revised"));
  QVERIFY(httpState->text().contains("1h HTTP: Active"));
  QVERIFY(status->text().contains("WSS: degraded"));

  QFile savedArgs{argsFile};
  QVERIFY(savedArgs.open(QIODevice::ReadOnly));
  const auto argsText = QString::fromUtf8(savedArgs.readAll());
  QVERIFY(argsText.contains(QStringLiteral("--bar-interval")));
  QVERIFY(argsText.contains(QStringLiteral("1h")));

  stop->click();
  QVERIFY(start->isEnabled());
  QVERIFY(!stop->isEnabled());
  qunsetenv("BTE_FAKE_MONITOR_MODE");
  qunsetenv("BTE_FAKE_MONITOR_ARGS_FILE");
}

void MarketMonitorTabTest::
    aggregatesPartialFailureDetailAndResetsLogOnRestart() {
  QTemporaryDir tempDir;
  QVERIFY(tempDir.isValid());
  const auto script = tempDir.filePath("fake.py");
  QVERIFY(writeExecutableFile(script, fakeMonitorScript()));
  qunsetenv("BTE_FAKE_MONITOR_PID_FILE");
  qunsetenv("BTE_FAKE_MONITOR_ARGS_FILE");

  bte::frontend::MarketMonitorTab tab{true};
  tab.setTerminationTimeoutMs(1000);
  tab.setPythonExecutablePath(QStringLiteral(BTE_TEST_PYTHON_EXECUTABLE));
  tab.setScriptPath(script);
  auto *symbols = tab.findChild<QLineEdit *>("marketMonitorSymbolsEdit");
  auto *start = tab.findChild<QPushButton *>("marketMonitorStartButton");
  auto *stop = tab.findChild<QPushButton *>("marketMonitorStopButton");
  auto *clearLog = tab.findChild<QPushButton *>("marketMonitorClearLogButton");
  auto *table = tab.findChild<QTableWidget *>("marketMonitorTable");
  auto *httpState = tab.findChild<QLabel *>("marketMonitorHttpStateLabel");
  auto *status = tab.findChild<QLabel *>("marketMonitorStatusLabel");
  auto *logView = tab.findChild<QPlainTextEdit *>("marketMonitorLogView");
  QVERIFY(symbols && start && stop && clearLog && table && httpState &&
          status && logView);

  symbols->setText("AAPL, INVALIDSYM9999");
  qputenv("BTE_FAKE_MONITOR_MODE", "partial_mixed");
  start->click();
  QVERIFY(bte::test::waitUntil([table, httpState, logView] {
    return table->rowCount() == 2 &&
           httpState->text().contains("Partial (1/2 failed)") &&
           logView->toPlainText().contains("symbol_not_found");
  }));
  QVERIFY(!httpState->text().contains("exhausted", Qt::CaseInsensitive));
  QVERIFY(status->text().contains("partial (1/2 1h HTTP failed)"));
  QCOMPARE(table->item(0, 2)->foreground().color(),
           QColor(QStringLiteral("#f87171")));
  QCOMPARE(table->item(0, 13)->text(), QStringLiteral("WSS ok · 1h new"));
  QCOMPARE(table->item(1, 13)->text(), QStringLiteral("1h exhausted"));
  QCOMPARE(table->item(1, 13)->toolTip(), QStringLiteral("symbol_not_found"));
  QVERIFY(logView->toPlainText().contains(
      "1h HTTP INVALIDSYM9999 failed: symbol_not_found"));
  stop->click();

  // Restart with a new symbol and verify old INVALIDSYM9999 log lines clear
  // and dynamic bar_interval switch to 1m updates headers cleanly.
  symbols->setText("MSFT");
  qputenv("BTE_FAKE_MONITOR_MODE", "msft_clean");
  start->click();
  QVERIFY(bte::test::waitUntil([table, status, logView] {
    return table->rowCount() == 1 && status->text().contains("WSS + 1m HTTP") &&
           logView->toPlainText().contains("MSFT");
  }));
  QVERIFY(!logView->toPlainText().contains("INVALIDSYM9999"));
  QCOMPARE(table->horizontalHeaderItem(6)->text(), QStringLiteral("1m O"));
  QCOMPARE(table->item(0, 2)->foreground().color(),
           QColor(QStringLiteral("#dce9f5")));
  QCOMPARE(table->item(0, 13)->text(), QStringLiteral("WSS ok · 1m new"));
  stop->click();

  clearLog->click();
  QVERIFY(logView->toPlainText().isEmpty());

  // All requested symbols exhausted -> global Exhausted.
  symbols->setText("INVALIDSYM9999");
  qputenv("BTE_FAKE_MONITOR_MODE", "all_exhausted");
  start->click();
  QVERIFY(bte::test::waitUntil(
      [httpState] { return httpState->text().contains("Exhausted"); }));
  stop->click();
  qunsetenv("BTE_FAKE_MONITOR_MODE");
}

void MarketMonitorTabTest::recoversFromOversizedOutputAndCrash() {
  QTemporaryDir tempDir;
  QVERIFY(tempDir.isValid());
  const auto script = tempDir.filePath("fake.py");
  QVERIFY(writeExecutableFile(script, fakeMonitorScript()));

  bte::frontend::MarketMonitorTab tab{true};
  tab.setPythonExecutablePath(QStringLiteral(BTE_TEST_PYTHON_EXECUTABLE));
  tab.setScriptPath(script);
  tab.findChild<QLineEdit *>("marketMonitorSymbolsEdit")->setText("AAPL");
  auto *start = tab.findChild<QPushButton *>("marketMonitorStartButton");
  auto *status = tab.findChild<QLabel *>("marketMonitorStatusLabel");
  auto *logView = tab.findChild<QPlainTextEdit *>("marketMonitorLogView");
  QVERIFY(start && status && logView);

  qputenv("BTE_FAKE_MONITOR_MODE", "oversized");
  start->click();
  QVERIFY(bte::test::waitUntil([start, status] {
    return start->isEnabled() && status->text().contains("bounded buffer");
  }));

  qputenv("BTE_FAKE_MONITOR_MODE", "crash");
  start->click();
  QVERIFY(bte::test::waitUntil([start, status, logView] {
    return start->isEnabled() && status->text().contains("exit code 7") &&
           logView->toPlainText().contains("simulated crash");
  }));
  qunsetenv("BTE_FAKE_MONITOR_MODE");
}

void MarketMonitorTabTest::
    handlesEnvScriptPathLogBoundExitModesAndStartFailure() {
  QTemporaryDir tempDir;
  QVERIFY(tempDir.isValid());
  const auto script = tempDir.filePath("fake.py");
  QVERIFY(writeExecutableFile(script, fakeMonitorScript()));
  qputenv("BTE_MARKET_MONITOR_SCRIPT", script.toUtf8());

  bte::frontend::MarketMonitorTab tab{true};
  auto *scriptEdit = tab.findChild<QLineEdit *>("marketMonitorScriptEdit");
  QCOMPARE(scriptEdit->text(), script);
  qunsetenv("BTE_MARKET_MONITOR_SCRIPT");

  tab.setPythonExecutablePath(QStringLiteral(BTE_TEST_PYTHON_EXECUTABLE));
  tab.findChild<QLineEdit *>("marketMonitorSymbolsEdit")->setText("AAPL");
  auto *start = tab.findChild<QPushButton *>("marketMonitorStartButton");
  auto *status = tab.findChild<QLabel *>("marketMonitorStatusLabel");
  auto *table = tab.findChild<QTableWidget *>("marketMonitorTable");
  auto *httpState = tab.findChild<QLabel *>("marketMonitorHttpStateLabel");
  auto *logView = tab.findChild<QPlainTextEdit *>("marketMonitorLogView");
  QVERIFY(start && status && table && httpState && logView);

  qputenv("BTE_FAKE_MONITOR_MODE", "log_flood");
  start->click();
  QVERIFY(bte::test::waitUntil([start, status, table, httpState] {
    return start->isEnabled() && status->text().contains("exit code 0") &&
           table->rowCount() == 1 && httpState->text().contains("Failing");
  }));
  QCOMPARE(logView->toPlainText()
               .split(QLatin1Char('\n'), Qt::SkipEmptyParts)
               .size(),
           static_cast<int>(bte::frontend::maxMarketMonitorLogLines));
  QVERIFY(logView->toPlainText().contains("err-209"));
  QCOMPARE(logView->verticalScrollBar()->value(),
           logView->verticalScrollBar()->maximum());

  qputenv("BTE_FAKE_MONITOR_MODE", "normal_exit");
  start->click();
  QVERIFY(bte::test::waitUntil([start, status] {
    return start->isEnabled() && status->text().contains("stopped");
  }));

#if !defined(Q_OS_WIN)
  qputenv("BTE_FAKE_MONITOR_MODE", "sigkill");
  start->click();
  QVERIFY(bte::test::waitUntil([start, status] {
    return start->isEnabled() && status->text().contains("crashed");
  }));
  qunsetenv("BTE_FAKE_MONITOR_MODE");

  const auto badShebang = tempDir.filePath("bad-shebang");
  QVERIFY(
      writeExecutableFile(badShebang, "#!/nonexistent/bte-missing-python\n"));
  tab.setPythonExecutablePath(badShebang);
  start->click();
  QVERIFY(bte::test::waitUntil([start, status] {
    return start->isEnabled() && status->text().contains("Failed to start");
  }));
#else
  qunsetenv("BTE_FAKE_MONITOR_MODE");
#endif
}

void MarketMonitorTabTest::marksActiveTracksStaleAfterThreshold() {
  QTemporaryDir tempDir;
  QVERIFY(tempDir.isValid());
  const auto script = tempDir.filePath("fake.py");
  QVERIFY(writeExecutableFile(script, fakeMonitorScript()));
  qputenv("BTE_FAKE_MONITOR_MODE", "quiet_dual");
  qunsetenv("BTE_FAKE_MONITOR_PID_FILE");

  bte::frontend::MarketMonitorTab tab{true};
  tab.setPythonExecutablePath(QStringLiteral(BTE_TEST_PYTHON_EXECUTABLE));
  tab.setScriptPath(script);
  tab.findChild<QLineEdit *>("marketMonitorSymbolsEdit")->setText("AAPL");
  tab.findChild<QDoubleSpinBox *>("marketMonitorIntervalSpin")->setValue(1.0);
  tab.findChild<QDoubleSpinBox *>("marketMonitorStaleSpin")->setValue(5.0);
  auto *start = tab.findChild<QPushButton *>("marketMonitorStartButton");
  auto *wssState = tab.findChild<QLabel *>("marketMonitorWssStateLabel");
  auto *httpState = tab.findChild<QLabel *>("marketMonitorHttpStateLabel");
  QVERIFY(start && wssState && httpState);

  start->click();
  QVERIFY(bte::test::waitUntil(
      [wssState, httpState] {
        return wssState->text().contains("stale") &&
               httpState->text().contains("stale");
      },
      std::chrono::milliseconds{8'000}));
  tab.stopMonitoring();
  qunsetenv("BTE_FAKE_MONITOR_MODE");
}

void MarketMonitorTabTest::stopsTrappedAndIgnoredTermChildrenWithinBound() {
#if defined(Q_OS_WIN)
  QSKIP("POSIX signals required");
#else
  QTemporaryDir tempDir;
  QVERIFY(tempDir.isValid());
  const auto script = tempDir.filePath("fake.py");
  const auto pidFile = tempDir.filePath("child.pid");
  QVERIFY(writeExecutableFile(script, fakeMonitorScript()));

  for (const auto *mode : {"trap_term", "ignore_term"}) {
    QFile::remove(pidFile);
    qputenv("BTE_FAKE_MONITOR_MODE", mode);
    qputenv("BTE_FAKE_MONITOR_PID_FILE", pidFile.toUtf8());
    pid_t childPid = -1;
    {
      bte::frontend::MarketMonitorTab tab{true};
      tab.setTerminationTimeoutMs(300);
      tab.setPythonExecutablePath(QStringLiteral(BTE_TEST_PYTHON_EXECUTABLE));
      tab.setScriptPath(script);
      tab.findChild<QLineEdit *>("marketMonitorSymbolsEdit")->setText("AAPL");
      auto *start = tab.findChild<QPushButton *>("marketMonitorStartButton");
      QVERIFY(start != nullptr);
      start->click();
      QVERIFY(bte::test::waitUntil([&pidFile] {
        QFile file{pidFile};
        return file.exists() && file.size() > 0;
      }));
      QFile file{pidFile};
      QVERIFY(file.open(QIODevice::ReadOnly));
      bool ok = false;
      childPid = static_cast<pid_t>(file.readAll().trimmed().toLongLong(&ok));
      QVERIFY(ok && childPid > 0);
      QVERIFY(tab.prepareForShutdown());
    }
    QVERIFY(::kill(childPid, 0) != 0);
  }
  qunsetenv("BTE_FAKE_MONITOR_MODE");
  qunsetenv("BTE_FAKE_MONITOR_PID_FILE");
#endif
}

} // namespace

QTEST_MAIN(MarketMonitorTabTest)

#include "UnitTest_MarketMonitorTab.moc"

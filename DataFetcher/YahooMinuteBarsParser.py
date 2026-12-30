"""Cross-platform parser, validation, protocol, and LRU dedup helpers for Yahoo bars."""
from __future__ import annotations

from collections import OrderedDict
from dataclasses import asdict, dataclass
from datetime import datetime, timezone
import inspect
import json
import math
import numbers
import re


_YAHOO_SOURCE = 'yahoo_yfinance_normalized_history_poll'
_CUSTOM_SOURCE = 'custom_history_poll'
_OHLCV = ('Open', 'High', 'Low', 'Close', 'Volume')
_MAX_ROWS = 2048
_MAX_REPLY = 512 * 1024
_SYMBOL_PATTERN = re.compile(r'[A-Za-z0-9^][A-Za-z0-9.^=_-]{0,31}')
_PROVIDER_SPEC_PATTERN = re.compile(r'(?!__main__:)(?:\w+\.)*\w+:\w+')
SUPPORTED_BAR_INTERVALS = ('1h', '1m')
_ALLOWED_GRANULARITIES = {
    '1m': ('1m',),
    '1h': ('1h', '60m'),
}
ALLOWED_ERROR_CODES = frozenset({
    'empty_provider_response',
    'invalid_snapshot',
    'conflicting_interval',
    'conflicting_symbol',
    'invalid_frame_shape',
    'timestamp_precision',
    'conflicting_duplicate_timestamps',
    'rate_limited',
    'symbol_not_found',
    'provider_timeout',
    'provider_http_error',
    'provider_error',
    'reply_too_large',
    'worker_capacity_exhausted',
    'worker_error',
})


@dataclass(frozen=True)
class Bar:
    symbol: str
    provider_timestamp: datetime
    observed_at: datetime
    open: float | None
    high: float | None
    low: float | None
    close: float | None
    volume: float | int | None
    source: str = _CUSTOM_SOURCE
    requested_interval: str = '1m'
    interval_provenance: str = 'unknown'
    interval_start: None = None
    interval_end: None = None
    status: str = 'unknown'
    symbol_identity: str = 'unknown'
    change: str = 'new'


class PollExhausted(Exception):
    """No symbol returned a valid snapshot within its retry budget this cycle."""


class _InvalidSnapshot(ValueError):
    pass


class _ProviderWorkerError(ValueError):
    """Sanitized closed-allowlist error code returned from a provider worker."""

    def __init__(self, code: str) -> None:
        self.code = validate_error_code(code)
        super().__init__(self.code)


def validate_bar_interval(bar_interval: str) -> str:
    if not isinstance(bar_interval, str) or bar_interval not in SUPPORTED_BAR_INTERVALS:
        raise ValueError('bar_interval must be 1h or 1m')
    return bar_interval


def validate_error_code(code: str) -> str:
    if isinstance(code, str) and code in ALLOWED_ERROR_CODES:
        return code
    return 'worker_error'


def classify_provider_error(error: BaseException) -> str:
    """Map an arbitrary exception to a closed allowlist code with no raw text."""
    if isinstance(error, _InvalidSnapshot):
        message = str(error)
        if 'interval' in message:
            return 'conflicting_interval'
        if 'symbol' in message:
            return 'conflicting_symbol'
        if 'shape' in message:
            return 'invalid_frame_shape'
        if 'precision' in message:
            return 'timestamp_precision'
        if 'duplicate' in message:
            return 'conflicting_duplicate_timestamps'
        return 'invalid_snapshot'
    if isinstance(error, TimeoutError):
        return 'provider_timeout'
    name = type(error).__name__.lower()
    message = str(error).lower()
    if 'ratelimit' in name or '429' in message or 'too many requests' in message:
        return 'rate_limited'
    if (
        'delisted' in message
        or 'no price data found' in message
        or 'no data found' in message
        or 'no timezone found' in message
        or 'not found' in message
        or '404' in message
    ):
        return 'symbol_not_found'
    if 'empty' in message:
        return 'empty_provider_response'
    if 'http' in name or 'connection' in name or 'timeout' in name:
        return 'provider_http_error'
    return 'provider_error'


def _check_interval(value, expected: str = '1m') -> None:
    expected = validate_bar_interval(expected)
    if value is not None and (
        not isinstance(value, str) or value not in _ALLOWED_GRANULARITIES[expected]
    ):
        raise _InvalidSnapshot('conflicting interval metadata')


def _number(value, *, volume: bool = False):
    if isinstance(value, bool) or not isinstance(value, numbers.Real):
        return None
    try:
        number = float(value)
    except (OverflowError, ValueError):
        return None
    if not math.isfinite(number) or (number < 0 if volume else number <= 0):
        return None
    return int(value) if volume and isinstance(value, numbers.Integral) else number


def _same_cells(left, right) -> bool:
    import pandas as pd

    for a, b in zip(left, right, strict=True):
        if not pd.api.types.is_scalar(a) or not pd.api.types.is_scalar(b):
            return False
        missing_a, missing_b = pd.isna(a), pd.isna(b)
        if missing_a or missing_b:
            if missing_a != missing_b:
                return False
        elif (pd.api.types.is_bool(a) != pd.api.types.is_bool(b)) or a != b:
            return False
    return True


def _bars(
    frame,
    symbol: str,
    observed: datetime,
    *,
    requested_interval: str = '1m',
) -> list[Bar]:
    import pandas as pd

    requested_interval = validate_bar_interval(requested_interval)
    if not isinstance(frame, pd.DataFrame):
        raise _InvalidSnapshot('invalid provider response')
    if len(frame) > _MAX_ROWS or frame.columns.has_duplicates:
        raise _InvalidSnapshot('invalid provider frame shape')
    _check_interval(frame.attrs.get('dataGranularity'), requested_interval)
    normalized = frame.attrs.get('source') == _YAHOO_SOURCE
    provider_symbol = frame.attrs.get('provider_symbol')
    if normalized and provider_symbol is not None and (
        not isinstance(provider_symbol, str)
        or not provider_symbol.isascii()
        or provider_symbol.upper() != symbol.upper()
    ):
        raise _InvalidSnapshot('conflicting symbol metadata')
    by_timestamp = {}
    projected = frame.reindex(columns=_OHLCV)
    for timestamp, *values in projected.itertuples(index=True, name=None):
        if (
            not isinstance(timestamp, datetime)
            or timestamp.tzinfo is None
            or timestamp.utcoffset() is None
            or pd.isna(timestamp)
        ):
            continue
        timestamp = timestamp.astimezone(timezone.utc)
        if getattr(timestamp, 'nanosecond', 0):
            raise _InvalidSnapshot('timestamp exceeds supported precision')
        if timestamp in by_timestamp:
            if not _same_cells(by_timestamp[timestamp], values):
                raise _InvalidSnapshot('conflicting duplicate timestamps')
            continue
        by_timestamp[timestamp] = values
    bars: list[Bar] = []
    for timestamp, (raw_o, raw_h, raw_l, raw_c, raw_volume) in sorted(by_timestamp.items()):
        o, h, l, c = _number(raw_o), _number(raw_h), _number(raw_l), _number(raw_c)
        volume = _number(raw_volume, volume=True)
        if (
            (h is not None and any(v is not None and h < v for v in (o, l, c)))
            or (l is not None and any(v is not None and l > v for v in (o, h, c)))
        ):
            o = h = l = c = None
        # yfinance 1.8.0 fills missing volumes with zero. Its returned frame
        # alone cannot distinguish a genuine zero from an imputed one.
        if normalized and volume == 0:
            volume = None
        bars.append(
            Bar(
                symbol,
                timestamp,
                observed,
                o,
                h,
                l,
                c,
                volume,
                source=_YAHOO_SOURCE if normalized else _CUSTOM_SOURCE,
                requested_interval=requested_interval,
                symbol_identity='matched' if normalized and provider_symbol is not None else 'unknown',
            )
        )
    return bars


def _bar_values(bar: Bar):
    return bar.open, bar.high, bar.low, bar.close, bar.volume


def _encode_error_reply(error_code: str) -> bytes:
    return json.dumps({'error': validate_error_code(error_code)}, allow_nan=False).encode('ascii')


def _encode_reply(
    observed: datetime,
    bars: list[Bar],
    *,
    normalized: bool,
    symbol_identity: str,
    requested_interval: str = '1m',
) -> bytes:
    requested_interval = validate_bar_interval(requested_interval)
    return json.dumps(
        {
            'observed': observed.isoformat(),
            'normalized': normalized,
            'symbol_identity': symbol_identity,
            'requested_interval': requested_interval,
            'rows': [[bar.provider_timestamp.isoformat(), *_bar_values(bar)] for bar in bars],
        },
        allow_nan=False,
    ).encode('ascii')


def _decode_reply(
    reply: bytes | bytearray,
    symbol: str,
    *,
    expected_interval: str = '1m',
) -> tuple[datetime, list[Bar]]:
    expected_interval = validate_bar_interval(expected_interval)
    packet = json.loads(reply)
    if not isinstance(packet, dict):
        raise ValueError('invalid provider reply')
    if set(packet.keys()) == {'error'}:
        code = packet['error']
        if isinstance(code, str) and code in ALLOWED_ERROR_CODES:
            raise _ProviderWorkerError(code)
        raise ValueError('invalid provider reply')
    packet_interval = packet.get('requested_interval', '1m')
    if not isinstance(packet_interval, str) or packet_interval != expected_interval:
        raise ValueError('invalid provider reply')
    observed = datetime.fromisoformat(packet['observed'])
    if type(packet['normalized']) is not bool or observed.tzinfo != timezone.utc:
        raise ValueError('invalid provider reply')
    source = _YAHOO_SOURCE if packet['normalized'] else _CUSTOM_SOURCE
    identity = packet['symbol_identity']
    if identity not in ('unknown', 'matched') or (not packet['normalized'] and identity != 'unknown'):
        raise ValueError('invalid provider reply')
    rows = packet['rows']
    if not isinstance(rows, list) or len(rows) > _MAX_ROWS:
        raise ValueError('invalid provider reply')
    bars: list[Bar] = []
    for stamp, *values in rows:
        timestamp = datetime.fromisoformat(stamp)
        if (
            timestamp.tzinfo != timezone.utc
            or len(values) != 5
            or (bars and bars[-1].provider_timestamp >= timestamp)
            or any(
                value is not None and _number(value, volume=i == 4) is None
                for i, value in enumerate(values)
            )
        ):
            raise ValueError('invalid provider reply')
        o, h, l, c, volume = values
        bars.append(
            Bar(
                symbol,
                timestamp,
                observed,
                o,
                h,
                l,
                c,
                volume,
                source=source,
                requested_interval=expected_interval,
                symbol_identity=identity,
            )
        )
    return observed, bars


def _json(item) -> bytes:
    if isinstance(item, Bar):
        item = asdict(item)
    return (json.dumps(item, default=lambda value: value.isoformat()) + '\n').encode('utf-8')


def validate_symbols(symbols) -> tuple[str, ...]:
    if isinstance(symbols, str):
        raise ValueError('invalid or duplicate symbols')
    validated = tuple(symbols)
    if (
        not validated
        or any(
            not isinstance(symbol, str) or not _SYMBOL_PATTERN.fullmatch(symbol)
            for symbol in validated
        )
        or len({symbol.upper() for symbol in validated}) != len(validated)
    ):
        raise ValueError('invalid or duplicate symbols')
    return validated


def validate_provider_spec(provider, *, default_provider=None) -> str:
    if provider is None or (default_provider is not None and provider is default_provider):
        return ''
    if inspect.isfunction(provider) and provider.__qualname__ == provider.__name__:
        provider = f'{provider.__module__}:{provider.__name__}'
    if isinstance(provider, str) and _PROVIDER_SPEC_PATTERN.fullmatch(provider):
        return provider
    raise ValueError('provider must be an importable module-level function or module:function')


def validate_monitor_parameters(
    symbols,
    *,
    interval: float = 60.0,
    timeout: float = 10.0,
    max_retries: int = 2,
    cache_size: int = 10000,
) -> tuple[tuple[str, ...], float, float]:
    validated_symbols = validate_symbols(symbols)
    validated_interval = _number(interval)
    validated_timeout = _number(timeout)
    if validated_interval is None or validated_timeout is None:
        raise ValueError('interval and timeout must be positive finite numbers')
    if (
        isinstance(max_retries, bool)
        or not isinstance(max_retries, int)
        or max_retries < 0
        or isinstance(cache_size, bool)
        or not isinstance(cache_size, int)
        or cache_size < 1
    ):
        raise ValueError('invalid retry or cache limit')
    return validated_symbols, validated_interval, validated_timeout


class BarDeduplicationCache:
    """Bounded LRU cache classifying each bar as new, revised, or unchanged."""

    def __init__(self, max_size: int = 10000) -> None:
        if isinstance(max_size, bool) or not isinstance(max_size, int) or max_size < 1:
            raise ValueError('invalid retry or cache limit')
        self._max_size = max_size
        self._entries: OrderedDict[tuple[str, datetime], tuple] = OrderedDict()

    def classify(self, symbol: str, bar: Bar) -> str | None:
        key = (symbol, bar.provider_timestamp)
        values = (*_bar_values(bar), bar.source, bar.symbol_identity, bar.requested_interval)
        previous = self._entries.get(key)
        if previous == values:
            self._entries.move_to_end(key)
            return None
        self._entries[key] = values
        self._entries.move_to_end(key)
        if len(self._entries) > self._max_size:
            self._entries.popitem(last=False)
        return 'revised' if previous is not None else 'new'

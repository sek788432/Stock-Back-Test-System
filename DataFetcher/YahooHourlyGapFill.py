"""Conservatively aggregate complete Yahoo minute observations into UTC hours."""
from __future__ import annotations

from contextlib import contextmanager
from contextvars import ContextVar
from pathlib import Path

import numpy as np
import pandas as pd

_COLUMNS = ['symbol', 'ts', 'open', 'high', 'low', 'close', 'volume']
_update_connection = ContextVar('hourly_update_connection', default=None)


def _connect(db_path, *, read_only=False):
    import duckdb

    current = _update_connection.get()
    if current is not None and current[0] == Path(db_path).resolve():
        return current[1].cursor()
    return duckdb.connect(db_path, read_only=read_only)


@contextmanager
def _update_session(db_path):
    import duckdb

    resolved = Path(db_path).resolve()
    connection = duckdb.connect(db_path)
    token = _update_connection.set((resolved, connection))
    try:
        yield
    finally:
        _update_connection.reset(token)
        connection.close()


def aggregate_complete_hours(frame: pd.DataFrame, symbol: str, observed_at: pd.Timestamp) -> pd.DataFrame:
    """Return only fully observed closed hours, without inventing missing minutes."""
    if not isinstance(symbol, str) or not symbol:
        raise ValueError('symbol must be non-empty')
    if not isinstance(frame, pd.DataFrame) or not isinstance(frame.index, pd.DatetimeIndex):
        raise ValueError('minute data must have a DatetimeIndex')
    if frame.index.tz is None or pd.Timestamp(observed_at).tzinfo is None:
        raise ValueError('minute timestamps and observation time must be timezone aware')
    required = ['Open', 'High', 'Low', 'Close', 'Volume']
    if any(column not in frame.columns for column in required):
        raise ValueError('minute data must contain OHLCV columns')
    data = frame.loc[:, required].copy()
    data.index = data.index.tz_convert('UTC')
    for column in required:
        data[column] = pd.to_numeric(data[column], errors='coerce')
    data = data.sort_index(kind='stable')
    rows = []
    cutoff = pd.Timestamp(observed_at).tz_convert('UTC')
    for hour, group in data.groupby(data.index.floor('h'), sort=True):
        if hour + pd.Timedelta(hours=1) > cutoff:
            continue
        expected = pd.date_range(hour, periods=60, freq='min')
        if not group.index.equals(expected):
            continue
        values = group.to_numpy(dtype='float64')
        if not np.isfinite(values).all() or (values <= 0).any():
            continue
        if ((group['High'] < group[['Open', 'Low', 'Close']].max(axis=1)).any()
                or (group['Low'] > group[['Open', 'High', 'Close']].min(axis=1)).any()):
            continue
        rows.append((symbol, hour, group['Open'].iloc[0], group['High'].max(),
                     group['Low'].min(), group['Close'].iloc[-1], group['Volume'].sum()))
    return pd.DataFrame(rows, columns=_COLUMNS)


def insert_missing_hours(frame: pd.DataFrame, db_path: str) -> int:
    """Insert validated Yahoo hours only where neither provider already has a bar."""
    from .MarketDataStore import ensureHourlyBarsTable

    if frame.empty:
        return 0
    if any(column not in frame.columns for column in _COLUMNS):
        raise ValueError('hourly data must contain symbol, timestamp, and OHLCV')
    data = frame.loc[:, _COLUMNS].copy()
    if data['symbol'].isna().any() or not data['symbol'].map(lambda s: isinstance(s, str) and bool(s)).all():
        raise ValueError('symbol must be non-empty')
    data['ts'] = pd.to_datetime(data['ts'], utc=True, errors='raise')
    if data['ts'].isna().any() or (data['ts'] != data['ts'].dt.floor('h')).any():
        raise ValueError('timestamps must identify UTC hours')
    if data.duplicated(['symbol', 'ts']).any():
        raise ValueError('duplicate hourly timestamps')
    for column in _COLUMNS[2:]:
        data[column] = pd.to_numeric(data[column], errors='coerce')
    values = data[_COLUMNS[2:]].to_numpy(dtype='float64')
    if not np.isfinite(values).all() or (values <= 0).any():
        raise ValueError('invalid or unknown OHLCV values')
    if ((data['high'] < data[['open', 'low', 'close']].max(axis=1)).any()
            or (data['low'] > data[['open', 'high', 'close']].min(axis=1)).any()):
        raise ValueError('invalid OHLC range')
    connection = _connect(db_path)
    try:
        ensureHourlyBarsTable(connection)
        connection.register('incomingGapHours', data)
        connection.execute('BEGIN TRANSACTION')
        try:
            inserted = connection.execute('''
                INSERT INTO hourlyBars
                    (symbol, ts, open, high, low, close, volume, source, schemaName,
                     session, adjustmentBasis, ingestedAt)
                SELECT i.symbol, i.ts, i.open, i.high, i.low, i.close, i.volume,
                       'yahoo', 'ohlcv-1h', 'all', 'unknown', current_timestamp
                FROM incomingGapHours i
                WHERE NOT EXISTS (
                    SELECT 1 FROM hourlyBars h
                    WHERE h.symbol = i.symbol AND h.ts = i.ts
                      AND h.schemaName = 'ohlcv-1h' AND h.session = 'all'
                      AND h.source IN ('databento', 'yahoo')
                )
                RETURNING symbol
            ''').fetchall()
            connection.execute('COMMIT')
            return len(inserted)
        except Exception:
            connection.execute('ROLLBACK')
            raise
    finally:
        connection.close()


def load_resume_positions(db_path: str) -> dict[str, pd.Timestamp]:
    """Find the first hour after each stored aligned bar without modifying the store."""
    connection = _connect(db_path, read_only=True)
    try:
        columns = {row[1] for row in connection.execute("PRAGMA table_info('hourlyBars')").fetchall()}
        identity_columns = {'session', 'adjustmentBasis'} & columns
        if identity_columns and identity_columns != {'session', 'adjustmentBasis'}:
            raise ValueError('incomplete data identity columns')
        identity_filter = ("session = 'all' AND source IN ('databento', 'yahoo')"
                           if identity_columns else "source = 'databento'")
        rows = connection.execute(f"""
            SELECT symbol, MAX(ts) FROM hourlyBars
            WHERE schemaName = 'ohlcv-1h' AND {identity_filter}
              AND date_trunc('hour', ts) = ts
            GROUP BY symbol
        """).fetchall()
        return {symbol: pd.Timestamp(timestamp).tz_convert('UTC') + pd.Timedelta('1h')
                for symbol, timestamp in rows}
    finally:
        connection.close()


def plan_missing_windows(start, end, known_timestamps):
    """Return half-open absent UTC-hour windows; an absence is not proof of trading."""
    start, end = pd.Timestamp(start), pd.Timestamp(end)
    if start.tzinfo is None or end.tzinfo is None:
        raise ValueError('window timestamps must be timezone aware')
    start, end = start.tz_convert('UTC'), end.tz_convert('UTC')
    if end < start:
        raise ValueError('window end precedes start')
    start, end = start.ceil('h'), end.floor('h')
    if end <= start:
        return []
    known = set()
    for raw in known_timestamps:
        timestamp = pd.Timestamp(raw)
        if timestamp.tzinfo is None:
            raise ValueError('known timestamps must be timezone aware')
        timestamp = timestamp.tz_convert('UTC')
        if start <= timestamp < end and timestamp == timestamp.floor('h'):
            known.add(timestamp)
    windows = []
    cursor = start
    hour = pd.Timedelta('1h')
    for timestamp in sorted(known):
        if timestamp > cursor:
            windows.append((cursor, timestamp))
        cursor = timestamp + hour
    if cursor < end:
        windows.append((cursor, end))
    return windows


def _load_known_hours(db_path: str, symbol: str, start: pd.Timestamp, end: pd.Timestamp):
    connection = _connect(db_path, read_only=True)
    try:
        columns = {row[1] for row in connection.execute("PRAGMA table_info('hourlyBars')").fetchall()}
        identity_columns = {'session', 'adjustmentBasis'} & columns
        if identity_columns and identity_columns != {'session', 'adjustmentBasis'}:
            raise ValueError('incomplete data identity columns')
        identity_filter = ("session = 'all' AND source IN ('databento', 'yahoo')"
                           if identity_columns else "source = 'databento'")
        return [pd.Timestamp(row[0]).tz_convert('UTC') for row in connection.execute(f"""
            SELECT ts FROM hourlyBars
            WHERE symbol = ? AND schemaName = 'ohlcv-1h' AND {identity_filter}
              AND ts >= ? AND ts < ? AND date_trunc('hour', ts) = ts
            ORDER BY ts
        """, [symbol, start.to_pydatetime(), end.to_pydatetime()]).fetchall()]
    finally:
        connection.close()


from dataclasses import dataclass


@dataclass(frozen=True)
class SyncWindowResult:
    inserted: int
    unresolved: tuple[tuple[pd.Timestamp, pd.Timestamp], ...]


def sync_window(db_path: str, symbol: str, start, end, provider, *, retry_after=None,
                retry_unverified=True) -> SyncWindowResult:
    """Fetch absent closed-hour windows; failures remain explicitly unresolved."""
    start, end = pd.Timestamp(start), pd.Timestamp(end)
    if not callable(provider) or not isinstance(symbol, str) or not symbol:
        raise ValueError('a symbol and provider are required')
    if start.tzinfo is None or end.tzinfo is None or end < start:
        raise ValueError('invalid time window')
    start, end = start.tz_convert('UTC'), end.tz_convert('UTC')
    end = min(end, pd.Timestamp.now(tz='UTC').floor('h'))
    if end <= start:
        return SyncWindowResult(0, ())
    known = _load_known_hours(db_path, symbol, start, end)
    deferred = []
    if retry_after is not None:
        retry_after = pd.Timedelta(retry_after)
        if retry_after <= pd.Timedelta(0):
            raise ValueError('retry delay must be positive')
        deferred = _load_recent_attempts(db_path, symbol, start, end, retry_after, retry_unverified)
    inserted = 0
    windows = []
    for begin, finish in plan_missing_windows(start, end, [*known, *deferred]):
        while begin < finish:
            chunk_end = min(finish, begin + pd.Timedelta(days=7))
            windows.append((begin, chunk_end))
            begin = chunk_end
    for begin, finish in windows:
        _record_unresolved_hours(db_path, symbol, begin, finish, 'pending')
        try:
            frame = provider(symbol, begin, finish)
            if not isinstance(frame, pd.DataFrame) or not isinstance(frame.index, pd.DatetimeIndex) or frame.index.tz is None:
                _record_unresolved_hours(db_path, symbol, begin, finish, 'unverified')
                continue
            times = frame.index.tz_convert('UTC')
            frame = frame.loc[(times >= begin) & (times < finish)]
            bars = aggregate_complete_hours(frame, symbol, finish)
        except Exception:
            _record_unresolved_hours(db_path, symbol, begin, finish, 'provider_error')
            continue
        if not bars.empty:
            inserted += insert_missing_hours(bars, db_path)
        _record_unresolved_hours(db_path, symbol, begin, finish, 'unverified')
    known = _load_known_hours(db_path, symbol, start, end)
    return SyncWindowResult(inserted, tuple(plan_missing_windows(start, end, known)))


def _record_unresolved_hours(db_path: str, symbol: str, start: pd.Timestamp,
                             end: pd.Timestamp, reason: str) -> None:
    if reason not in {'pending', 'unverified', 'provider_error'}:
        raise ValueError('invalid unresolved reason')
    connection = _connect(db_path)
    try:
        columns = {row[1] for row in connection.execute("PRAGMA table_info('hourlyBars')").fetchall()}
        identity_columns = {'session', 'adjustmentBasis'} & columns
        if identity_columns and identity_columns != {'session', 'adjustmentBasis'}:
            raise ValueError('incomplete data identity columns')
        identity_filter = ("h.session = 'all' AND h.source IN ('databento', 'yahoo')"
                           if identity_columns else "h.source = 'databento'")
        connection.execute('BEGIN TRANSACTION')
        try:
            connection.execute("""CREATE TABLE IF NOT EXISTS yahooUnresolvedHours (
                symbol VARCHAR NOT NULL, ts TIMESTAMPTZ NOT NULL, reason VARCHAR NOT NULL,
                checkedAt TIMESTAMPTZ NOT NULL, PRIMARY KEY(symbol, ts))""")
            connection.execute("""INSERT INTO yahooUnresolvedHours
                SELECT ?, t.ts, ?, current_timestamp
                FROM generate_series(?::TIMESTAMPTZ, ?::TIMESTAMPTZ - INTERVAL 1 HOUR, INTERVAL 1 HOUR) t(ts)
                ON CONFLICT (symbol, ts) DO UPDATE SET reason = excluded.reason, checkedAt = excluded.checkedAt
                """, [symbol, reason, start.to_pydatetime(), end.to_pydatetime()])
            connection.execute(f"""DELETE FROM yahooUnresolvedHours AS u
                WHERE u.symbol = ? AND u.ts >= ? AND u.ts < ? AND EXISTS (
                    SELECT 1 FROM hourlyBars h WHERE h.symbol = u.symbol AND h.ts = u.ts
                      AND h.schemaName = 'ohlcv-1h' AND {identity_filter})
                """, [symbol, start.to_pydatetime(), end.to_pydatetime()])
            connection.execute('COMMIT')
        except Exception:
            connection.execute('ROLLBACK')
            raise
    finally:
        connection.close()


@dataclass(frozen=True)
class SymbolUpdateResult:
    symbol: str
    inserted: int
    unresolved: tuple[tuple[pd.Timestamp, pd.Timestamp], ...]
    historical_unverified: tuple[pd.Timestamp, pd.Timestamp]
    outside_recent_window: tuple[pd.Timestamp, pd.Timestamp] | None


def run_incremental_update(db_path: str, now, provider, on_result=None, on_tail_complete=None) -> list[SymbolUpdateResult]:
    """Update existing Databento symbols in a bounded recent window, retaining uncertainty."""
    import duckdb

    now = pd.Timestamp(now)
    if now.tzinfo is None or not callable(provider):
        raise ValueError('a timezone-aware current time and provider are required')
    end = now.tz_convert('UTC').floor('h')
    recent_start = end - pd.Timedelta(days=29)
    connection = duckdb.connect(db_path, read_only=True)
    try:
        rows = connection.execute("""
            SELECT symbol, MIN(ts), MAX(ts) FROM hourlyBars
            WHERE source = 'databento' AND schemaName = 'ohlcv-1h'
            GROUP BY symbol ORDER BY symbol
        """).fetchall()
    finally:
        connection.close()
    if not rows:
        return []
    tail_start = end - pd.Timedelta(hours=2)
    tail_inserted = {}
    with _update_session(db_path):
        _record_historical_coverage(db_path, rows, recent_start)
        historical = _load_historical_coverage(db_path)
        for symbol, earliest, _ in rows:
            start = max(pd.Timestamp(earliest).tz_convert('UTC').ceil('h'), tail_start)
            tail_inserted[symbol] = sync_window(db_path, symbol, min(start, end), end, provider,
                                                retry_after=pd.Timedelta(hours=1)).inserted
    if on_tail_complete is not None:
        on_tail_complete(sum(tail_inserted.values()))
    results = []
    with _update_session(db_path):
        for symbol, earliest, _ in rows:
            start = max(pd.Timestamp(earliest).tz_convert('UTC').ceil('h'), recent_start)
            history_end = min(end, tail_start)
            result = sync_window(db_path, symbol, min(start, history_end), history_end, provider,
                                 retry_after=pd.Timedelta(hours=6), retry_unverified=False)
            first, last, cutoff = historical[symbol]
            after_last = last + pd.Timedelta(hours=1)
            outside = (after_last, cutoff) if after_last < cutoff else None
            summary = SymbolUpdateResult(symbol, tail_inserted[symbol] + result.inserted,
                                         _load_all_unresolved(db_path, symbol),
                                         (first, after_last), outside)
            results.append(summary)
            if on_result is not None:
                on_result(summary)
    return results


def _record_historical_coverage(db_path: str, rows, recent_start: pd.Timestamp) -> None:
    """Remember old coverage as unverified; existing timestamps do not prove completeness."""
    connection = _connect(db_path)
    try:
        connection.execute('BEGIN TRANSACTION')
        try:
            connection.execute("""CREATE TABLE IF NOT EXISTS yahooHistoricalCoverage (
                symbol VARCHAR PRIMARY KEY, firstStored TIMESTAMPTZ NOT NULL,
                lastStored TIMESTAMPTZ NOT NULL, recentWindowStart TIMESTAMPTZ NOT NULL,
                status VARCHAR NOT NULL, recordedAt TIMESTAMPTZ NOT NULL)""")
            connection.executemany("""INSERT INTO yahooHistoricalCoverage VALUES (?, ?, ?, ?, 'unverified', current_timestamp)
                ON CONFLICT (symbol) DO NOTHING""",
                [(symbol, first, last, recent_start.to_pydatetime()) for symbol, first, last in rows])
            connection.execute('COMMIT')
        except Exception:
            connection.execute('ROLLBACK')
            raise
    finally:
        connection.close()


def _load_recent_attempts(db_path: str, symbol: str, start: pd.Timestamp,
                          end: pd.Timestamp, retry_after: pd.Timedelta, retry_unverified: bool):
    connection = _connect(db_path, read_only=True)
    try:
        exists = connection.execute("""SELECT count(*) FROM information_schema.tables
            WHERE table_schema = 'main' AND table_name = 'yahooUnresolvedHours'""").fetchone()[0]
        if not exists:
            return []
        cutoff = pd.Timestamp.now(tz='UTC') - retry_after
        unverified_cutoff = (cutoff if retry_unverified else
                             pd.Timestamp.now(tz='UTC') - pd.Timedelta(days=7))
        return [pd.Timestamp(row[0]).tz_convert('UTC') for row in connection.execute("""
            SELECT ts FROM yahooUnresolvedHours WHERE symbol = ? AND ts >= ? AND ts < ?
              AND ((reason = 'provider_error' AND checkedAt > ?)
                OR (reason = 'unverified' AND checkedAt > ?)) ORDER BY ts
        """, [symbol, start.to_pydatetime(), end.to_pydatetime(), cutoff.to_pydatetime(),
              unverified_cutoff.to_pydatetime()]).fetchall()]
    finally:
        connection.close()


def _load_historical_coverage(db_path: str):
    connection = _connect(db_path, read_only=True)
    try:
        rows = connection.execute("SELECT symbol, firstStored, lastStored, recentWindowStart FROM yahooHistoricalCoverage").fetchall()
        return {symbol: tuple(pd.Timestamp(value).tz_convert('UTC') for value in (first, last, cutoff))
                for symbol, first, last, cutoff in rows}
    finally:
        connection.close()


def _load_all_unresolved(db_path: str, symbol: str):
    connection = _connect(db_path, read_only=True)
    try:
        exists = connection.execute("""SELECT count(*) FROM information_schema.tables
            WHERE table_schema = 'main' AND table_name = 'yahooUnresolvedHours'""").fetchone()[0]
        if not exists:
            return ()
        columns = {row[1] for row in connection.execute("PRAGMA table_info('hourlyBars')").fetchall()}
        identity_columns = {'session', 'adjustmentBasis'} & columns
        if identity_columns and identity_columns != {'session', 'adjustmentBasis'}:
            raise ValueError('incomplete data identity columns')
        identity_filter = ("h.session = 'all' AND h.source IN ('databento', 'yahoo')"
                           if identity_columns else "h.source = 'databento'")
        rows = connection.execute(f"""SELECT u.ts FROM yahooUnresolvedHours u
            WHERE u.symbol = ? AND NOT EXISTS (SELECT 1 FROM hourlyBars h
                WHERE h.symbol = u.symbol AND h.ts = u.ts
                  AND h.schemaName = 'ohlcv-1h' AND {identity_filter}) ORDER BY u.ts""", [symbol]).fetchall()
        hours = [pd.Timestamp(row[0]).tz_convert('UTC') for row in rows]
        if not hours:
            return ()
        duration = pd.Timedelta(hours=1)
        start = previous = hours[0]
        ranges = []
        for current in hours[1:]:
            if current != previous + duration:
                ranges.append((start, previous + duration))
                start = current
            previous = current
        ranges.append((start, previous + duration))
        return tuple(ranges)
    finally:
        connection.close()

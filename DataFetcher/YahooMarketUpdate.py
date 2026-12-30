"""Provider adapter for hourly research updates; never called by import alone."""
from __future__ import annotations

from collections.abc import Mapping

import pandas as pd


def fetch_yahoo_minutes(symbol: str, start: pd.Timestamp, end: pd.Timestamp) -> pd.DataFrame:
    import yfinance as yf

    if not isinstance(symbol, str) or not symbol:
        raise ValueError('symbol is required')
    start, end = pd.Timestamp(start), pd.Timestamp(end)
    if start.tzinfo is None or end.tzinfo is None or end <= start:
        raise ValueError('invalid provider request window')
    yf.config.debug.hide_exceptions = False
    ticker = yf.Ticker(symbol)
    frame = ticker.history(
        start=start.to_pydatetime(), end=end.to_pydatetime(), interval='1m',
        prepost=True, auto_adjust=False, back_adjust=False, repair=False,
        actions=False, rounding=False, timeout=20,
    )
    if not isinstance(frame, pd.DataFrame):
        raise ValueError('invalid provider response')
    if frame.empty:
        return frame
    metadata = ticker.history_metadata
    if not isinstance(metadata, Mapping) or str(metadata.get('symbol', '')).upper() != symbol.upper():
        raise ValueError('provider symbol identity unavailable or mismatched')
    if metadata.get('dataGranularity') != '1m':
        raise ValueError('provider interval identity unavailable or mismatched')
    return frame


class RateLimitGuard:
    """Pace requests and stop a cycle after Yahoo explicitly reports rate limiting."""

    def __init__(self, provider, minimum_interval=0.2):
        import math
        if not callable(provider) or not math.isfinite(minimum_interval) or minimum_interval < 0:
            raise ValueError('invalid provider pacing')
        self._provider = provider
        self._minimum_interval = minimum_interval
        self._last_request = None
        self._limited = False

    def __call__(self, symbol, start, end):
        import time
        from yfinance.exceptions import YFRateLimitError

        if self._limited:
            raise RuntimeError('provider rate limit reached')
        if self._last_request is not None:
            delay = self._minimum_interval - (time.monotonic() - self._last_request)
            if delay > 0:
                time.sleep(delay)
        self._last_request = time.monotonic()
        try:
            return self._provider(symbol, start, end)
        except YFRateLimitError:
            self._limited = True
            raise


def _snapshot_symbols(db_path: str) -> list[str]:
    import duckdb
    connection = duckdb.connect(db_path, read_only=True)
    try:
        return [row[0] for row in connection.execute("""
            SELECT DISTINCT symbol FROM hourlyBars
            WHERE source = 'databento' AND schemaName = 'ohlcv-1h' ORDER BY symbol
        """).fetchall()]
    finally:
        connection.close()


def _build_snapshot(db_path, store, builder, symbols):
    import re
    import subprocess
    import tempfile
    from pathlib import Path
    from .MixedSnapshotExport import export_mixed_snapshot_input

    store, builder = Path(store), Path(builder)
    if not builder.is_file():
        raise ValueError('snapshot builder unavailable')
    store.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='.mixed-source-', dir=store) as temporary:
        source = Path(temporary) / 'source'
        export_mixed_snapshot_input(db_path, source, symbols)
        cached = _cached_snapshot(store, source / 'SourceManifest.btesource', symbols)
        if cached is not None:
            return cached
        empty_hash = 'e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855'
        process = subprocess.Popen(
            [str(builder), '--profile', 'mixedAlignedHourly', '--rows-per-segment', '4096', str(source), str(store),
             empty_hash, empty_hash, *symbols],
            stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
        )
        job = None
        try:
            job = _windows_builder_job(process)
            stdout, _ = process.communicate(timeout=1800)
            snapshot_id = stdout.strip()
            if process.returncode != 0 or not re.fullmatch(r'[0-9a-f]{64}', snapshot_id):
                raise RuntimeError('snapshot builder failed')
            if not (store / 'Snapshots' / snapshot_id / 'Manifest.btesnapshot').is_file():
                raise RuntimeError('snapshot builder did not publish a manifest')
            return snapshot_id
        finally:
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()
            if job is not None:
                job()


def _windows_builder_job(process):
    """Ensure a forcibly terminated updater cannot leave its builder running on Windows."""
    import os
    if os.name != 'nt':
        return None
    import ctypes
    from ctypes import wintypes

    class BasicLimits(ctypes.Structure):
        _fields_ = [('process_time', ctypes.c_longlong), ('job_time', ctypes.c_longlong),
                    ('flags', wintypes.DWORD), ('min_working_set', ctypes.c_size_t),
                    ('max_working_set', ctypes.c_size_t), ('active_processes', wintypes.DWORD),
                    ('affinity', ctypes.c_size_t), ('priority', wintypes.DWORD),
                    ('scheduling', wintypes.DWORD)]

    class IoCounters(ctypes.Structure):
        _fields_ = [(name, ctypes.c_ulonglong) for name in
                    ('read_ops', 'write_ops', 'other_ops', 'read_bytes', 'write_bytes', 'other_bytes')]

    class ExtendedLimits(ctypes.Structure):
        _fields_ = [('basic', BasicLimits), ('io', IoCounters),
                    ('process_memory', ctypes.c_size_t), ('job_memory', ctypes.c_size_t),
                    ('peak_process_memory', ctypes.c_size_t), ('peak_job_memory', ctypes.c_size_t)]

    kernel = ctypes.WinDLL('kernel32', use_last_error=True)
    kernel.CreateJobObjectW.argtypes = [ctypes.c_void_p, wintypes.LPCWSTR]
    kernel.CreateJobObjectW.restype = wintypes.HANDLE
    kernel.SetInformationJobObject.argtypes = [wintypes.HANDLE, ctypes.c_int, ctypes.c_void_p, wintypes.DWORD]
    kernel.SetInformationJobObject.restype = wintypes.BOOL
    kernel.AssignProcessToJobObject.argtypes = [wintypes.HANDLE, wintypes.HANDLE]
    kernel.AssignProcessToJobObject.restype = wintypes.BOOL
    kernel.CloseHandle.argtypes = [wintypes.HANDLE]
    kernel.CloseHandle.restype = wintypes.BOOL
    handle = kernel.CreateJobObjectW(None, None)
    if not handle:
        raise ctypes.WinError(ctypes.get_last_error())
    limits = ExtendedLimits()
    limits.basic.flags = 0x2000  # JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
    if (not kernel.SetInformationJobObject(handle, 9, ctypes.byref(limits), ctypes.sizeof(limits))
            or not kernel.AssignProcessToJobObject(handle, int(process._handle))):
        error = ctypes.get_last_error()
        kernel.CloseHandle(handle)
        if process.poll() is not None:
            return None
        raise ctypes.WinError(error)
    return lambda: kernel.CloseHandle(handle)


def _cached_snapshot(store, source_manifest, symbols):
    import hashlib
    import re
    from pathlib import Path

    store = Path(store)
    try:
        snapshot_id = (store / 'CurrentMixedSnapshot').read_text(encoding='ascii').strip()
        if not re.fullmatch(r'[0-9a-f]{64}', snapshot_id):
            return None
        manifest = (store / 'Snapshots' / snapshot_id / 'Manifest.btesnapshot').read_bytes()
        if hashlib.sha256(manifest).hexdigest() != snapshot_id:
            return None
        lines = manifest.decode('utf-8').splitlines()
        source_hash = hashlib.sha256(Path(source_manifest).read_bytes()).hexdigest()
        empty_hash = 'e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855'
        warning = ('researchWarning=Mixed Databento and Yahoo research data; Yahoo adjustment and volume basis '
                   'are unverified; missing intervals may remain; no automatic split adjustment')
        if (len(lines) < 9 or lines[0] != 'BTE-SNAPSHOT-MANIFEST-V1'
                or lines[1] != 'profile=mixedAlignedHourly'
                or lines[2] != 'timeframe=ohlcv-1h'
                or lines[3] != f'calendarHash={empty_hash}'
                or lines[4] != f'splitManifestHash={empty_hash}'
                or lines[5] != warning
                or lines[6] != f'inputManifestHash={source_hash}'
                or lines[7] != 'rowsPerSegment=4096'):
            return None
        observed_symbols = set()
        for ordinal, line in enumerate(lines[8:]):
            if not line.startswith('segment='):
                return None
            fields = line[len('segment='):].split('|')
            if (len(fields) != 6 or fields[0] != str(ordinal)
                    or not re.fullmatch(r'[0-9a-f]{64}', fields[2])):
                return None
            observed_symbols.add(fields[1])
            digest = hashlib.sha256()
            with (store / 'Segments' / (fields[2] + '.btedata')).open('rb') as segment:
                for chunk in iter(lambda: segment.read(1024 * 1024), b''):
                    digest.update(chunk)
            if digest.hexdigest() != fields[2]:
                return None
        if observed_symbols != set(symbols):
            return None
        return snapshot_id
    except (OSError, UnicodeError, ValueError):
        return None


def update_once(db_path, store, builder, now, provider, emit):
    """Publish an initial immutable snapshot, update, then publish only if bars changed."""
    from .YahooHourlyGapFill import run_incremental_update

    symbols = _snapshot_symbols(db_path)
    if not symbols:
        raise ValueError('the database has no Databento hourly symbols')
    snapshot_id = _build_snapshot(db_path, store, builder, symbols)
    _publish_snapshot_pointer(store, snapshot_id)
    emit({'type': 'snapshot', 'snapshot_id': snapshot_id})

    def progress(item):
        as_range = lambda interval: [interval[0].isoformat(), interval[1].isoformat()]
        emit({'type': 'progress', 'symbol': item.symbol, 'inserted': item.inserted,
              'unresolved_windows': len(item.unresolved),
              'unresolved_ranges': [as_range(interval) for interval in item.unresolved],
              'historical_unverified': as_range(item.historical_unverified),
              'outside_recent_window': as_range(item.outside_recent_window) if item.outside_recent_window else None})

    tail_count = 0
    def publish_tail(count):
        nonlocal snapshot_id, tail_count
        tail_count = count
        if count:
            snapshot_id = _build_snapshot(db_path, store, builder, symbols)
            _publish_snapshot_pointer(store, snapshot_id)
            emit({'type': 'snapshot', 'snapshot_id': snapshot_id})

    results = run_incremental_update(db_path, now, provider, progress, publish_tail)
    inserted = sum(item.inserted for item in results)
    if inserted > tail_count:
        snapshot_id = _build_snapshot(db_path, store, builder, symbols)
        _publish_snapshot_pointer(store, snapshot_id)
        emit({'type': 'snapshot', 'snapshot_id': snapshot_id})
    emit({'type': 'finished', 'symbols': len(results), 'inserted': inserted,
          'unresolved_symbols': sum(bool(item.unresolved) for item in results)})
    return snapshot_id


def _publish_snapshot_pointer(store, snapshot_id):
    import os
    import tempfile
    from pathlib import Path

    store = Path(store)
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(mode='w', encoding='ascii', dir=store,
                                         prefix='.snapshot-pointer-', delete=False) as output:
            temporary = Path(output.name)
            output.write(snapshot_id + '\n')
            output.flush()
            os.fsync(output.fileno())
        os.replace(temporary, store / 'CurrentMixedSnapshot')
    finally:
        if temporary is not None:
            temporary.unlink(missing_ok=True)


from contextlib import contextmanager


@contextmanager
def market_update_lock(db_path):
    """Hold one updater per database; the operating system releases it on exit."""
    import os
    import sys

    with open(str(db_path) + '.market-update.lock', 'a+b') as lock:
        if os.name == 'posix':
            import fcntl
            fcntl.flock(lock.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
            try:
                yield
            finally:
                fcntl.flock(lock.fileno(), fcntl.LOCK_UN)
        elif sys.platform == 'win32':
            import msvcrt
            lock.seek(0)
            if not lock.read(1):
                lock.write(b'0')
                lock.flush()
            lock.seek(0)
            try:
                msvcrt.locking(lock.fileno(), msvcrt.LK_NBLCK, 1)
            except OSError as exc:
                raise BlockingIOError('market update already running') from exc
            try:
                yield
            finally:
                lock.seek(0)
                msvcrt.locking(lock.fileno(), msvcrt.LK_UNLCK, 1)
        else:
            raise OSError('market update locking is unavailable on this platform')


def main(argv=None):
    import argparse
    import json
    import signal
    import sys
    from pathlib import Path

    parser = argparse.ArgumentParser(description='Update a local hourly research store and publish snapshots.')
    parser.add_argument('--db-path', required=True)
    parser.add_argument('--snapshot-store', required=True)
    parser.add_argument('--snapshot-builder', required=True)
    args = parser.parse_args(argv)
    if not Path(args.db_path).is_file():
        parser.error('database does not exist')

    def stop(signum, frame):
        del frame
        raise SystemExit(128 + signum)

    for signum in (signal.SIGTERM, signal.SIGINT):
        signal.signal(signum, stop)
    def emit(payload):
        print(json.dumps(payload, allow_nan=False, separators=(',', ':')), flush=True)
    try:
        with market_update_lock(args.db_path):
            update_once(args.db_path, Path(args.snapshot_store), Path(args.snapshot_builder),
                        pd.Timestamp.now(tz='UTC'), RateLimitGuard(fetch_yahoo_minutes), emit)
        return 0
    except BlockingIOError:
        emit({'type': 'error', 'code': 'update_already_running'})
        return 1
    except Exception:
        emit({'type': 'error', 'code': 'market_update_failed'})
        return 1


if __name__ == '__main__':
    raise SystemExit(main())

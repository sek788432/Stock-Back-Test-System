"""Offline integration tests for DataFetcher.YahooDualTrackMonitor."""
from __future__ import annotations

import asyncio
import base64
import importlib.metadata
import importlib.util
import json
import os
from pathlib import Path
import signal
import socket
import struct
import subprocess
import sys
import time
import unittest

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT))

import DataFetcher.YahooDualTrackMonitor as dual
import DataFetcher.YahooStream as yahoo_stream

HAS_DATAFETCHER_DEPENDENCIES = all(
    importlib.util.find_spec(name) for name in ('pandas', 'yfinance')
)
if (
    os.environ.get('BTE_REQUIRE_DATAFETCHER_TEST_DEPENDENCIES') == '1'
    and not HAS_DATAFETCHER_DEPENDENCIES
):
    raise RuntimeError(
        'DataFetcher test dependencies are required; install DataFetcher/requirements.txt'
    )

FIXTURES = 'Tests.Unit.Tools.UnitTest_YahooDualTrackMonitor:'


def ok_provider(symbol: str, timeout: float):
    import pandas as pd

    return pd.DataFrame(
        [{'Open': 100.0, 'High': 102.0, 'Low': 99.0, 'Close': 101.0, 'Volume': 0}],
        index=[pd.Timestamp('2026-11-23T14:30:00+00:00')],
    ).assign()


def ok_yahoo_normalized_provider(symbol: str, timeout: float):
    import pandas as pd

    frame = pd.DataFrame(
        [{'Open': 100.0, 'High': 102.0, 'Low': 99.0, 'Close': 101.0, 'Volume': 0}],
        index=[pd.Timestamp('2026-11-23T14:30:00+00:00')],
    )
    frame.attrs['source'] = 'yahoo_yfinance_normalized_history_poll'
    frame.attrs['provider_symbol'] = symbol
    frame.attrs['dataGranularity'] = '1m'
    return frame


def ok_yahoo_hourly_provider(symbol: str, timeout: float):
    import pandas as pd

    frame = pd.DataFrame(
        [{'Open': 100.0, 'High': 102.0, 'Low': 99.0, 'Close': 101.0, 'Volume': 420}],
        index=[pd.Timestamp('2026-11-23T14:30:00+00:00')],
    )
    frame.attrs['source'] = 'yahoo_yfinance_normalized_history_poll'
    frame.attrs['provider_symbol'] = symbol
    frame.attrs['dataGranularity'] = '60m'
    return frame


def fail_provider(symbol: str, timeout: float):
    raise RuntimeError('simulated HTTP failure secret-token')


def slow_provider(symbol: str, timeout: float):
    name, port = symbol.split('_')
    with socket.create_connection(('127.0.0.1', int(port)), timeout=3) as peer:
        peer.sendall(f'{name} {os.getpid()}\n'.encode('ascii'))
        peer.recv(1)
    return ok_yahoo_normalized_provider(symbol, timeout)


class DualTrackFormatTests(unittest.TestCase):
    def test_event_formatters_distinguish_preview_and_final_ohlcv(self) -> None:
        obs = yahoo_stream.Observation(
            'AAPL',
            210.5,
            '1766970000000',
            '2026-12-29T00:00:00+00:00',
            change=1.25,
            change_percent=0.6,
            timestamp_ms=1766970000000,
            day_volume=500000,
            session='regular',
        )
        tick = dual.format_wss_tick_event(obs)
        self.assertEqual(tick['event_type'], 'wss_tick_preview')
        self.assertEqual(tick['track'], 'wss')
        self.assertFalse(tick['is_final_ohlcv'])
        self.assertEqual(tick['day_volume'], 500000)
        self.assertEqual(tick['session'], 'regular')

        from datetime import datetime, timezone

        bar = dual.Bar(
            'AAPL',
            datetime(2026, 12, 29, 0, 0, tzinfo=timezone.utc),
            datetime(2026, 12, 29, 0, 1, tzinfo=timezone.utc),
            209.0,
            211.0,
            208.5,
            210.5,
            None,
            source='yahoo_yfinance_normalized_history_poll',
            symbol_identity='matched',
        )
        bar_event = dual.format_http_bar_event(bar)
        self.assertEqual(bar_event['event_type'], 'http_1m_bar')
        self.assertEqual(bar_event['track'], 'http_1m')
        self.assertEqual(bar_event['bar_interval'], '1m')
        self.assertFalse(bar_event['is_final_ohlcv'])
        self.assertIsNone(bar_event['volume'])

        hourly_bar = dual.Bar(
            'AAPL',
            datetime(2026, 12, 29, 14, 30, tzinfo=timezone.utc),
            datetime(2026, 12, 29, 14, 31, tzinfo=timezone.utc),
            209.0,
            211.0,
            208.5,
            210.5,
            1234,
            source='yahoo_yfinance_normalized_history_poll',
            requested_interval='1h',
            symbol_identity='matched',
        )
        hourly_event = dual.format_http_bar_event(hourly_bar)
        self.assertEqual(hourly_event['bar_interval'], '1h')
        self.assertEqual(hourly_event['requested_interval'], '1h')


def delayed_output_worker(fd):
    with socket.socket(fileno=int(fd)) as channel:
        def read_exact(size):
            data = b''
            while len(data) < size:
                part = channel.recv(size - len(data))
                if not part:
                    return None
                data += part
            return data

        while header := read_exact(4):
            payload = read_exact(struct.unpack('!I', header)[0])
            if payload is None:
                return
            os.write(1, payload)
            time.sleep(0.05)
            channel.sendall(b'\x01')


@unittest.skipUnless(os.name == 'posix', 'POSIX subprocess and signal tests require POSIX')
class ConcurrentOutputTests(unittest.TestCase):
    def test_concurrent_track_events_complete_and_are_delivered(self) -> None:
        script = r"""
import asyncio
import subprocess
import sys
import DataFetcher.YahooDualTrackMonitor as monitor

def spawn(fd):
    worker = ('from Tests.Unit.Tools.UnitTest_YahooDualTrackMonitor import delayed_output_worker; '
              f'delayed_output_worker({fd})')
    return subprocess.Popen([sys.executable, '-c', worker], pass_fds=(fd,), start_new_session=True)

monitor.minute_bars._spawn_output = spawn

async def concurrent(symbols, emit, **kwargs):
    await asyncio.wait_for(asyncio.gather(*(emit({'sequence': i}) for i in range(8))), 3)
    await emit({'sequence': 8})
monitor.run_dual_track = concurrent
raise SystemExit(monitor.main(['AAPL']))
"""
        result = subprocess.run(
            [sys.executable, '-c', script], cwd=ROOT,
            capture_output=True, text=True, timeout=10,
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        sequences = sorted(json.loads(line)['sequence'] for line in result.stdout.splitlines())
        self.assertEqual(sequences, list(range(9)))


@unittest.skipUnless(os.name == 'posix', 'POSIX subprocess and signal tests require POSIX')
class DualTrackIntegrationTests(unittest.IsolatedAsyncioTestCase):
    @unittest.skipUnless(HAS_DATAFETCHER_DEPENDENCIES, 'DataFetcher dependencies are not installed')
    async def test_dual_track_emits_both_tracks_with_real_protobuf_decoder(self) -> None:
        try:
            version = importlib.metadata.version('yfinance')
            from yfinance.live import PricingData
            from websockets.asyncio.server import serve
        except (ImportError, importlib.metadata.PackageNotFoundError):
            self.skipTest('pinned yfinance and websockets are not installed')
        if version != '1.8.0':
            self.skipTest('requires yfinance 1.8.0')

        async def ws_handler(ws):
            await ws.recv()
            msg = PricingData(
                id='AAPL',
                price=101.25,
                time=1766970000000,
                change=1.25,
                change_percent=1.25,
                day_volume=123456,
                market_hours=1,
            )
            await ws.send(json.dumps({'message': base64.b64encode(msg.SerializeToString()).decode()}))
            await ws.wait_closed()

        events: list[dict] = []

        async with serve(ws_handler, '127.0.0.1', 0) as server:
            port = server.sockets[0].getsockname()[1]

            async def local_connect():
                from yfinance.live import async_connect

                return await async_connect(f'ws://127.0.0.1:{port}')

            async def emit(payload: dict) -> None:
                events.append(payload)
                has_tick = any(e['event_type'] == 'wss_tick_preview' for e in events)
                has_bar = any(e['event_type'] == 'http_1m_bar' for e in events)
                if has_tick and has_bar:
                    raise asyncio.CancelledError

            with self.assertRaises(asyncio.CancelledError):
                await asyncio.wait_for(
                    dual.run_dual_track(
                        ['AAPL'],
                        emit,
                        provider=FIXTURES + 'ok_yahoo_hourly_provider',
                        connector=local_connect,
                        interval=10.0,
                        timeout=5.0,
                        max_retries=0,
                        wss_max_retries=0,
                        stale_seconds=5.0,
                    ),
                    timeout=10.0,
                )

        tick = next(e for e in events if e['event_type'] == 'wss_tick_preview')
        bar = next(e for e in events if e['event_type'] == 'http_1m_bar')
        self.assertFalse(tick['is_final_ohlcv'])
        self.assertAlmostEqual(tick['price'], 101.25)
        self.assertAlmostEqual(tick['change'], 1.25)
        self.assertEqual(tick['day_volume'], 123456)
        self.assertEqual(tick['session'], 'regular')
        self.assertFalse(bar['is_final_ohlcv'])
        self.assertEqual(bar['bar_interval'], '1h')
        self.assertEqual(bar['volume'], 420)
        self.assertEqual(bar['symbol_identity'], 'matched')

    @unittest.skipUnless(HAS_DATAFETCHER_DEPENDENCIES, 'DataFetcher dependencies are not installed')
    async def test_wss_exhaustion_degrades_while_http_keeps_running(self) -> None:
        async def fail_connect():
            raise OSError('ws down')

        events: list[dict] = []

        async def emit(payload: dict) -> None:
            events.append(payload)
            if payload['event_type'] == 'http_1m_bar':
                raise asyncio.CancelledError

        with self.assertRaises(asyncio.CancelledError):
            await asyncio.wait_for(
                dual.run_dual_track(
                    ['AAPL'],
                    emit,
                    provider=FIXTURES + 'ok_yahoo_normalized_provider',
                    connector=fail_connect,
                    decoder=lambda raw: raw,
                    bar_interval='1m',
                    interval=10.0,
                    timeout=5.0,
                    max_retries=0,
                    wss_max_retries=0,
                    wss_backoff=0.0,
                    stale_seconds=5.0,
                ),
                timeout=8.0,
            )
        degraded = [
            e for e in events if e['event_type'] == 'track_status' and e['status'] == 'degraded'
        ]
        self.assertTrue(any(e['track'] == 'wss' and 'http_1m_active' in (e['detail'] or '') for e in degraded))
        self.assertTrue(any(e['event_type'] == 'http_1m_bar' and e['bar_interval'] == '1m' for e in events))

    @unittest.skipUnless(HAS_DATAFETCHER_DEPENDENCIES, 'DataFetcher dependencies are not installed')
    async def test_default_1h_wss_exhaustion_degrades_with_1h_active_detail(self) -> None:
        async def fail_connect():
            raise OSError('ws down')

        events: list[dict] = []

        async def emit(payload: dict) -> None:
            events.append(payload)
            if payload['event_type'] == 'http_1m_bar':
                raise asyncio.CancelledError

        with self.assertRaises(asyncio.CancelledError):
            await asyncio.wait_for(
                dual.run_dual_track(
                    ['AAPL'],
                    emit,
                    provider=FIXTURES + 'ok_yahoo_hourly_provider',
                    connector=fail_connect,
                    decoder=lambda raw: raw,
                    interval=10.0,
                    timeout=5.0,
                    max_retries=0,
                    wss_max_retries=0,
                    wss_backoff=0.0,
                    stale_seconds=5.0,
                ),
                timeout=8.0,
            )
        degraded = [
            e for e in events if e['event_type'] == 'track_status' and e['status'] == 'degraded'
        ]
        self.assertTrue(any(e['track'] == 'wss' and e['detail'] == 'wss_exhausted_http_1h_active' for e in degraded))

    async def test_http_exhaustion_degrades_while_wss_keeps_running(self) -> None:
        class SingleTickSocket:
            def __init__(self):
                self.sent = False

            async def send(self, _msg):
                pass

            async def recv(self):
                if not self.sent:
                    self.sent = True
                    return {'id': 'AAPL', 'price': 200.0, 'time': '1766970000000', 'market_hours': 1}
                await asyncio.Event().wait()

            async def close(self):
                pass

        async def connect():
            return SingleTickSocket()

        events: list[dict] = []

        async def emit(payload: dict) -> None:
            events.append(payload)
            has_degraded = any(
                e['event_type'] == 'track_status' and e['track'] == 'http_1m' and e['status'] == 'degraded'
                for e in events
            )
            has_tick = any(e['event_type'] == 'wss_tick_preview' for e in events)
            if has_degraded and has_tick:
                raise asyncio.CancelledError

        with self.assertRaises(asyncio.CancelledError):
            await asyncio.wait_for(
                dual.run_dual_track(
                    ['AAPL'],
                    emit,
                    provider=FIXTURES + 'fail_provider',
                    connector=connect,
                    decoder=lambda raw: raw,
                    bar_interval='1h',
                    interval=10.0,
                    timeout=5.0,
                    max_retries=0,
                    wss_max_retries=0,
                    wss_backoff=0.0,
                    stale_seconds=5.0,
                ),
                timeout=8.0,
            )
        failed = [
            e for e in events if e['event_type'] == 'track_status' and e['status'] == 'failed'
        ]
        self.assertTrue(failed)
        self.assertEqual(failed[0]['detail'], 'provider_error')
        self.assertEqual(failed[0]['bar_interval'], '1h')
        self.assertNotIn('secret-token', json.dumps(events))

    async def test_both_tracks_exhausted_raises_dual_track_exhausted(self) -> None:
        async def fail_connect():
            raise OSError('ws down')

        events: list[dict] = []
        with self.assertRaises(dual.DualTrackExhausted):
            await asyncio.wait_for(
                dual.run_dual_track(
                    ['AAPL'],
                    events.append,
                    provider=FIXTURES + 'fail_provider',
                    connector=fail_connect,
                    decoder=lambda raw: raw,
                    interval=10.0,
                    timeout=5.0,
                    max_retries=0,
                    wss_max_retries=0,
                    wss_backoff=0.0,
                    stale_seconds=5.0,
                ),
                timeout=8.0,
            )
        self.assertTrue(
            any(e['track'] == 'monitor' and e['status'] == 'exhausted' for e in events)
        )

    @unittest.skipUnless(HAS_DATAFETCHER_DEPENDENCIES, 'DataFetcher dependencies are not installed')
    async def test_stale_watchdog_emits_stale_status(self) -> None:
        class QuietSocket:
            async def send(self, _msg):
                pass

            async def recv(self):
                await asyncio.Event().wait()

            async def close(self):
                pass

        async def connect():
            return QuietSocket()

        stale_emitted = asyncio.Event()
        events: list[dict] = []

        async def emit(payload: dict) -> None:
            events.append(payload)
            if payload['event_type'] == 'track_status' and payload['status'] == 'stale' and payload['track'] == 'wss':
                stale_emitted.set()

        task = asyncio.create_task(
            dual.run_dual_track(
                ['AAPL'],
                emit,
                provider=FIXTURES + 'ok_yahoo_hourly_provider',
                connector=connect,
                decoder=lambda raw: raw,
                interval=60.0,
                timeout=5.0,
                max_retries=0,
                wss_max_retries=0,
                stale_seconds=0.05,
            )
        )
        try:
            await asyncio.wait_for(stale_emitted.wait(), timeout=5.0)
        finally:
            task.cancel()
            try:
                await task
            except asyncio.CancelledError:
                pass
        self.assertEqual(
            sum(
                1
                for e in events
                if e['event_type'] == 'track_status'
                and e['status'] == 'stale'
                and e['track'] == 'wss'
            ),
            1,
        )

    def test_cli_sigterm_returns_143_and_reaps_children(self) -> None:
        with socket.socket() as listener:
            listener.bind(('127.0.0.1', 0))
            listener.listen()
            listener.settimeout(8)
            port = listener.getsockname()[1]
            code = f"""
import asyncio
import DataFetcher.YahooDualTrackMonitor as d
import DataFetcher.YahooMinuteBars as m
real_spawn_out = m._spawn_output
def spawn_out(fd):
    c = real_spawn_out(fd)
    import sys
    print('OUT', c.pid, file=sys.stderr, flush=True)
    return c
m._spawn_output = spawn_out
class QuietSocket:
    async def send(self, _msg): pass
    async def recv(self): await asyncio.Event().wait()
    async def close(self): pass
async def connect(): return QuietSocket()
raise SystemExit(d.main(
    ['A_{port}', '--interval', '60', '--timeout', '10', '--max-retries', '0'],
    provider={FIXTURES + 'slow_provider'!r},
    connector=connect,
    decoder=lambda raw: raw,
))
"""
            env = dict(os.environ, PYTHONPATH=str(ROOT))
            proc = subprocess.Popen(
                [sys.executable, '-B', '-c', code],
                cwd=ROOT,
                env=env,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
            )
            out_pid = None
            worker_pid = None
            try:
                out_line = proc.stderr.readline()
                self.assertTrue(out_line.startswith('OUT '), out_line)
                out_pid = int(out_line.split()[1])
                peer, _ = listener.accept()
                with peer:
                    worker_pid = int(peer.recv(100).decode().split()[1])
                    os.kill(proc.pid, signal.SIGTERM)
                self.assertEqual(proc.wait(timeout=8), 143)
                with self.assertRaises(ProcessLookupError):
                    os.kill(out_pid, 0)
                with self.assertRaises(ProcessLookupError):
                    os.kill(worker_pid, 0)
                out_pid = None
                worker_pid = None
            finally:
                if proc.poll() is None:
                    proc.kill()
                    proc.wait()
                for pid in (out_pid, worker_pid):
                    if pid is not None:
                        try:
                            os.killpg(pid, signal.SIGKILL)
                        except ProcessLookupError:
                            pass
                proc.stdout.close()
                proc.stderr.close()


if __name__ == '__main__':
    unittest.main()

import asyncio
from collections import deque
from concurrent.futures import ThreadPoolExecutor
from copy import deepcopy
from datetime import datetime, timezone
import importlib.util
import json
import os
from pathlib import Path
import signal
import socket
import subprocess
import sys
from threading import Event
import time
from types import SimpleNamespace
import unittest
from unittest.mock import patch

HAS_DEPENDENCIES = all(importlib.util.find_spec(name) for name in ('pandas', 'yfinance'))
REQUIRE_DEPENDENCIES = os.environ.get('BTE_REQUIRE_DATAFETCHER_TEST_DEPENDENCIES') == '1'
if REQUIRE_DEPENDENCIES and not HAS_DEPENDENCIES:
    raise RuntimeError(
        'DataFetcher test dependencies are required; install DataFetcher/requirements.txt'
    )
if HAS_DEPENDENCIES:
    import pandas as pd

    ROOT = Path(__file__).resolve().parents[3]
    sys.path.insert(0, str(ROOT))
    import DataFetcher.YahooMinuteBars as minute

FIXTURES = 'Tests.Unit.Tools.UnitTest_YahooMinuteBars:'
EARLY = '2024-11-03T01:30:00-04:00'
LATE = '2024-11-03T01:30:00-05:00'


def frame(value=10, timestamp=EARLY, volume: float | int | None = 5):
    return pd.DataFrame([{'Open': value, 'High': value + 1, 'Low': value - 1,
                          'Close': value, 'Volume': volume}], index=[pd.Timestamp(timestamp)])


def chart_frame(granularity: str | None = '1m', *, offset=60, volumes=(None, 0),
                provider_symbol: str | None = 'AAPL', requested='AAPL', quote=None):
    """Run real yfinance with controlled chart JSON and forbid unmocked HTTP."""
    import yfinance as yf
    from yfinance.data import YfData

    start = 1795444200  # 2026-11-23 14:30 UTC
    tz = 'America/New_York'
    meta = {
        'instrumentType': 'EQUITY', 'exchangeTimezoneName': tz,
        'currency': 'USD', 'validRanges': ['1d'],
        'tradingPeriods': [[{'start': start, 'end': start + 21600,
                             'gmtoffset': -18000, 'timezone': 'EST'}]],
    }
    if provider_symbol is not None:
        meta['symbol'] = provider_symbol
    if granularity is not None:
        meta['dataGranularity'] = granularity
    payload = {'chart': {'error': None, 'result': [{
        'meta': meta, 'timestamp': [start, start + offset],
        'indicators': {'quote': [{'open': [10, 20], 'high': [11, 21],
                                  'low': [9, 19], 'close': [10, 20],
                                  'volume': list(volumes)}]},
    }]}}

    if quote is not None:
        payload['chart']['result'][0]['indicators']['quote'][0].update(quote)

    def chart_get(self, *, url, params, timeout):
        if (not url.endswith('/v8/finance/chart/' + requested) or params['interval'] != '1m'
                or params['range'] != '1d' or params['includePrePost'] is not False):
            raise AssertionError('unexpected chart request')
        return SimpleNamespace(text='', json=lambda: deepcopy(payload))

    with (patch.object(yf.Ticker, '_get_ticker_tz', return_value=tz),
          patch.object(YfData, 'get', chart_get),
          patch.object(YfData, 'cache_get', chart_get),
          patch('curl_cffi.requests.Session.request', side_effect=AssertionError('network forbidden'))):
        return minute.yahoo_history(requested, 1)


def cli_provider(symbol, timeout):
    if symbol == 'BAD':
        print('fake-provider-secret', flush=True)
        os.write(2, b'fake-provider-secret\n')
        raise RuntimeError('fake-provider-secret')
    if 'BTE_MINUTE_TEST_SECRET' in os.environ:
        raise RuntimeError('ambient credentials reached worker')
    if symbol == 'BADMETA':
        return chart_frame('5m', offset=300)
    return chart_frame()


def loopback_provider(symbol, timeout):
    name, port = symbol.split('_')
    with socket.create_connection(('127.0.0.1', int(port)), timeout=3) as peer:
        peer.sendall(f'{name} {os.getpid()}\n'.encode('ascii'))
        action = peer.recv(1)
    if action == b'H':
        time.sleep(60)
        raise AssertionError('hung worker should not return')
    if action == b'F':
        raise RuntimeError('fake-provider-secret')
    if action == b'X':
        return 'non-frame result'
    if action == b'O':
        return pd.concat([frame()] * 2049)
    if action == b'M':
        f = pd.concat([frame()] * 2048)
        f.index = pd.date_range('2024-01-01', periods=2048, freq='min', tz='UTC')
        return f
    if action == b'S':
        return chart_frame(provider_symbol='MSFT', requested=symbol)
    if action == b'U':
        return chart_frame(provider_symbol=None, requested=symbol)
    if action == b'T':
        return chart_frame(provider_symbol=symbol, requested=symbol)
    if action == b'Y':
        return chart_frame(provider_symbol=None, requested=symbol)
    if action == b'Z':
        return frame(10, '2026-11-23T14:30:00+00:00', volume=None)
    if action == b'E':
        return pd.DataFrame()
    if action == b'C':
        return pd.concat([frame(99), frame(15, LATE), frame(100, LATE)])
    if action == b'D':
        return pd.concat([frame(20, LATE), frame(), frame(20, LATE)])
    if action == b'R':
        return pd.concat([frame(20, LATE), frame(11)])
    return frame()


@unittest.skipUnless(HAS_DEPENDENCIES, 'DataFetcher dependencies are not installed')
class ChartTests(unittest.TestCase):
    def test_pinned_chart_symbol_identity(self):
        with self.assertRaisesRegex(ValueError, 'conflicting symbol metadata'):
            chart_frame(provider_symbol='MSFT')
        observed = datetime.now(timezone.utc)
        self.assertEqual(minute._bars(chart_frame(provider_symbol=None), 'AAPL', observed)[0].symbol_identity, 'unknown')
        self.assertEqual(minute._bars(chart_frame(provider_symbol='aapl'), 'AAPL', observed)[0].symbol_identity, 'matched')

    def test_partial_ohlc_conflicts_from_pinned_chart_and_pairwise_cases(self):
        observed = datetime.now(timezone.utc)
        raw = {'open': [None, 20], 'high': [8, 21], 'low': [9, 19],
               'close': [10, 20]}
        bars = minute._bars(chart_frame(quote=raw, volumes=(5, 7)), 'AAPL', observed)
        self.assertEqual((bars[0].open, bars[0].high, bars[0].low, bars[0].close), (None,) * 4)
        self.assertEqual(bars[0].volume, 5)
        for high, low in [('High', 'Open'), ('High', 'Low'), ('High', 'Close'),
                          ('Open', 'Low'), ('Close', 'Low')]:
            with self.subTest(high=high, low=low):
                f = frame()
                for col in ('Open', 'High', 'Low', 'Close'):
                    f[col] = float('nan')
                f[high], f[low] = 9, 10
                bar = minute._bars(f, 'A', observed)[0]
                self.assertEqual((bar.open, bar.high, bar.low, bar.close), (None,) * 4)
                f[high] = 10
                bar = minute._bars(f, 'A', observed)[0]
                self.assertEqual(getattr(bar, high.lower()), 10)
                self.assertEqual(getattr(bar, low.lower()), 10)

    def test_pinned_parser_distinguishes_neither_null_nor_zero_volume(self):
        import yfinance

        self.assertEqual(yfinance.__version__, '1.8.0')
        normalized = chart_frame()
        self.assertEqual(normalized['Volume'].tolist(), [0, 0])
        bars = minute._bars(normalized, 'AAPL', datetime.now(timezone.utc))
        self.assertEqual([bar.close for bar in bars], [10, 20])
        self.assertEqual([bar.volume for bar in bars], [None, None])
        self.assertTrue(all('normalized' in bar.source for bar in bars))

    def test_pinned_parser_repeated_null_volume_same_minute_fails(self):
        with self.assertRaises(TypeError):
            chart_frame(offset=30, volumes=(None, None))

    def test_pinned_parser_can_merge_same_minute_despite_1m_metadata(self):
        bars = minute._bars(chart_frame(offset=30, volumes=(5, 7)),
                            'AAPL', datetime.now(timezone.utc))
        self.assertEqual([(b.open, b.high, b.low, b.close, b.volume) for b in bars],
                         [(10, 21, 9, 20, 12)])
        self.assertEqual(bars[0].interval_provenance, 'unknown')
        self.assertIsNone(bars[0].interval_start)
        self.assertIsNone(bars[0].interval_end)

    def test_pinned_parser_hides_raw_conflicting_duplicate_labels(self):
        # The raw JSON has two different OHLCV rows with the very same label.
        # The adapter cannot reject conflicts that yfinance has already removed.
        normalized = chart_frame(offset=0, volumes=(5, 7))
        self.assertEqual(normalized[['Close', 'Volume']].to_numpy().tolist(), [[10, 5]])
        bars = minute._bars(normalized, 'AAPL', datetime.now(timezone.utc))
        self.assertEqual([(bar.close, bar.volume) for bar in bars], [(10, 5)])

    def test_pinned_parser_rejects_contradictory_metadata(self):
        with self.assertRaisesRegex(ValueError, 'conflicting interval metadata'):
            chart_frame('5m', offset=300)
        bars = minute._bars(chart_frame(None), 'AAPL', datetime.now(timezone.utc))
        self.assertEqual([b.interval_provenance for b in bars], ['unknown', 'unknown'])

    def test_yfinance_arguments(self):
        captured = {}

        class Ticker:
            history_metadata = {'dataGranularity': '1m'}

            def __init__(self, symbol):
                captured['symbol'] = symbol

            def history(self, **kwargs):
                captured.update(kwargs)
                return frame()

        with patch.dict(sys.modules, {'yfinance': SimpleNamespace(Ticker=Ticker)}):
            minute.yahoo_history('A', 7)
        self.assertEqual(captured, {'symbol': 'A', 'period': '1d', 'interval': '1m',
                         'auto_adjust': False, 'back_adjust': False, 'repair': False,
                         'prepost': False, 'timeout': 7, 'raise_errors': True})

    def test_missing_invalid_and_future_are_honest(self):
        observed = datetime.now(timezone.utc)
        f = frame(timestamp='2099-01-01T00:00:00+00:00', volume=float('nan'))
        f['Open'] = '11'
        f['High'] = float('inf')
        bar, = minute._bars(f, 'A', observed)
        self.assertEqual((bar.open, bar.high, bar.volume, bar.close), (None, None, None, 10))
        self.assertEqual((bar.status, bar.interval_provenance), ('unknown', 'unknown'))
        f = frame()
        f.loc[:, 'High'] = 1
        self.assertIsNone(minute._bars(f, 'A', observed)[0].close)
        f.index = [pd.Timestamp('2024-01-01')]
        self.assertEqual(minute._bars(f, 'A', observed), [])

    def test_visible_conflict_before_adapter_sanitization_and_exact_volume(self):
        observed = datetime.now(timezone.utc)
        first = frame(volume=9007199254740992)
        second = frame(volume=9007199254740993)
        self.assertEqual(minute._bars(second, 'A', observed)[0].volume, 9007199254740993)
        with self.assertRaisesRegex(ValueError, 'conflicting duplicate timestamps'):
            minute._bars(pd.concat([first, second]), 'A', observed)
        first.loc[:, 'High'] = 1
        second.loc[:, 'High'] = 2
        second.loc[:, 'Volume'] = first['Volume']
        with self.assertRaisesRegex(ValueError, 'conflicting duplicate timestamps'):
            minute._bars(pd.concat([first, second]), 'A', observed)


@unittest.skipUnless(HAS_DEPENDENCIES, 'DataFetcher dependencies are not installed')
class PortablePlatformTests(unittest.IsolatedAsyncioTestCase):
    async def test_unsupported_platform_is_explicit(self):
        with patch.object(minute.os, 'name', 'nt'):
            with self.assertRaisesRegex(ValueError, 'provider workers require POSIX'):
                await minute.monitor(['A'], self.fail)


@unittest.skipUnless(HAS_DEPENDENCIES, 'DataFetcher dependencies are not installed')
class PortableCliTests(unittest.TestCase):
    def test_unsupported_platform_cli_exits_nonzero(self):
        with patch.object(minute.os, 'name', 'nt'), patch.object(minute, '_diagnostic') as diagnostic:
            self.assertEqual(minute.main(['A']), 1)
        self.assertIn('require POSIX', str(diagnostic.call_args.args[0]))


@unittest.skipUnless(HAS_DEPENDENCIES, 'DataFetcher dependencies are not installed')
@unittest.skipUnless(os.name == 'posix', 'POSIX subprocess and signal tests require POSIX')
class MinuteTests(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        self.actions = {}
        self.started = asyncio.Queue()
        self.tasks = []
        self.server = await asyncio.start_server(self._fixture, '127.0.0.1', 0)
        self.port = self.server.sockets[0].getsockname()[1]
        self.pids = []

    async def asyncTearDown(self):
        for task in self.tasks:
            task.cancel()
        await asyncio.gather(*self.tasks, return_exceptions=True)
        self.server.close()
        await self.server.wait_closed()
        for pid in self.pids:
            self.assert_reaped(pid)

    async def _fixture(self, reader, writer):
        try:
            name, pid = (await reader.readline()).decode('ascii').split()
            pid = int(pid)
            self.pids.append(pid)
            self.started.put_nowait((name, pid))
            actions = self.actions[name]
            writer.write(actions.popleft() if len(actions) > 1 else actions[0])
            await writer.drain()
        finally:
            writer.close()
            await writer.wait_closed()

    def start(self, names, on_bar, *, timeout=3.0, interval=.01, max_retries=0, on_status=None):
        task = asyncio.create_task(minute.monitor(
            [f'{name}_{self.port}' for name in names], on_bar,
            provider=FIXTURES + 'loopback_provider', timeout=timeout, interval=interval,
            max_retries=max_retries, on_status=on_status,
        ))
        self.tasks.append(task)
        return task

    def assert_reaped(self, pid):
        # WNOWAIT leaves a leaked zombie in place so the test cannot mask it.
        with self.assertRaises(ChildProcessError):
            if hasattr(os, 'waitid'):
                os.waitid(os.P_PID, pid, os.WEXITED | os.WNOHANG | os.WNOWAIT)
            else:
                os.waitpid(pid, os.WNOHANG)
        with self.assertRaises(ProcessLookupError):
            os.kill(pid, 0)

    async def test_identity_change_emits_revision_without_changing_values(self):
        self.actions = {'A': deque([b'U', b'T'])}
        bars = []
        def consume(bar):
            bars.append(bar)
            if bar.change == 'revised':
                raise asyncio.CancelledError
        task = self.start(['A'], consume)
        with self.assertRaises(asyncio.CancelledError):
            await asyncio.wait_for(task, 10)
        self.assertEqual([(b.change, b.symbol_identity) for b in bars],
                         [('new', 'unknown'), ('new', 'unknown'), ('revised', 'matched')])
        self.assertEqual(bars[0].symbol, f'A_{self.port}')
        self.assertEqual(minute._bar_values(bars[0]), minute._bar_values(bars[-1]))

    async def test_source_change_alone_emits_revision(self):
        self.actions = {'A': deque([b'Y', b'Z'])}
        bars = []

        def consume(bar):
            bars.append(bar)
            if bar.change == 'revised':
                raise asyncio.CancelledError

        task = self.start(['A'], consume)
        with self.assertRaises(asyncio.CancelledError):
            await asyncio.wait_for(task, 8)
        self.assertEqual([(bar.change, bar.source) for bar in bars], [
            ('new', 'yahoo_yfinance_normalized_history_poll'),
            ('new', 'yahoo_yfinance_normalized_history_poll'),
            ('revised', 'custom_history_poll'),
        ])
        self.assertEqual(bars[0].provider_timestamp, bars[-1].provider_timestamp)
        self.assertEqual(minute._bar_values(bars[0]), minute._bar_values(bars[-1]))
        self.assertEqual(bars[0].symbol_identity, bars[-1].symbol_identity)

    async def test_wrong_chart_symbol_does_not_emit_or_poison_cache(self):
        self.actions = {'A': deque([b'S', b'T']), 'B': deque([b'V'])}
        statuses, bars = [], []
        def consume(bar):
            bars.append(bar)
            if bar.symbol.startswith('A_'):
                raise asyncio.CancelledError
        task = self.start(['A', 'B'], consume, on_status=statuses.append)
        with self.assertRaises(asyncio.CancelledError):
            await asyncio.wait_for(task, 10)
        self.assertEqual([s['status'] for s in statuses], ['failed', 'exhausted', 'received', 'received'])
        self.assertEqual([(b.symbol.split('_')[0], b.change) for b in bars], [('B', 'new'), ('A', 'new')])
        self.assertEqual(bars[-1].symbol_identity, 'matched')

    async def test_overlap_revision_conflict_rolls_back_snapshot_and_healthy_symbol_continues(self):
        self.actions = {'A': deque([b'D', b'C', b'D', b'R']), 'B': deque([b'V'])}
        statuses, bars = [], []

        async def consume(bar):
            bars.append(bar)
            if bar.change == 'revised':
                raise asyncio.CancelledError

        task = self.start(['A', 'B'], consume, on_status=statuses.append)
        with self.assertRaises(asyncio.CancelledError):
            await asyncio.wait_for(task, 10)
        self.assertEqual([(b.symbol.split('_')[0], b.change, b.close) for b in bars],
                         [('A', 'new', 10), ('A', 'new', 20), ('B', 'new', 10), ('A', 'revised', 11)])
        self.assertEqual([b.provider_timestamp.isoformat() for b in bars[:2]],
                         ['2024-11-03T05:30:00+00:00', '2024-11-03T06:30:00+00:00'])
        self.assertEqual(bars[0].observed_at.tzinfo, timezone.utc)
        self.assertIn({'symbol': f'A_{self.port}', 'status': 'exhausted'}, statuses)

    async def test_initial_conflict_timeout_and_malformed_failures_do_not_block_siblings(self):
        self.actions = {name: deque([action]) for name, action in
                        zip('ACDEB', [b'C', b'H', b'X', b'O', b'V'], strict=True)}
        statuses, bars = [], []

        def consume(bar):
            bars.append(bar)
            raise asyncio.CancelledError

        task = self.start('ACDEB', consume, timeout=1.5, on_status=statuses.append)
        with self.assertRaises(asyncio.CancelledError):
            await asyncio.wait_for(task, 10)
        self.assertEqual([(bar.symbol, bar.close, bar.change) for bar in bars],
                         [(f'B_{self.port}', 10, 'new')])
        self.assertEqual([s['status'] for s in statuses],
                         ['failed', 'exhausted', 'timeout', 'exhausted', 'failed', 'exhausted',
                          'failed', 'exhausted', 'received'])

    async def test_retry_then_empty_snapshot_is_received_not_zero_or_failure(self):
        self.actions = {'A': deque([b'F', b'E'])}
        statuses, bars = [], []

        def on_status(status):
            statuses.append(status)
            if status['status'] == 'received':
                raise asyncio.CancelledError

        task = self.start(['A'], bars.append, max_retries=1, on_status=on_status)
        with self.assertRaises(asyncio.CancelledError):
            await asyncio.wait_for(task, 6)
        self.assertEqual([s['status'] for s in statuses], ['failed', 'received'])
        self.assertEqual(statuses[-1]['rows'], 0)
        self.assertEqual(bars, [])

    async def test_repeated_timeout_and_cancel_reap_started_provider(self):
        self.actions = {'A': deque([b'H'])}
        for cancel in (True, False, True, False):
            statuses, bars = [], []
            task = self.start(['A'], bars.append, timeout=1.5, on_status=statuses.append)
            _, pid = await asyncio.wait_for(self.started.get(), 1.5)
            self.assertEqual(os.getpgid(pid), pid)
            self.assertEqual(os.getsid(pid), pid)
            self.assertNotEqual(os.getpgrp(), pid)
            if cancel:
                task.cancel()
                asyncio.get_running_loop().call_soon(task.cancel)
                with self.assertRaises(asyncio.CancelledError):
                    await asyncio.wait_for(task, 1)
                self.assertEqual(statuses, [])
            else:
                with self.assertRaises(minute.PollExhausted):
                    await asyncio.wait_for(task, 2)
                self.assertEqual([s['status'] for s in statuses], ['timeout', 'exhausted'])
            self.assertEqual(bars, [])
            self.assert_reaped(pid)

    async def test_cancel_during_delayed_spawn_keeps_loop_live_and_reaps_late_child(self):
        loop = asyncio.get_running_loop()
        real_spawn = subprocess.Popen
        spawning = asyncio.Event()
        release_spawn = Event()
        released_in_time, children = [], []
        self.actions = {'A': deque([b'H'])}

        def delayed_spawn(*args, **kwargs):
            loop.call_soon_threadsafe(spawning.set)
            released_in_time.append(release_spawn.wait(0.75))
            child = real_spawn(*args, **kwargs)
            children.append(child.pid)
            return child

        with patch.object(subprocess, 'Popen', delayed_spawn):
            task = self.start(['A'], self.fail)
            await asyncio.wait_for(spawning.wait(), 2)
            task.cancel()
            await asyncio.sleep(0)
            self.assertFalse(task.done(), 'cancelled task must retain ownership of pending spawn')
            task.cancel()
            release_spawn.set()
            with self.assertRaises(asyncio.CancelledError):
                await asyncio.wait_for(task, 2)

        self.assertEqual(released_in_time, [True], 'spawn blocked the event loop')
        self.assertEqual(len(children), 1)
        self.assert_reaped(children[0])
        self.assertTrue(self.started.empty(), 'cancelled spawn entered the provider')

    async def test_spawn_past_deadline_reaps_child_without_starting_provider(self):
        loop = asyncio.get_running_loop()
        real_spawn = subprocess.Popen
        spawned = asyncio.Event()
        return_child = Event()
        released_in_time, children = [], []
        statuses = []
        self.actions = {'A': deque([b'H'])}

        def delayed_spawn(*args, **kwargs):
            child = real_spawn(*args, **kwargs)
            children.append(child.pid)
            loop.call_soon_threadsafe(spawned.set)
            released_in_time.append(return_child.wait(0.75))
            return child

        with patch.object(subprocess, 'Popen', delayed_spawn):
            task = self.start(['A'], self.fail, timeout=.05, on_status=statuses.append)
            await asyncio.wait_for(spawned.wait(), 2)
            # Keep the actual child alive beyond the deadline, before the
            # spawn result can be handed back to the calling event loop.
            await asyncio.sleep(.12)
            self.assertFalse(task.done())
            return_child.set()
            with self.assertRaises(minute.PollExhausted):
                await asyncio.wait_for(task, 2)

        self.assertEqual(released_in_time, [True])
        self.assertEqual([status['status'] for status in statuses], ['timeout', 'exhausted'])
        self.assertEqual(len(children), 1)
        self.assert_reaped(children[0])
        self.assertTrue(self.started.empty(), 'timed-out spawn entered the provider')

    async def test_repeated_cancel_during_delayed_reap_keeps_loop_live(self):
        loop = asyncio.get_running_loop()
        real_spawn = subprocess.Popen
        reaping = asyncio.Event()
        release_reap = Event()
        released_in_time, wait_timeouts = [], []
        self.actions = {'A': deque([b'H'])}

        def spawn_with_delayed_reap(*args, **kwargs):
            child = real_spawn(*args, **kwargs)
            real_wait = child.wait

            def wait(timeout=None):
                wait_timeouts.append(timeout)
                loop.call_soon_threadsafe(reaping.set)
                released_in_time.append(release_reap.wait(0.75))
                return real_wait(timeout=timeout)

            child.wait = wait
            return child

        with patch.object(subprocess, 'Popen', spawn_with_delayed_reap):
            task = self.start(['A'], self.fail)
            _, pid = await asyncio.wait_for(self.started.get(), 2)
            task.cancel()
            await asyncio.wait_for(reaping.wait(), 2)
            task.cancel()
            await asyncio.sleep(0)
            self.assertFalse(task.done(), 'repeated cancellation abandoned the reaper')
            release_reap.set()
            with self.assertRaises(asyncio.CancelledError):
                await asyncio.wait_for(task, 2)

        self.assertEqual(released_in_time, [True], 'reaping blocked the event loop')
        self.assertEqual(len(wait_timeouts), 1)
        self.assertIsNotNone(wait_timeouts[0], 'child wait must be bounded')
        self.assert_reaped(pid)

    async def test_concurrent_monitors_cap_live_workers_and_cancel_only_owned_group(self):
        self.actions = {name: deque([b'H']) for name in 'ABCDEF'}
        tasks = {name: self.start([name], self.fail, timeout=7) for name in 'ABCD'}
        pids = dict([await asyncio.wait_for(self.started.get(), 4) for _ in 'ABCD'])
        self.assertEqual(set(pids), set(tasks))
        with self.assertRaises(minute.PollExhausted):
            await asyncio.wait_for(self.start(['E'], self.fail), 1)
        self.assertTrue(self.started.empty())
        tasks['A'].cancel()
        with self.assertRaises(asyncio.CancelledError):
            await tasks['A']
        self.assert_reaped(pids['A'])
        for name in 'BCD':
            self.assertEqual(os.getpgid(pids[name]), pids[name])
            self.assertFalse(tasks[name].done())
        self.start(['F'], self.fail)
        name, pid = await asyncio.wait_for(self.started.get(), 2)
        self.assertEqual(name, 'F')
        self.assertEqual(os.getpgid(pid), pid)

    async def test_invalid_parameters(self):
        for symbols, options in [([], {}), (['A', 'A'], {}), (['aApL', 'AaPl'], {}), ([[]], {}), (['A'], {'interval': 0}),
                                 (['A'], {'timeout': float('nan')}), (['A'], {'max_retries': -1}),
                                 (['A'], {'provider': lambda *_: frame()})]:
            with self.assertRaises(ValueError):
                await minute.monitor(symbols, self.fail, **options)

    async def test_rejects_host_that_auto_reaps_workers(self):
        previous = signal.signal(signal.SIGCHLD, signal.SIG_IGN)
        try:
            with self.assertRaisesRegex(ValueError, 'SIGCHLD'):
                await minute.monitor(['A'], self.fail)
        finally:
            signal.signal(signal.SIGCHLD, previous)


@unittest.skipUnless(HAS_DEPENDENCIES, 'DataFetcher dependencies are not installed')
class CliTests(unittest.TestCase):
    @unittest.skipUnless(os.name == 'posix', 'POSIX subprocess and signal tests require POSIX')
    def test_argparse_error_with_full_blocking_stderr_exits(self):
        err_read, err_write = os.pipe()
        os.set_blocking(err_write, False)
        try:
            while True:
                os.write(err_write, b'x' * 4096)
        except BlockingIOError:
            pass
        os.set_blocking(err_write, True)
        parent = None
        try:
            parent = subprocess.Popen(
                [sys.executable, '-B', str(ROOT / 'DataFetcher' / 'YahooMinuteBars.py'),
                 '--not-an-option'], cwd=ROOT, stdout=subprocess.DEVNULL, stderr=err_write,
            )
            os.close(err_write)
            err_write = -1
            self.assertEqual(parent.wait(timeout=5), 2, 'argparse error blocked on full stderr')
        finally:
            if parent is not None and parent.poll() is None:
                parent.kill()
                parent.wait()
            if err_write >= 0:
                os.close(err_write)
            os.close(err_read)

    @unittest.skipUnless(os.name == 'posix', 'POSIX subprocess and signal tests require POSIX')
    def test_undrained_stdout_deadline_and_signal_reap_workers(self):
        for mode in ('deadline', 'signal', 'nonblocking'):
            with self.subTest(mode=mode), socket.socket() as listener:
                listener.bind(('127.0.0.1', 0))
                listener.listen()
                listener.settimeout(8)
                port = listener.getsockname()[1]
                code = ("import sys\nfrom DataFetcher import YahooMinuteBars as m\n"
                        "real = m._spawn_output\n"
                        "def spawn(fd):\n"
                        " c = real(fd)\n print(c.pid, file=sys.stderr, flush=True)\n return c\n"
                        "m._spawn_output = spawn\n"
                        f'raise SystemExit(m.main(["A_{port}", "--seconds", "3", "--timeout", "5"], '
                        f'provider={FIXTURES + "loopback_provider"!r}))')
                read_fd, write_fd = os.pipe()
                os.set_blocking(write_fd, False)
                try:
                    while True:
                        os.write(write_fd, b'x' * 4096)
                except BlockingIOError:
                    pass
                if mode != 'nonblocking':
                    os.set_blocking(write_fd, True)
                parent = subprocess.Popen([sys.executable, '-B', '-c', code], cwd=ROOT,
                                          stdout=write_fd, stderr=subprocess.PIPE)
                os.close(write_fd)
                child = None
                output_child = None
                try:
                    output_child = int(parent.stderr.readline())
                    peer, _ = listener.accept()
                    with peer:
                        child = int(peer.recv(100).decode().split()[1])
                        peer.sendall(b'M')
                    time.sleep(1)
                    self.assertIsNone(parent.poll())
                    if mode == 'signal':
                        os.kill(parent.pid, signal.SIGTERM)
                    try:
                        result = parent.wait(timeout=7)
                    except subprocess.TimeoutExpired:
                        self.fail('CLI blocked on undrained stdout past external watchdog')
                    self.assertEqual(result, 143 if mode == 'signal' else 0)
                    with self.assertRaises(ProcessLookupError):
                        os.kill(child, 0)
                    with self.assertRaises(ProcessLookupError):
                        os.kill(output_child, 0)
                    child = None
                    output_child = None
                finally:
                    if parent.poll() is None:
                        parent.kill()
                        parent.wait()
                    if child is not None:
                        try:
                            os.killpg(child, signal.SIGKILL)
                        except ProcessLookupError:
                            pass
                    if output_child is not None:
                        try:
                            os.killpg(output_child, signal.SIGKILL)
                        except ProcessLookupError:
                            pass
                    os.close(read_fd)
                    parent.stderr.close()

    @unittest.skipUnless(os.name == 'posix', 'POSIX subprocess and signal tests require POSIX')
    def test_closed_stdout_full_stderr_exits_and_reaps(self):
        out_read, out_write = os.pipe()
        os.close(out_read)
        err_read, err_write = os.pipe()
        os.set_blocking(err_write, False)
        try:
            while True:
                os.write(err_write, b'x' * 4096)
        except BlockingIOError:
            pass
        os.set_blocking(err_write, True)
        report_read, report_write = os.pipe()
        code = ("import os\nfrom DataFetcher import YahooMinuteBars as m\n"
                "real = m._spawn_output\n"
                "def spawn(fd):\n"
                f" c = real(fd); os.write({report_write}, (str(c.pid)+'\\n').encode()); return c\n"
                "m._spawn_output = spawn\n"
                f"raise SystemExit(m.main(['AAPL', '--timeout', '5', '--max-retries', '0'], provider={FIXTURES + 'cli_provider'!r}))")
        parent = subprocess.Popen([sys.executable, '-B', '-c', code], cwd=ROOT,
                                  stdout=out_write, stderr=err_write, pass_fds=(report_write,))
        os.close(out_write)
        os.close(err_write)
        os.close(report_write)
        child = None
        try:
            import select
            self.assertTrue(select.select([report_read], [], [], 5)[0], 'writer did not start')
            child = int(os.read(report_read, 100))
            self.assertEqual(parent.wait(timeout=8), 1)
            with self.assertRaises(ProcessLookupError):
                os.kill(child, 0)
            child = None
        finally:
            if parent.poll() is None:
                parent.kill()
                parent.wait()
            if child is not None:
                try:
                    os.killpg(child, signal.SIGKILL)
                except ProcessLookupError:
                    pass
            os.close(report_read)
            os.close(err_read)

    @unittest.skipUnless(os.name == 'posix', 'POSIX subprocess and signal tests require POSIX')
    def test_real_signals_cancel_and_reap_hanging_provider(self):
        for sig, expected in ((signal.SIGTERM, 143), (signal.SIGINT, 0)):
            with self.subTest(sig=sig), socket.socket() as listener:
                listener.bind(('127.0.0.1', 0))
                listener.listen()
                listener.settimeout(8)
                port = listener.getsockname()[1]
                code = ('from DataFetcher.YahooMinuteBars import main; '
                        f'raise SystemExit(main(["A_{port}", "--timeout", "60"], '
                        f'provider={FIXTURES + "loopback_provider"!r}))')
                parent = subprocess.Popen([sys.executable, '-B', '-c', code], cwd=ROOT,
                                          stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
                child = None
                try:
                    peer, _ = listener.accept()
                    with peer:
                        child = int(peer.recv(100).decode().split()[1])
                        peer.sendall(b'H')
                    os.kill(parent.pid, sig)
                    self.assertEqual(parent.wait(timeout=8), expected, parent.stderr.read().decode())
                    with self.assertRaises(ProcessLookupError):
                        os.kill(child, 0)
                    child = None
                finally:
                    if parent.poll() is None:
                        parent.kill()
                        parent.wait()
                    if child is not None:
                        try:
                            os.killpg(child, signal.SIGKILL)
                        except ProcessLookupError:
                            pass
                    parent.stderr.close()

    @unittest.skipUnless(os.name == 'posix', 'POSIX subprocess and signal tests require POSIX')
    def test_repeated_sigterm_during_spawn_and_reap(self):
        for stage in ('spawn', 'reap'):
            with self.subTest(stage=stage):
                code = '''
import os, sys, time
from DataFetcher import YahooMinuteBars as m
real_spawn, real_reap = m._spawn_worker, m._kill_and_reap
stage = sys.argv[1]
def spawn(*args):
    child = real_spawn(*args)
    if stage == 'spawn':
        print('spawn', child.pid, flush=True)
        time.sleep(1)
    return child
def reap(child):
    if stage == 'reap':
        print('reap', child.pid, flush=True)
        time.sleep(1)
    real_reap(child)
    print('reaped', child.pid, flush=True)
m._spawn_worker, m._kill_and_reap = spawn, reap
raise SystemExit(m.main(['A', '--timeout', '0.2', '--max-retries', '0'],
                        provider='Tests.Unit.Tools.UnitTest_YahooMinuteBars:loopback_provider'))
'''
                parent = subprocess.Popen([sys.executable, '-B', '-c', code, stage], cwd=ROOT,
                                          stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
                child = None
                try:
                    line = parent.stdout.readline()
                    self.assertTrue(line.startswith(stage + ' '), line)
                    child = int(line.split()[1])
                    os.kill(parent.pid, signal.SIGTERM)
                    time.sleep(.1)
                    os.kill(parent.pid, signal.SIGTERM)
                    out, err = parent.communicate(timeout=8)
                    self.assertEqual(parent.returncode, 143, (out, err))
                    self.assertIn(f'reaped {child}\n', out)
                    with self.assertRaises(ProcessLookupError):
                        os.kill(child, 0)
                    child = None
                finally:
                    if parent.poll() is None:
                        parent.kill()
                        parent.wait()
                    if child is not None:
                        try:
                            os.killpg(child, signal.SIGKILL)
                        except ProcessLookupError:
                            pass
                    parent.stdout.close()
                    parent.stderr.close()

    @unittest.skipUnless(os.name == 'posix', 'POSIX subprocess and signal tests require POSIX')
    def test_main_restores_host_signal_handlers(self):
        def host_handler(signum, frame):
            pass
        previous = {s: signal.getsignal(s) for s in (signal.SIGINT, signal.SIGTERM)}
        try:
            for signum in previous:
                signal.signal(signum, host_handler)
            with patch.object(minute, 'monitor', side_effect=ValueError('test failure')):
                self.assertEqual(minute.main(['A']), 1)
            for signum in previous:
                self.assertIs(signal.getsignal(signum), host_handler)
        finally:
            for signum, handler in previous.items():
                signal.signal(signum, handler)

    @unittest.skipUnless(os.name == 'posix', 'POSIX subprocess and signal tests require POSIX')
    def test_main_in_worker_thread_does_not_touch_signal_handlers(self):
        before = {s: signal.getsignal(s) for s in (signal.SIGINT, signal.SIGTERM)}

        async def complete(*args, **kwargs):
            return None

        with patch.object(minute, 'monitor', complete), ThreadPoolExecutor(max_workers=1) as pool:
            self.assertEqual(pool.submit(minute.main, ['A']).result(timeout=3), 0)
        self.assertEqual({s: signal.getsignal(s) for s in before}, before)

    @unittest.skipUnless(os.name == 'posix', 'POSIX subprocess and signal tests require POSIX')
    def test_cli_in_process_boundary_uses_offline_parser_and_redacts_worker(self):
        # Separate interpreter runs main and its own fresh worker(s); no mocks are
        # inherited from this test process, nor are the ambient fake secrets.
        result = subprocess.run(
            [sys.executable, '-B', '-c',
             'from DataFetcher.YahooMinuteBars import main; '
             f'raise SystemExit(main(["BAD", "BADMETA", "AAPL", "--seconds", "15", "--max-retries", "0"], '
             f'provider={FIXTURES + "cli_provider"!r}))'],
            cwd=ROOT, env={**os.environ, 'BTE_MINUTE_TEST_SECRET': 'fake-env-secret'},
            capture_output=True, text=True, check=True, timeout=25,
        )
        self.assertEqual(result.stderr, '')
        rows = [json.loads(line) for line in result.stdout.splitlines()]
        self.assertEqual([row['status'] for row in rows],
                         ['failed', 'exhausted', 'failed', 'exhausted', 'received', 'unknown', 'unknown'])
        self.assertEqual([(row['close'], row['volume']) for row in rows[5:]], [(10, None), (20, None)])
        self.assertTrue(all(row['requested_interval'] == '1m' and row['interval_provenance'] == 'unknown'
                            and 'normalized' in row['source'] for row in rows[5:]))
        self.assertEqual([row['provider_timestamp'] for row in rows[5:]],
                         ['2026-11-23T14:30:00+00:00', '2026-11-23T14:31:00+00:00'])

    @unittest.skipUnless(os.name == 'posix', 'POSIX subprocess and signal tests require POSIX')
    def test_kill_and_reap_handles_already_exited_session_leader(self):
        child = subprocess.Popen(
            [sys.executable, '-B', '-c', 'pass'],
            start_new_session=True,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        # Wait until the leader becomes a zombie without reaping it; Darwin
        # killpg() raises EPERM on exited session leaders.
        deadline = time.monotonic() + 3.0
        while time.monotonic() < deadline:
            if hasattr(os, 'waitid'):
                info = os.waitid(os.P_PID, child.pid, os.WEXITED | os.WNOHANG | os.WNOWAIT)
                if info is not None:
                    break
            time.sleep(0.01)
        minute._kill_and_reap(child)
        self.assertIsNotNone(child.returncode)
        with self.assertRaises(ProcessLookupError):
            os.kill(child.pid, 0)

    def test_yahoo_history_supports_hourly_5d_and_60m_granularity(self):
        import yfinance as yf

        captured = {}

        class FakeTicker:
            history_metadata = {'symbol': 'AAPL', 'dataGranularity': '60m'}

            def __init__(self, symbol):
                captured['symbol'] = symbol

            def history(self, **kwargs):
                captured.update(kwargs)
                return frame(150.0, '2026-11-23T14:30:00+00:00', volume=100)

        with patch.object(yf, 'Ticker', FakeTicker):
            result = minute.yahoo_history('AAPL', 7.5, bar_interval='1h')
        self.assertEqual(
            captured,
            {
                'symbol': 'AAPL',
                'period': '5d',
                'interval': '1h',
                'auto_adjust': False,
                'back_adjust': False,
                'repair': False,
                'prepost': False,
                'timeout': 7.5,
                'raise_errors': True,
            },
        )
        self.assertEqual(result.attrs['dataGranularity'], '60m')

    @unittest.skipUnless(os.name == 'posix', 'POSIX subprocess and signal tests require POSIX')
    def test_cli_1h_option_and_error_detail_redaction(self):
        async def run_check():
            statuses = []
            bars = []
            with self.assertRaises(minute.PollExhausted):
                await minute.monitor(
                    ['BAD'],
                    bars.append,
                    on_status=statuses.append,
                    provider=FIXTURES + 'cli_provider',
                    interval=10.0,
                    timeout=5.0,
                    max_retries=0,
                    bar_interval='1h',
                    include_error_detail=True,
                )
            return statuses

        statuses = asyncio.run(run_check())
        self.assertEqual([s['status'] for s in statuses], ['failed', 'exhausted'])
        self.assertEqual([s['detail'] for s in statuses], ['provider_error', 'provider_error'])
        self.assertNotIn('secret', json.dumps(statuses))


if __name__ == '__main__':
    unittest.main()

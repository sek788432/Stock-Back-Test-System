import asyncio
import base64
import importlib.metadata
import json
import os
import signal
import subprocess
import sys
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[3]))
from DataFetcher.YahooStream import StreamExhausted, stream, _observation
import DataFetcher.YahooStream as yahoo_stream


class Socket:
    def __init__(self, messages):
        self.messages = iter(messages)
        self.sent = []
        self.closed = False

    async def send(self, message):
        self.sent.append(message)

    async def recv(self):
        try:
            value = next(self.messages)
        except StopIteration:
            raise ConnectionError('closed')
        if isinstance(value, Exception):
            raise value
        return value

    async def close(self):
        self.closed = True


class StreamTests(unittest.IsolatedAsyncioTestCase):
    async def test_loopback_real_decoder_cli_reconnect_and_timeout(self):
        try:
            version = importlib.metadata.version('yfinance')
            from yfinance.live import PricingData
            from websockets.asyncio.server import serve
        except (ImportError, importlib.metadata.PackageNotFoundError):
            self.skipTest('pinned yfinance and websockets are not installed')
        if version != '1.8.0':
            self.skipTest('requires yfinance 1.8.0')
        subscriptions = []
        disconnected = asyncio.Event()
        async def handler(ws):
            subscriptions.append(json.loads(await ws.recv()))
            message = PricingData(id='A', price=float(len(subscriptions)), time=len(subscriptions))
            await ws.send(json.dumps({'message': base64.b64encode(message.SerializeToString()).decode()}))
            if len(subscriptions) == 1:
                await ws.close()
            else:
                await ws.wait_closed()
                disconnected.set()
        async with serve(handler, '127.0.0.1', 0) as server:
            port = server.sockets[0].getsockname()[1]
            code = """import sys
import DataFetcher.YahooStream as m
from yfinance.live import async_connect
async def local():
    return await async_connect(sys.argv[1])
m._connect = local
raise SystemExit(m.main(['A', '--seconds', '2']))
"""
            env = dict(os.environ, PYTHONPATH=str(Path(__file__).resolve().parents[3]))
            proc = await asyncio.create_subprocess_exec(
                sys.executable, '-c', code, f'ws://127.0.0.1:{port}',
                stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE, env=env)
            stdout, stderr = await asyncio.wait_for(proc.communicate(), 8)
            await asyncio.wait_for(disconnected.wait(), 2)
        self.assertEqual(proc.returncode, 0, stderr.decode())
        rows = [json.loads(line) for line in stdout.splitlines()]
        self.assertEqual([row['price'] for row in rows if 'price' in row], [1, 2])
        self.assertEqual([row['status'] for row in rows if 'symbol' not in row],
                         ['connected', 'disconnected', 'reconnecting', 'connected'])
        self.assertEqual(subscriptions, [{'subscribe': ['A']}, {'subscribe': ['A']}])

    async def test_outlier_watermark_expires(self):
        last = {}
        with patch.object(yahoo_stream, '_monotonic', side_effect=[0, 29, 30]):
            self.assertIsNotNone(_observation({'id': 'A', 'price': 1, 'time': '999999999999'}, ('A',), last))
            self.assertIsNone(_observation({'id': 'A', 'price': 2, 'time': '10'}, ('A',), last))
            self.assertIsNotNone(_observation({'id': 'A', 'price': 2, 'time': '10'}, ('A',), last))

    async def test_none_receive_reconnects_and_cancels(self):
        class EmptySocket(Socket):
            async def recv(self):
                return None
        attempts = []
        async def connect():
            attempts.append(1)
            return EmptySocket([])
        with self.assertRaises(StreamExhausted):
            await asyncio.wait_for(stream(['A'], lambda x: None, connector=connect,
                                          max_retries=2, backoff=0), 1)
        self.assertEqual(len(attempts), 3)
        task = asyncio.create_task(stream(['A'], lambda x: None, connector=connect,
                                          max_retries=100, backoff=1))
        await asyncio.sleep(0.01)
        task.cancel()
        with self.assertRaises(asyncio.CancelledError):
            await asyncio.wait_for(task, 1)

    async def test_refresh_under_constant_malformed_frames(self):
        class NoisySocket(Socket):
            async def recv(self):
                await asyncio.sleep(0.001)
                return 'bad'
        socket = NoisySocket([])
        async def connect():
            return socket
        with patch.object(yahoo_stream, '_REFRESH_SECONDS', 0.01):
            task = asyncio.create_task(stream(['A'], lambda x: None, connector=connect))
            await asyncio.sleep(0.04)
            task.cancel()
            with self.assertRaises(asyncio.CancelledError):
                await task
        self.assertGreaterEqual(len(socket.sent), 2)

    async def test_immediate_invalid_frames_are_throttled_and_cancellable(self):
        class NoisySocket(Socket):
            def __init__(self):
                super().__init__([])
                self.receives = 0

            async def recv(self):
                self.receives += 1
                if self.receives > 100:
                    raise ConnectionError('invalid-frame rate unbounded')
                return 'bad'

        for decoder in (lambda raw: {}, lambda raw: json.loads(raw)):
            with self.subTest(decoder=decoder):
                socket = NoisySocket()
                async def connect():
                    return socket
                with patch.object(yahoo_stream, '_REFRESH_SECONDS', 0.01):
                    task = asyncio.create_task(stream(['A'], lambda x: None,
                        connector=connect, decoder=decoder, max_retries=0))
                    await asyncio.sleep(0.06)
                    self.assertFalse(task.done(), 'stream exhausted before timer ran')
                    task.cancel()
                    with self.assertRaises(asyncio.CancelledError):
                        await asyncio.wait_for(task, 1)
                self.assertGreaterEqual(len(socket.sent), 2)
                self.assertLessEqual(socket.receives, 100)
                self.assertTrue(socket.closed)

    async def test_filter_and_reconnect(self):
        first = Socket([{'id': 'A', 'price': 1, 'time': '10'},
                        {'id': 'A', 'price': 1, 'time': '10'},
                        {'id': 'A', 'price': 3, 'time': '9'},
                        {'id': 'B', 'price': 2}, {'id': 'A', 'price': None}])
        second = Socket([{'id': 'A', 'price': 4, 'time': '11'}])
        sockets = iter([first, second])
        async def connect():
            return next(sockets)
        received = []
        async def consume(item):
            received.append(item)
            if len(received) == 3:
                raise asyncio.CancelledError
        with self.assertRaises(asyncio.CancelledError):
            await stream(['A', 'B'], consume, connector=connect, decoder=lambda x: x,
                         max_retries=1, backoff=0)
        self.assertEqual([(x.symbol, x.price, x.provider_timestamp) for x in received],
                         [('A', 1.0, '10'), ('B', 2.0, None), ('A', 4.0, '11')])
        self.assertEqual(first.sent, second.sent)
        self.assertTrue(first.closed and second.closed)

    async def test_retries_bounded(self):
        attempts = []
        async def connect():
            attempts.append(1)
            raise OSError('sensitive')
        with self.assertRaises(StreamExhausted):
            await stream(['A'], lambda x: None, connector=connect, max_retries=2, backoff=0)
        self.assertEqual(len(attempts), 3)

    async def test_bad_payloads_same_timestamp_and_missing_timestamp(self):
        socket = Socket([{'id': 'C', 'price': 5},
                         {'id': 'A', 'price': float('nan')},
                         {'id': 'A', 'price': 0},
                         {'id': 'A', 'price': 1, 'time': 'bad'},
                         {'id': 'A', 'price': 1, 'time': '10'},
                         {'id': 'A', 'price': 2, 'time': '10'},
                         {'id': 'A', 'price': 3},
                         {'id': 'A', 'price': 4, 'time': '9'}])
        async def connect():
            return socket
        items, statuses = [], []
        with self.assertRaises(StreamExhausted):
            await stream(['A'], items.append, on_status=statuses.append,
                         connector=connect, decoder=lambda x: x, max_retries=0)
        self.assertEqual([x.price for x in items], [1, 2, 3])
        self.assertEqual(statuses, ['connected', 'disconnected', 'exhausted'])
        self.assertTrue(socket.closed)

    async def test_consumer_error_propagates_and_closes(self):
        socket = Socket([{'id': 'A', 'price': 1}])
        async def connect():
            return socket
        def consume(item):
            raise ValueError('consumer failure')
        with self.assertRaisesRegex(ValueError, 'consumer failure'):
            await stream(['A'], consume, connector=connect, decoder=lambda x: x)
        self.assertTrue(socket.closed)

    async def test_cancellation_during_receive_closes(self):
        started = asyncio.Event()
        class WaitingSocket(Socket):
            async def recv(self):
                started.set()
                await asyncio.Event().wait()
        socket = WaitingSocket([])
        async def connect():
            return socket
        task = asyncio.create_task(stream(['A'], lambda item: None, connector=connect))
        await started.wait()
        task.cancel()
        with self.assertRaises(asyncio.CancelledError):
            await task
        self.assertTrue(socket.closed)

    async def test_argument_validation(self):
        for symbols, retries, delay in [([], 0, 0), ('A', 0, 0), (['A'], -1, 0),
                                         (['A'], 0, -1), (['A'], 0, float('inf'))]:
            with self.subTest(symbols=symbols, retries=retries, delay=delay):
                with self.assertRaises(ValueError):
                    await stream(symbols, lambda x: None, max_retries=retries, backoff=delay)
        with self.assertRaises(ValueError):
            await stream(['A'], lambda x: None, stale_seconds=0)
        with self.assertRaises(ValueError):
            await stream(['A'], lambda x: None, stale_seconds=float('nan'))

    async def test_extended_fields_and_session_decoding(self):
        last = {}
        item = _observation(
            {
                'id': 'AAPL',
                'price': 210.5,
                'change': 3.25,
                'change_percent': 1.57,
                'time': '1766970000000',
                'day_volume': '12345678',
                'market_hours': 1,
            },
            ('AAPL',),
            last,
        )
        self.assertIsNotNone(item)
        self.assertEqual(item.price, 210.5)
        self.assertEqual(item.change, 3.25)
        self.assertEqual(item.change_percent, 1.57)
        self.assertEqual(item.timestamp_ms, 1766970000000)
        self.assertEqual(item.provider_timestamp, '1766970000000')
        self.assertEqual(item.day_volume, 12345678)
        self.assertEqual(item.session, 'regular')

        invalid_extras = _observation(
            {
                'id': 'AAPL',
                'price': 210.0,
                'change': float('nan'),
                'change_percent': True,
                'time': '10',
                'day_volume': '-5',
                'market_hours': 99,
            },
            ('AAPL',),
            {},
        )
        self.assertIsNotNone(invalid_extras)
        self.assertIsNone(invalid_extras.change)
        self.assertIsNone(invalid_extras.change_percent)
        self.assertIsNone(invalid_extras.timestamp_ms)
        self.assertIsNone(invalid_extras.day_volume)
        self.assertEqual(invalid_extras.session, 'unknown')

    async def test_stale_status_emitted_once_until_fresh_observation(self):
        first_stale = asyncio.Event()
        second_stale = asyncio.Event()
        statuses = []

        def on_status(status):
            statuses.append(status)
            if status == 'stale':
                (first_stale if statuses.count('stale') == 1 else second_stale).set()

        class QuietThenFreshSocket(Socket):
            def __init__(self):
                super().__init__([])
                self.delivered = False

            async def recv(self):
                if not self.delivered:
                    await first_stale.wait()
                    self.delivered = True
                    return {'id': 'A', 'price': 10.0, 'time': '100'}
                await second_stale.wait()
                raise ConnectionError('done')

        socket = QuietThenFreshSocket()

        async def connect():
            return socket

        items = []
        with self.assertRaises(StreamExhausted):
            await stream(
                ['A'],
                items.append,
                on_status=on_status,
                connector=connect,
                decoder=lambda raw: raw,
                max_retries=0,
                stale_seconds=0.05,
            )
        self.assertEqual(statuses.count('stale'), 2)
        self.assertEqual(len(items), 1)
        self.assertTrue(socket.closed)

    @unittest.skipUnless(os.name == 'posix', 'POSIX subprocess and signal tests require POSIX')
    def test_cli_sigterm_returns_143(self):
        code = """
import asyncio
import DataFetcher.YahooStream as m
class Waiting:
    async def send(self, msg):
        pass
    async def recv(self):
        await asyncio.Event().wait()
    async def close(self):
        pass
async def connect():
    return Waiting()
m._connect = connect
raise SystemExit(m.main(['AAPL']))
"""
        env = dict(os.environ, PYTHONPATH=str(Path(__file__).resolve().parents[3]))
        proc = subprocess.Popen(
            [sys.executable, '-B', '-c', code],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            env=env,
            text=True,
        )
        try:
            line = proc.stdout.readline()
            self.assertEqual(json.loads(line), {'status': 'connected'})
            os.kill(proc.pid, signal.SIGTERM)
            self.assertEqual(proc.wait(timeout=5), 143)
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait()
            proc.stdout.close()
            proc.stderr.close()

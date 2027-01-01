"""Developer-only Yahoo WebSocket observations; never writes historical data."""
from __future__ import annotations

import argparse
import asyncio
import base64
from dataclasses import asdict, dataclass
from datetime import datetime, timezone
import inspect
import json
import math
import os
import re
import signal
from threading import current_thread, main_thread
import time

_REFRESH_SECONDS = 30
_WATERMARK_SECONDS = 30
_MIN_EPOCH_MILLIS = 100_000_000_000
_MAX_EPOCH_MILLIS = 1_000_000_000_000_000
_SESSION_LABELS = {
    0: 'pre_market',
    1: 'regular',
    2: 'post_market',
    3: 'extended',
    4: 'overnight',
    'PRE_MARKET': 'pre_market',
    'REGULAR_MARKET': 'regular',
    'POST_MARKET': 'post_market',
    'EXTENDED_HOURS_MARKET': 'extended',
    'OVERNIGHT_MARKET': 'overnight',
}
_monotonic = time.monotonic


@dataclass(frozen=True)
class Observation:
    symbol: str
    price: float
    provider_timestamp: str | None
    received_at: str
    provenance: str = 'yahoo_finance_websocket_via_yfinance'
    status: str = 'observed_unverified'
    provider_timestamp_unit: str = 'unknown'
    change: float | None = None
    change_percent: float | None = None
    timestamp_ms: int | None = None
    day_volume: int | None = None
    session: str = 'unknown'


class StreamExhausted(RuntimeError):
    """Connection attempts exhausted; exception details are intentionally omitted."""


def _decode(raw):
    # Use the pinned yfinance protobuf type, but own the receive/retry loop:
    # yfinance's listen() catches cancellation and handles reconnect internally.
    from google.protobuf.json_format import MessageToDict
    from yfinance.live import PricingData

    envelope = json.loads(raw)
    payload = base64.b64decode(envelope['message'], validate=True)
    message = PricingData()
    message.ParseFromString(payload)
    return MessageToDict(message, preserving_proto_field_name=True)


async def _connect():
    from yfinance.live import async_connect

    return await async_connect('wss://streamer.finance.yahoo.com/?version=2')


def _optional_float(value) -> float | None:
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        return None
    result = float(value)
    return result if math.isfinite(result) else None


def _optional_nonnegative_int(value) -> int | None:
    if isinstance(value, bool):
        return None
    if isinstance(value, int):
        return value if value >= 0 else None
    if isinstance(value, str) and value.isascii() and value.isdigit():
        return int(value)
    return None


def _session_label(value) -> str:
    if isinstance(value, bool) or value is None:
        return 'unknown'
    return _SESSION_LABELS.get(value, 'unknown')


def _observation(message, symbols, last):
    if not isinstance(message, dict):
        return None
    symbol = message.get('id')
    if not isinstance(symbol, str) or symbol not in symbols:
        return None
    price = message.get('price')
    if isinstance(price, bool) or not isinstance(price, (int, float)):
        return None
    if not math.isfinite(price) or price <= 0:
        return None
    timestamp = message.get('time')
    timestamp_ms: int | None = None
    if timestamp is not None:
        if isinstance(timestamp, bool) or not isinstance(timestamp, (str, int)):
            return None
        timestamp = str(timestamp)
        if not timestamp.isascii() or not timestamp.isdigit() or int(timestamp) <= 0:
            return None
        parsed_ts = int(timestamp)
        if _MIN_EPOCH_MILLIS <= parsed_ts <= _MAX_EPOCH_MILLIS:
            timestamp_ms = parsed_ts
    now = _monotonic()
    prior = last.get(symbol)
    if prior is not None and now - prior[2] >= _WATERMARK_SECONDS:
        prior = None
    if timestamp is not None and prior is not None:
        old_time, old_price, _ = prior
        if int(timestamp) < int(old_time):
            return None
        if int(timestamp) == int(old_time) and price == old_price:
            return None
    if timestamp is not None:
        last[symbol] = (timestamp, price, now)
    change = _optional_float(message.get('change'))
    change_percent = _optional_float(message.get('change_percent'))
    day_volume = _optional_nonnegative_int(message.get('day_volume'))
    session = _session_label(message.get('market_hours'))
    return Observation(
        symbol,
        float(price),
        timestamp,
        datetime.now(timezone.utc).isoformat(),
        change=change,
        change_percent=change_percent,
        timestamp_ms=timestamp_ms,
        day_volume=day_volume,
        session=session,
    )


async def _call(callback, value):
    if callback is not None:
        result = callback(value)
        if inspect.isawaitable(result):
            await result


async def stream(
    symbols,
    callback,
    *,
    on_status=None,
    max_retries=3,
    backoff=1.0,
    stale_seconds: float | None = None,
    connector=None,
    decoder=None,
):
    """Consume until cancelled; callback/status may be sync or async.

    connector and decoder are injectable for offline tests. Consumer exceptions
    propagate, rather than being treated as network failures. max_retries counts
    consecutive connection failures after the initial attempt.
    """
    if isinstance(symbols, str):
        raise ValueError('symbols must be a sequence, not a string')
    symbols = tuple(dict.fromkeys(symbols))
    if not symbols or any(
        not isinstance(s, str) or not re.fullmatch(r'[A-Za-z0-9.^=_-]+', s)
        for s in symbols
    ):
        raise ValueError('provide one or more valid Yahoo symbols')
    if isinstance(max_retries, bool) or not isinstance(max_retries, int) or max_retries < 0:
        raise ValueError('max_retries must be a nonnegative integer')
    if (
        isinstance(backoff, bool)
        or not isinstance(backoff, (int, float))
        or not math.isfinite(backoff)
        or backoff < 0
    ):
        raise ValueError('backoff must be a finite nonnegative number')
    if stale_seconds is not None and (
        isinstance(stale_seconds, bool)
        or not isinstance(stale_seconds, (int, float))
        or not math.isfinite(stale_seconds)
        or stale_seconds <= 0
    ):
        raise ValueError('stale_seconds must be a positive finite number')
    if not callable(callback):
        raise ValueError('callback must be callable')
    connector = connector or _connect
    decoder = decoder or _decode
    subscribed = json.dumps({'subscribe': list(symbols)}, separators=(',', ':'))
    last = {}
    failures = 0
    while True:
        ws = None
        try:
            try:
                ws = await asyncio.wait_for(connector(), timeout=15)
                await asyncio.wait_for(ws.send(subscribed), timeout=15)
            except Exception as exc:
                raise _ConnectionFailure from exc
            await _call(on_status, 'connected')
            loop = asyncio.get_running_loop()
            refresh_at = loop.time() + _REFRESH_SECONDS
            last_observation_at = _monotonic()
            stale_reported = False
            while True:
                now_loop = loop.time()
                refresh_remaining = refresh_at - now_loop
                if refresh_remaining <= 0:
                    try:
                        await asyncio.wait_for(ws.send(subscribed), timeout=15)
                    except Exception as exc:
                        raise _ConnectionFailure from exc
                    refresh_at = loop.time() + _REFRESH_SECONDS
                    continue
                wait_budget = refresh_remaining
                if stale_seconds is not None and not stale_reported:
                    stale_remaining = stale_seconds - (_monotonic() - last_observation_at)
                    if stale_remaining <= 0:
                        stale_reported = True
                        await _call(on_status, 'stale')
                        continue
                    wait_budget = min(wait_budget, stale_remaining)
                try:
                    raw = await asyncio.wait_for(ws.recv(), timeout=wait_budget)
                except TimeoutError:
                    continue
                except Exception as exc:
                    # websocket libraries expose several transport exception types.
                    raise _ConnectionFailure from exc
                if raw is None:
                    raise _ConnectionFailure
                try:
                    message = decoder(raw)
                    item = _observation(message, symbols, last)
                except Exception:
                    item = None
                if item is None:
                    # A buffered or faulty peer can return discarded frames instantly.
                    # Yield with a real delay to bound CPU and preserve cancellation.
                    await asyncio.sleep(0.01)
                    continue
                failures = 0
                last_observation_at = _monotonic()
                stale_reported = False
                await _call(callback, item)
        except _ConnectionFailure:
            failures += 1
            await _call(on_status, 'disconnected')
            if failures > max_retries:
                await _call(on_status, 'exhausted')
                raise StreamExhausted('Yahoo stream connection retries exhausted') from None
        finally:
            if ws is not None:
                try:
                    await asyncio.wait_for(ws.close(), timeout=5)
                except Exception:
                    pass
        await _call(on_status, 'reconnecting')
        await asyncio.sleep(min(backoff * (2 ** min(failures - 1, 20)), 30))


class _ConnectionFailure(Exception):
    pass


def main(argv=None):
    parser = argparse.ArgumentParser(
        description='Observe unverified Yahoo WebSocket updates (no database writes).'
    )
    parser.add_argument('symbols', nargs='+')
    parser.add_argument(
        '--seconds',
        type=float,
        default=None,
        help='Stop after this many seconds (default: until interrupted)',
    )
    parser.add_argument('--max-retries', type=int, default=3)
    parser.add_argument('--stale-seconds', type=float, default=None)
    args = parser.parse_args(argv)
    if args.seconds is not None and (not math.isfinite(args.seconds) or args.seconds <= 0):
        parser.error('--seconds must be positive and finite')
    if args.stale_seconds is not None and (
        not math.isfinite(args.stale_seconds) or args.stale_seconds <= 0
    ):
        parser.error('--stale-seconds must be positive and finite')

    async def run():
        task = asyncio.current_task()
        assert task is not None
        loop = asyncio.get_running_loop()
        received_signal = None
        previous = {}

        def stop(signum, _frame):
            nonlocal received_signal
            if received_signal is None:
                received_signal = signum
                loop.call_soon_threadsafe(task.cancel)

        try:
            if os.name == 'posix' and current_thread() is main_thread():
                for signum in (signal.SIGINT, signal.SIGTERM):
                    previous[signum] = signal.getsignal(signum)
                    signal.signal(signum, stop)

            async def observe(item):
                print(json.dumps(asdict(item)), flush=True)

            async def status(value):
                print(json.dumps({'status': value}), flush=True)

            operation = stream(
                args.symbols,
                observe,
                on_status=status,
                max_retries=args.max_retries,
                stale_seconds=args.stale_seconds,
            )
            try:
                if args.seconds is None:
                    await operation
                else:
                    await asyncio.wait_for(operation, args.seconds)
            except TimeoutError:
                pass
            except asyncio.CancelledError:
                if received_signal is None:
                    raise
            return 128 + signal.SIGTERM if received_signal == signal.SIGTERM else 0
        finally:
            for signum, handler in previous.items():
                signal.signal(signum, handler)

    try:
        return asyncio.run(run())
    except KeyboardInterrupt:
        return 0
    except (StreamExhausted, ValueError) as exc:
        parser.exit(1, f'{exc}\n')


if __name__ == '__main__':
    raise SystemExit(main())

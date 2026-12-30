"""Research-only dual-track Yahoo monitor: WSS tick previews + 1h/1m HTTP OHLCV bars."""
from __future__ import annotations

import argparse
import asyncio
from datetime import datetime, timezone
import inspect
import json
import math
import os
import signal
import socket
import struct
from threading import current_thread, main_thread
import time

if __package__:
    from . import YahooMinuteBars as minute_bars
    from . import YahooStream as yahoo_stream
    from .YahooMinuteBarsParser import (
        Bar,
        PollExhausted,
        _MAX_REPLY,
        _number,
        validate_bar_interval,
        validate_monitor_parameters,
    )
else:
    import YahooMinuteBars as minute_bars
    import YahooStream as yahoo_stream
    from YahooMinuteBarsParser import (
        Bar,
        PollExhausted,
        _MAX_REPLY,
        _number,
        validate_bar_interval,
        validate_monitor_parameters,
    )

SCHEMA_VERSION = 1
EVENT_WSS_TICK_PREVIEW = 'wss_tick_preview'
EVENT_HTTP_1M_BAR = 'http_1m_bar'
EVENT_TRACK_STATUS = 'track_status'
TRACK_WSS = 'wss'
TRACK_HTTP_1M = 'http_1m'
TRACK_MONITOR = 'monitor'

_monotonic = time.monotonic


class DualTrackExhausted(RuntimeError):
    """Both WSS and HTTP bar tracks exhausted their retry budgets."""


async def _call(handler, payload: dict) -> None:
    if handler is not None:
        result = handler(payload)
        if inspect.isawaitable(result):
            await result


def _utc_now_iso() -> str:
    return datetime.now(timezone.utc).isoformat()


def format_wss_tick_event(observation: yahoo_stream.Observation) -> dict:
    return {
        'schema_version': SCHEMA_VERSION,
        'event_type': EVENT_WSS_TICK_PREVIEW,
        'track': TRACK_WSS,
        'symbol': observation.symbol,
        'price': observation.price,
        'change': observation.change,
        'change_percent': observation.change_percent,
        'timestamp_ms': observation.timestamp_ms,
        'provider_timestamp': observation.provider_timestamp,
        'provider_timestamp_unit': observation.provider_timestamp_unit,
        'day_volume': observation.day_volume,
        'session': observation.session,
        'received_at': observation.received_at,
        'provenance': observation.provenance,
        'status': observation.status,
        'is_final_ohlcv': False,
    }


def format_http_bar_event(bar: Bar) -> dict:
    return {
        'schema_version': SCHEMA_VERSION,
        'event_type': EVENT_HTTP_1M_BAR,
        'track': TRACK_HTTP_1M,
        'symbol': bar.symbol,
        'open': bar.open,
        'high': bar.high,
        'low': bar.low,
        'close': bar.close,
        'volume': bar.volume,
        'provider_timestamp': bar.provider_timestamp.isoformat(),
        'observed_at': bar.observed_at.isoformat(),
        'source': bar.source,
        'requested_interval': bar.requested_interval,
        'bar_interval': bar.requested_interval,
        'interval_provenance': bar.interval_provenance,
        'status': bar.status,
        'symbol_identity': bar.symbol_identity,
        'change': bar.change,
        'is_final_ohlcv': False,
    }


def format_track_status_event(
    track: str,
    status: str,
    *,
    symbol: str | None = None,
    detail: str | None = None,
    attempt: int | None = None,
    rows: int | None = None,
    observed_at: str | None = None,
    bar_interval: str | None = None,
) -> dict:
    payload = {
        'schema_version': SCHEMA_VERSION,
        'event_type': EVENT_TRACK_STATUS,
        'track': track,
        'symbol': symbol,
        'status': status,
        'detail': detail,
        'attempt': attempt,
        'rows': rows,
        'observed_at': observed_at or _utc_now_iso(),
    }
    if bar_interval is not None:
        payload['bar_interval'] = bar_interval
    return payload


async def run_dual_track(
    symbols,
    emit,
    *,
    provider=None,
    connector=None,
    decoder=None,
    bar_interval: str = '1h',
    interval: float = 60.0,
    timeout: float = 10.0,
    max_retries: int = 2,
    wss_max_retries: int = 3,
    wss_backoff: float = 1.0,
    stale_seconds: float = 90.0,
    cache_size: int = 10000,
) -> None:
    """Run WSS tick preview and 1h/1m HTTP OHLCV polling with fault isolation."""
    validated_bar_interval = validate_bar_interval(bar_interval)
    validated_symbols, validated_interval, validated_timeout = validate_monitor_parameters(
        symbols,
        interval=interval,
        timeout=timeout,
        max_retries=max_retries,
        cache_size=cache_size,
    )
    validated_stale = _number(stale_seconds)
    if validated_stale is None:
        raise ValueError('stale_seconds must be a positive finite number')
    if (
        isinstance(wss_max_retries, bool)
        or not isinstance(wss_max_retries, int)
        or wss_max_retries < 0
    ):
        raise ValueError('wss_max_retries must be a nonnegative integer')
    if (
        isinstance(wss_backoff, bool)
        or not isinstance(wss_backoff, (int, float))
        or not math.isfinite(wss_backoff)
        or wss_backoff < 0
    ):
        raise ValueError('wss_backoff must be a finite nonnegative number')

    http_stale_threshold = max(2.0 * validated_interval, validated_stale)
    now_mono = _monotonic()
    track_alive = {TRACK_WSS: True, TRACK_HTTP_1M: True}
    track_last_seen = {TRACK_WSS: now_mono, TRACK_HTTP_1M: now_mono}
    track_stale_reported = {TRACK_WSS: False, TRACK_HTTP_1M: False}

    await _call(
        emit,
        format_track_status_event(
            TRACK_MONITOR,
            'started',
            detail=f'symbols={",".join(validated_symbols)};bar_interval={validated_bar_interval}',
            bar_interval=validated_bar_interval,
        ),
    )

    async def on_wss_observation(obs: yahoo_stream.Observation) -> None:
        track_last_seen[TRACK_WSS] = _monotonic()
        track_stale_reported[TRACK_WSS] = False
        await _call(emit, format_wss_tick_event(obs))

    async def on_wss_status(status: str) -> None:
        if status == 'stale':
            if track_stale_reported[TRACK_WSS]:
                return
            track_stale_reported[TRACK_WSS] = True
        await _call(emit, format_track_status_event(TRACK_WSS, status))

    async def on_http_bar(bar: Bar) -> None:
        track_last_seen[TRACK_HTTP_1M] = _monotonic()
        track_stale_reported[TRACK_HTTP_1M] = False
        await _call(emit, format_http_bar_event(bar))

    async def on_http_status(payload: dict) -> None:
        status = str(payload.get('status', 'unknown'))
        if status == 'received':
            track_last_seen[TRACK_HTTP_1M] = _monotonic()
            track_stale_reported[TRACK_HTTP_1M] = False
        await _call(
            emit,
            format_track_status_event(
                TRACK_HTTP_1M,
                status,
                symbol=payload.get('symbol'),
                detail=payload.get('detail'),
                attempt=payload.get('attempt'),
                rows=payload.get('rows'),
                observed_at=payload.get('observed_at'),
                bar_interval=validated_bar_interval,
            ),
        )

    async def run_wss_track() -> None:
        try:
            await yahoo_stream.stream(
                validated_symbols,
                on_wss_observation,
                on_status=on_wss_status,
                max_retries=wss_max_retries,
                backoff=wss_backoff,
                stale_seconds=validated_stale,
                connector=connector,
                decoder=decoder,
            )
        except yahoo_stream.StreamExhausted:
            track_alive[TRACK_WSS] = False
            detail = (
                f'wss_exhausted_http_{validated_bar_interval}_active'
                if track_alive[TRACK_HTTP_1M]
                else 'both_tracks_exhausted'
            )
            await _call(
                emit,
                format_track_status_event(
                    TRACK_WSS,
                    'degraded',
                    detail=detail,
                    bar_interval=validated_bar_interval,
                ),
            )

    async def run_http_track() -> None:
        try:
            await minute_bars.monitor(
                validated_symbols,
                on_http_bar,
                on_status=on_http_status,
                provider=provider,
                interval=validated_interval,
                timeout=validated_timeout,
                max_retries=max_retries,
                cache_size=cache_size,
                bar_interval=validated_bar_interval,
                include_error_detail=True,
            )
        except PollExhausted:
            track_alive[TRACK_HTTP_1M] = False
            detail = (
                f'http_{validated_bar_interval}_exhausted_wss_active'
                if track_alive[TRACK_WSS]
                else 'both_tracks_exhausted'
            )
            await _call(
                emit,
                format_track_status_event(
                    TRACK_HTTP_1M,
                    'degraded',
                    detail=detail,
                    bar_interval=validated_bar_interval,
                ),
            )

    async def run_stale_watchdog() -> None:
        sleep_step = min(max(validated_stale / 4.0, 0.01), 1.0)
        while track_alive[TRACK_WSS] or track_alive[TRACK_HTTP_1M]:
            await asyncio.sleep(sleep_step)
            current = _monotonic()
            if (
                track_alive[TRACK_WSS]
                and not track_stale_reported[TRACK_WSS]
                and current - track_last_seen[TRACK_WSS] >= validated_stale
            ):
                track_stale_reported[TRACK_WSS] = True
                await _call(
                    emit,
                    format_track_status_event(
                        TRACK_WSS,
                        'stale',
                        detail=f'no_wss_tick_for_{validated_stale:g}s',
                    ),
                )
            if (
                track_alive[TRACK_HTTP_1M]
                and not track_stale_reported[TRACK_HTTP_1M]
                and current - track_last_seen[TRACK_HTTP_1M] >= http_stale_threshold
            ):
                track_stale_reported[TRACK_HTTP_1M] = True
                await _call(
                    emit,
                    format_track_status_event(
                        TRACK_HTTP_1M,
                        'stale',
                        detail=f'no_http_{validated_bar_interval}_bar_for_{http_stale_threshold:g}s',
                        bar_interval=validated_bar_interval,
                    ),
                )

    wss_task = asyncio.create_task(run_wss_track())
    http_task = asyncio.create_task(run_http_track())
    watchdog_task = asyncio.create_task(run_stale_watchdog())
    try:
        await asyncio.gather(wss_task, http_task)
        if not track_alive[TRACK_WSS] and not track_alive[TRACK_HTTP_1M]:
            await _call(
                emit,
                format_track_status_event(
                    TRACK_MONITOR,
                    'exhausted',
                    detail='both_tracks_exhausted',
                    bar_interval=validated_bar_interval,
                ),
            )
            raise DualTrackExhausted(
                f'both WSS and {validated_bar_interval} HTTP tracks exhausted'
            )
    finally:
        for task in (wss_task, http_task, watchdog_task):
            if not task.done():
                task.cancel()
        await asyncio.gather(wss_task, http_task, watchdog_task, return_exceptions=True)


def _encode_event(payload: dict) -> bytes:
    return (json.dumps(payload, allow_nan=False) + '\n').encode('utf-8')


def main(argv=None, *, provider=None, connector=None, decoder=None) -> int:
    class NonBlockingArgumentParser(argparse.ArgumentParser):
        def error(self, message):
            minute_bars._diagnostic(
                f'{self.format_usage().strip()}\n{self.prog}: error: {message}'
            )
            raise SystemExit(2)

    parser = NonBlockingArgumentParser(
        description='Yahoo dual-track research monitor (WSS preview + 1h/1m HTTP OHLCV polling).'
    )
    parser.add_argument('symbols', nargs='+')
    parser.add_argument('--bar-interval', choices=('1h', '1m'), default='1h')
    parser.add_argument('--interval', type=float, default=60.0)
    parser.add_argument('--timeout', type=float, default=10.0)
    parser.add_argument('--max-retries', type=int, default=2)
    parser.add_argument('--wss-max-retries', type=int, default=3)
    parser.add_argument('--wss-backoff', type=float, default=1.0)
    parser.add_argument('--stale-seconds', type=float, default=90.0)
    parser.add_argument('--seconds', type=float, default=None)
    args = parser.parse_args(argv)
    if args.seconds is not None and (not math.isfinite(args.seconds) or args.seconds <= 0):
        parser.error('--seconds must be positive and finite')

    async def run() -> int:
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

            async def output_monitor() -> None:
                if os.name != 'posix':
                    raise ValueError('dual-track workers require POSIX')
                if signal.getsignal(signal.SIGCHLD) == signal.SIG_IGN:
                    raise ValueError('workers require a reapable SIGCHLD disposition')
                reader, writer = socket.socketpair()
                with reader, writer:
                    reader.setblocking(False)
                    spawn = loop.run_in_executor(
                        minute_bars._process_executor,
                        minute_bars._spawn_output,
                        writer.fileno(),
                    )
                    try:
                        await asyncio.shield(spawn)
                        writer.close()

                        output_lock = asyncio.Lock()

                        async def emit(payload: dict) -> None:
                            data = _encode_event(payload)
                            if len(data) > _MAX_REPLY:
                                raise ValueError('output record exceeds size limit')
                            async with output_lock:
                                try:
                                    await loop.sock_sendall(
                                        reader, struct.pack('!I', len(data)) + data
                                    )
                                    if await loop.sock_recv(reader, 1) != b'\x01':
                                        raise ValueError('output failed')
                                except OSError:
                                    raise ValueError('output failed') from None

                        await run_dual_track(
                            args.symbols,
                            emit,
                            provider=provider,
                            connector=connector,
                            decoder=decoder,
                            bar_interval=args.bar_interval,
                            interval=args.interval,
                            timeout=args.timeout,
                            max_retries=args.max_retries,
                            wss_max_retries=args.wss_max_retries,
                            wss_backoff=args.wss_backoff,
                            stale_seconds=args.stale_seconds,
                        )
                    finally:
                        cancelled = await minute_bars._settle(spawn)
                        if spawn.exception() is None:
                            reap = loop.run_in_executor(
                                minute_bars._process_executor,
                                minute_bars._kill_and_reap,
                                spawn.result(),
                            )
                            cancelled |= await minute_bars._settle(reap)
                            reap.result()
                        if cancelled:
                            raise asyncio.CancelledError

            operation = output_monitor()
            try:
                if args.seconds is None:
                    await operation
                else:
                    await asyncio.wait_for(operation, args.seconds)
            except asyncio.TimeoutError:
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
    except (DualTrackExhausted, ValueError) as error:
        minute_bars._diagnostic(error)
        return 1


if __name__ == '__main__':
    raise SystemExit(main())

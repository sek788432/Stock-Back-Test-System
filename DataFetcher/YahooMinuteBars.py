"""Research-only Yahoo bar polling (1m/1h); no database writes or streaming claims."""
from __future__ import annotations

import argparse
import asyncio
from concurrent.futures import ThreadPoolExecutor
from dataclasses import replace
from datetime import datetime, timezone
import importlib
import inspect
import math
import os
from pathlib import Path
import select
import signal
import socket
import struct
import subprocess
import sys
from threading import BoundedSemaphore, current_thread, main_thread

if __package__:
    from .YahooMinuteBarsParser import (
        Bar,
        BarDeduplicationCache,
        PollExhausted,
        _CUSTOM_SOURCE,
        _InvalidSnapshot,
        _MAX_REPLY,
        _MAX_ROWS,
        _OHLCV,
        _ProviderWorkerError,
        _YAHOO_SOURCE,
        _bar_values,
        _bars,
        _check_interval,
        _decode_reply,
        _encode_error_reply,
        _encode_reply,
        _json,
        _number,
        _same_cells,
        classify_provider_error,
        validate_bar_interval,
        validate_monitor_parameters,
        validate_provider_spec,
    )
else:
    from YahooMinuteBarsParser import (
        Bar,
        BarDeduplicationCache,
        PollExhausted,
        _CUSTOM_SOURCE,
        _InvalidSnapshot,
        _MAX_REPLY,
        _MAX_ROWS,
        _OHLCV,
        _ProviderWorkerError,
        _YAHOO_SOURCE,
        _bar_values,
        _bars,
        _check_interval,
        _decode_reply,
        _encode_error_reply,
        _encode_reply,
        _json,
        _number,
        _same_cells,
        classify_provider_error,
        validate_bar_interval,
        validate_monitor_parameters,
        validate_provider_spec,
    )


_WORKER_LIMIT = 4
_REAP_TIMEOUT = 2.0
_worker_slots = BoundedSemaphore(_WORKER_LIMIT)
_process_executor = ThreadPoolExecutor(max_workers=_WORKER_LIMIT, thread_name_prefix='yahoo-minute')


def yahoo_history(symbol: str, timeout: float, *, bar_interval: str = '1m'):
    """Return normalized history; duplicates removed upstream are not observable."""
    import yfinance as yf

    validated_interval = validate_bar_interval(bar_interval)
    period = '5d' if validated_interval == '1h' else '1d'
    ticker = yf.Ticker(symbol)
    frame = ticker.history(
        period=period,
        interval=validated_interval,
        auto_adjust=False,
        back_adjust=False,
        repair=False,
        prepost=False,
        timeout=timeout,
        raise_errors=True,
    )
    metadata = ticker.history_metadata
    provider_symbol = metadata.get('symbol')
    if provider_symbol is not None and (
        not isinstance(provider_symbol, str)
        or not provider_symbol.isascii()
        or provider_symbol.upper() != symbol.upper()
    ):
        raise _InvalidSnapshot('conflicting symbol metadata')
    frame.attrs['symbol_identity'] = 'matched' if provider_symbol is not None else 'unknown'
    frame.attrs['provider_symbol'] = provider_symbol
    granularity = metadata.get('dataGranularity')
    _check_interval(granularity, validated_interval)
    frame.attrs['dataGranularity'] = granularity
    frame.attrs['source'] = _YAHOO_SOURCE
    return frame


async def _call(handler, item):
    if handler is not None:
        result = handler(item)
        if inspect.isawaitable(result):
            await result


def _provider_spec(provider):
    return validate_provider_spec(provider, default_provider=yahoo_history)


def _worker(fd, provider_spec, symbol, timeout, bar_interval='1m'):
    """Private child entrypoint. Only send bounded, projected bar data or allowlisted codes."""
    with socket.socket(fileno=int(fd)) as reply:
        reply.set_inheritable(False)
        # A child whose spawn finishes after cancellation or timeout must not
        # enter the provider. The parent only authorizes an on-time spawn.
        if reply.recv(1) != b'\x01':
            return 1
        try:
            validated_interval = validate_bar_interval(bar_interval)
            if provider_spec:
                module, name = provider_spec.split(':')
                sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
                provider = getattr(importlib.import_module(module), name)
                frame = provider(symbol, float(timeout))
            else:
                frame = yahoo_history(
                    symbol, float(timeout), bar_interval=validated_interval
                )
            observed = datetime.now(timezone.utc)
            bars = _bars(frame, symbol, observed, requested_interval=validated_interval)
            normalized = frame.attrs.get('source') == _YAHOO_SOURCE
            identity = (
                'matched'
                if normalized and frame.attrs.get('provider_symbol') is not None
                else 'unknown'
            )
            payload = _encode_reply(
                observed,
                bars,
                normalized=normalized,
                symbol_identity=identity,
                requested_interval=validated_interval,
            )
        except Exception as error:
            # Forward only a closed-allowlist error code; never raw text or tracebacks.
            try:
                reply.sendall(_encode_error_reply(classify_provider_error(error)))
            except OSError:
                pass
            return 1
        if len(payload) > _MAX_REPLY:
            try:
                reply.sendall(_encode_error_reply('reply_too_large'))
            except OSError:
                pass
            return 1
        reply.sendall(payload)
    return 0


async def _read_reply(reader):
    data = bytearray()
    loop = asyncio.get_running_loop()
    while chunk := await loop.sock_recv(reader, min(65536, _MAX_REPLY + 1 - len(data))):
        data.extend(chunk)
        if len(data) > _MAX_REPLY:
            raise _ProviderWorkerError('reply_too_large')
    return data


def _spawn_worker(fd, provider_spec, symbol, timeout, bar_interval='1m'):
    return subprocess.Popen(
        [
            sys.executable,
            '-B',
            str(Path(__file__).resolve()),
            '--_minute-worker',
            str(fd),
            provider_spec,
            symbol,
            str(timeout),
            bar_interval,
        ],
        stdin=subprocess.DEVNULL,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
        env={'PATH': os.defpath, 'OPENBLAS_NUM_THREADS': '1'},
        start_new_session=True,
        pass_fds=(fd,),
    )


def _kill_and_reap(child):
    # Kill the session's group before reaping the leader so its PID cannot
    # be recycled first. On macOS/Darwin, killpg() raises EPERM when the
    # session leader has already exited as a zombie; fall back to child.kill()
    # and always finish reaping via child.wait().
    try:
        os.killpg(child.pid, signal.SIGKILL)
    except ProcessLookupError:
        pass
    except PermissionError:
        try:
            child.kill()
        except (ProcessLookupError, PermissionError):
            pass
    while True:
        try:
            child.wait(timeout=_REAP_TIMEOUT)
            return
        except subprocess.TimeoutExpired:
            # SIGKILL can be delayed by the kernel (e.g. uninterruptible I/O).
            # Keep ownership and the slot rather than abandon a child or zombie.
            continue


async def _settle(future):
    """Wait for an owned executor operation despite repeated caller cancellation."""
    cancelled = False
    while not future.done():
        try:
            await asyncio.shield(future)
        except asyncio.CancelledError:
            cancelled = True
        except Exception:
            break  # Caller retrieves the outcome.
    return cancelled


async def _request(provider_spec, symbol, timeout, *, bar_interval='1m'):
    validated_interval = validate_bar_interval(bar_interval)
    if not _worker_slots.acquire(blocking=False):
        raise _ProviderWorkerError('worker_capacity_exhausted')
    try:
        loop = asyncio.get_running_loop()
        deadline = loop.time() + timeout
        reader, writer = socket.socketpair()
        with reader, writer:
            reader.setblocking(False)
            spawn = loop.run_in_executor(
                _process_executor,
                _spawn_worker,
                writer.fileno(),
                provider_spec,
                symbol,
                timeout,
                validated_interval,
            )
            try:
                async with asyncio.timeout_at(deadline):
                    await asyncio.shield(spawn)
                    if loop.time() >= deadline:
                        raise TimeoutError
                    writer.close()
                    await loop.sock_sendall(reader, b'\x01')
                    reply = await _read_reply(reader)
            finally:
                # Keep the inherited socket FD and worker slot alive until a
                # pending spawn has resolved and any resulting child is reaped.
                cancelled = await _settle(spawn)
                if spawn.exception() is None:
                    reap = loop.run_in_executor(_process_executor, _kill_and_reap, spawn.result())
                    cancelled |= await _settle(reap)
                    reap.result()
                if cancelled:
                    raise asyncio.CancelledError
        return _decode_reply(reply, symbol, expected_interval=validated_interval)
    except _ProviderWorkerError:
        raise
    except TimeoutError:
        raise TimeoutError('provider timed out') from None
    except (OSError, ValueError, KeyError, TypeError, RecursionError):
        raise ValueError('provider request failed') from None
    finally:
        _worker_slots.release()


async def monitor(
    symbols,
    on_bar,
    *,
    on_status=None,
    provider=None,
    interval=60.0,
    timeout=10.0,
    max_retries=2,
    cache_size=10000,
    bar_interval='1m',
    include_error_detail=False,
):
    """Poll with owned POSIX subprocesses; callbacks may be sync or async."""
    if os.name != 'posix':
        raise ValueError('provider workers require POSIX')
    if signal.getsignal(signal.SIGCHLD) == signal.SIG_IGN:
        raise ValueError('provider workers require a reapable SIGCHLD disposition')
    validated_interval = validate_bar_interval(bar_interval)
    provider_spec = _provider_spec(provider)
    symbols, interval, timeout = validate_monitor_parameters(
        symbols,
        interval=interval,
        timeout=timeout,
        max_retries=max_retries,
        cache_size=cache_size,
    )
    cache = BarDeduplicationCache(cache_size)
    while True:
        cycle = asyncio.get_running_loop().time()
        received = False
        for symbol in symbols:
            last_detail = 'worker_error'
            for attempt in range(max_retries + 1):
                try:
                    observed, bars = await _request(
                        provider_spec,
                        symbol,
                        timeout,
                        bar_interval=validated_interval,
                    )
                except _ProviderWorkerError as error:
                    status = 'failed'
                    last_detail = error.code
                except TimeoutError:
                    status = 'timeout'
                    last_detail = 'provider_timeout'
                except ValueError:
                    status = 'failed'
                    last_detail = 'worker_error'
                else:
                    break
                payload = {'symbol': symbol, 'status': status, 'attempt': attempt + 1}
                if include_error_detail:
                    payload['detail'] = last_detail
                await _call(on_status, payload)
                if attempt < max_retries:
                    await asyncio.sleep(min(2 ** min(attempt, 5), 30))
            else:
                exhausted_payload = {'symbol': symbol, 'status': 'exhausted'}
                if include_error_detail:
                    exhausted_payload['detail'] = last_detail
                await _call(on_status, exhausted_payload)
                continue
            received = True
            await _call(
                on_status,
                {
                    'symbol': symbol,
                    'status': 'received',
                    'rows': len(bars),
                    'observed_at': observed.isoformat(),
                },
            )
            for bar in bars:
                change = cache.classify(symbol, bar)
                if change is None:
                    continue
                await _call(on_bar, replace(bar, change=change))
        if not received:
            raise PollExhausted('all symbols exhausted their provider retry budgets')
        await asyncio.sleep(max(0, interval - (asyncio.get_running_loop().time() - cycle)))


def _output_worker(fd):
    # An isolated process may block on any kind of stdout; the parent can
    # always cancel and reap it. One acknowledged record bounds buffering.
    with socket.socket(fileno=int(fd)) as channel:
        def receive(n):
            data = bytearray()
            while len(data) < n:
                part = channel.recv(n - len(data))
                if not part:
                    return None
                data.extend(part)
            return bytes(data)

        while header := receive(4):
            length = struct.unpack('!I', header)[0]
            if length > _MAX_REPLY:
                return 1
            data = receive(length)
            if data is None:
                return 1
            while data:
                try:
                    written = os.write(1, data)
                except BlockingIOError:
                    select.select([], [1], [])
                    continue
                data = data[written:]
            channel.sendall(b'\x01')
    return 0


def _spawn_output(fd):
    return subprocess.Popen(
        [sys.executable, '-B', str(Path(__file__).resolve()), '--_output-worker', str(fd)],
        stdin=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
        start_new_session=True,
        pass_fds=(fd,),
    )


def _diagnostic(error):
    # Diagnostics are best effort: a full or closed stderr must not stall exit.
    try:
        fd = sys.stderr.fileno()
        blocking = os.get_blocking(fd)
        try:
            os.set_blocking(fd, False)
            os.write(fd, (str(error) + '\n').encode('utf-8')[:512])
        finally:
            os.set_blocking(fd, blocking)
    except (OSError, ValueError, AttributeError):
        pass


def main(argv=None, *, provider=None):
    class NonBlockingArgumentParser(argparse.ArgumentParser):
        def error(self, message):
            _diagnostic(f'{self.format_usage().strip()}\n{self.prog}: error: {message}')
            raise SystemExit(2)

    parser = NonBlockingArgumentParser(description='Yahoo bar research monitor (polling, not streaming).')
    parser.add_argument('symbols', nargs='+')
    parser.add_argument('--bar-interval', choices=('1h', '1m'), default='1m')
    parser.add_argument('--interval', type=float, default=60)
    parser.add_argument('--timeout', type=float, default=10)
    parser.add_argument('--max-retries', type=int, default=2)
    parser.add_argument('--seconds', type=float)
    args = parser.parse_args(argv)
    if args.seconds is not None and (not math.isfinite(args.seconds) or args.seconds <= 0):
        parser.error('--seconds must be positive and finite')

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
            # Python signal handlers can only be installed in the main thread.
            # Embedded worker-thread callers retain their host's signal policy.
            if os.name == 'posix' and current_thread() is main_thread():
                for signum in (signal.SIGINT, signal.SIGTERM):
                    previous[signum] = signal.getsignal(signum)
                    signal.signal(signum, stop)

            async def output_monitor():
                if os.name != 'posix':
                    raise ValueError('provider and output workers require POSIX')
                if signal.getsignal(signal.SIGCHLD) == signal.SIG_IGN:
                    raise ValueError('workers require a reapable SIGCHLD disposition')
                reader, writer = socket.socketpair()
                with reader, writer:
                    reader.setblocking(False)
                    spawn = loop.run_in_executor(_process_executor, _spawn_output, writer.fileno())
                    try:
                        await asyncio.shield(spawn)
                        writer.close()

                        async def emit(item):
                            data = _json(item)
                            if len(data) > _MAX_REPLY:
                                raise ValueError('output record exceeds size limit')
                            try:
                                await loop.sock_sendall(reader, struct.pack('!I', len(data)) + data)
                                if await loop.sock_recv(reader, 1) != b'\x01':
                                    raise ValueError('output failed')
                            except OSError:
                                raise ValueError('output failed') from None

                        await monitor(
                            args.symbols,
                            emit,
                            on_status=emit,
                            provider=provider,
                            interval=args.interval,
                            timeout=args.timeout,
                            max_retries=args.max_retries,
                            bar_interval=args.bar_interval,
                        )
                    finally:
                        cancelled = await _settle(spawn)
                        if spawn.exception() is None:
                            reap = loop.run_in_executor(
                                _process_executor, _kill_and_reap, spawn.result()
                            )
                            cancelled |= await _settle(reap)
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
    except (PollExhausted, ValueError) as error:
        _diagnostic(error)
        return 1
    return 0


if __name__ == '__main__':
    if sys.argv[1:2] == ['--_minute-worker']:
        raise SystemExit(_worker(*sys.argv[2:]))
    if sys.argv[1:2] == ['--_output-worker']:
        raise SystemExit(_output_worker(*sys.argv[2:]))
    raise SystemExit(main())

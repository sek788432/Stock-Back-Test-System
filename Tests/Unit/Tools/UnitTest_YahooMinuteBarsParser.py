"""Offline tests for DataFetcher.YahooMinuteBarsParser (pure stdlib compatible)."""
from __future__ import annotations

from datetime import datetime, timezone
import json
from pathlib import Path
import sys
import unittest

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT))
import DataFetcher.YahooMinuteBarsParser as parser


def _sample_bar(
    close: float | None = 100.0,
    *,
    stamp: str = '2026-11-23T14:30:00+00:00',
    volume: float | int | None = 50,
    source: str = parser._YAHOO_SOURCE,
    identity: str = 'matched',
) -> parser.Bar:
    ts = datetime.fromisoformat(stamp)
    observed = datetime(2026, 11, 23, 14, 31, tzinfo=timezone.utc)
    return parser.Bar(
        'AAPL',
        ts,
        observed,
        close,
        close,
        close,
        close,
        volume,
        source=source,
        symbol_identity=identity,
    )


class ParserHelperTests(unittest.TestCase):
    def test_check_interval_accepts_only_matching_granularity(self) -> None:
        parser._check_interval(None)
        parser._check_interval('1m')
        parser._check_interval(None, '1h')
        parser._check_interval('1h', '1h')
        parser._check_interval('60m', '1h')
        for bad, expected in (('5m', '1m'), ('1h', '1m'), ('1m', '1h'), (1, '1m'), ([], '1h')):
            with self.subTest(bad=bad, expected=expected):
                with self.assertRaisesRegex(parser._InvalidSnapshot, 'conflicting interval'):
                    parser._check_interval(bad, expected)

    def test_bar_interval_and_sanitized_error_codes(self) -> None:
        self.assertEqual(parser.validate_bar_interval('1h'), '1h')
        self.assertEqual(parser.validate_bar_interval('1m'), '1m')
        for bad in ('5m', '1d', 1, None):
            with self.subTest(bad=bad):
                with self.assertRaises(ValueError):
                    parser.validate_bar_interval(bad)

        self.assertEqual(parser.validate_error_code('rate_limited'), 'rate_limited')
        self.assertEqual(parser.validate_error_code('fake-secret'), 'worker_error')

        class FakeRateLimitError(RuntimeError):
            pass

        class FakeHttpError(RuntimeError):
            pass

        cases = (
            (parser._InvalidSnapshot('conflicting interval metadata'), 'conflicting_interval'),
            (parser._InvalidSnapshot('conflicting symbol metadata'), 'conflicting_symbol'),
            (parser._InvalidSnapshot('invalid provider frame shape'), 'invalid_frame_shape'),
            (parser._InvalidSnapshot('timestamp exceeds supported precision'), 'timestamp_precision'),
            (parser._InvalidSnapshot('conflicting duplicate timestamps'), 'conflicting_duplicate_timestamps'),
            (parser._InvalidSnapshot('invalid provider response'), 'invalid_snapshot'),
            (TimeoutError('timed out secret'), 'provider_timeout'),
            (FakeRateLimitError('HTTP 429 too many requests secret'), 'rate_limited'),
            (RuntimeError('possibly delisted; no price data found'), 'symbol_not_found'),
            (RuntimeError('empty response'), 'empty_provider_response'),
            (FakeHttpError('upstream reset secret'), 'provider_http_error'),
            (RuntimeError('secret-token-should-never-leak'), 'provider_error'),
        )
        for error, expected in cases:
            with self.subTest(expected=expected):
                code = parser.classify_provider_error(error)
                self.assertEqual(code, expected)
                self.assertIn(code, parser.ALLOWED_ERROR_CODES)
                self.assertNotIn('secret', code)

        encoded_err = parser._encode_error_reply('symbol_not_found')
        with self.assertRaises(parser._ProviderWorkerError) as ctx:
            parser._decode_reply(encoded_err, 'AAPL', expected_interval='1h')
        self.assertEqual(ctx.exception.code, 'symbol_not_found')
        self.assertEqual(
            json.loads(parser._encode_error_reply('fake-env-secret')),
            {'error': 'worker_error'},
        )
        with self.assertRaises(ValueError):
            parser._decode_reply(json.dumps({'error': 'fake-env-secret'}).encode('ascii'), 'AAPL')
        with self.assertRaises(ValueError):
            parser._decode_reply(b'[]', 'AAPL')

    def test_number_boundaries_and_invalid_values(self) -> None:
        self.assertIsNone(parser._number(True))
        self.assertIsNone(parser._number(False, volume=True))
        self.assertIsNone(parser._number(0))
        self.assertIsNone(parser._number(-1))
        self.assertEqual(parser._number(0, volume=True), 0)
        self.assertEqual(parser._number(9007199254740993, volume=True), 9007199254740993)
        self.assertIsNone(parser._number(-1, volume=True))
        self.assertIsNone(parser._number(float('nan')))
        self.assertIsNone(parser._number(float('inf')))
        self.assertIsNone(parser._number('10'))

    def test_encode_and_decode_reply_roundtrip_and_rejections(self) -> None:
        observed = datetime(2026, 11, 23, 14, 31, tzinfo=timezone.utc)
        bars = [_sample_bar(10.5, volume=None), _sample_bar(11.0, stamp='2026-11-23T14:31:00+00:00', volume=7)]
        raw = parser._encode_reply(observed, bars, normalized=True, symbol_identity='matched')
        decoded_observed, decoded_bars = parser._decode_reply(raw, 'AAPL')
        self.assertEqual(decoded_observed, observed)
        self.assertEqual([(b.close, b.volume, b.symbol_identity) for b in decoded_bars], [(10.5, None, 'matched'), (11.0, 7, 'matched')])

        raw_1h = parser._encode_reply(
            observed,
            bars,
            normalized=True,
            symbol_identity='matched',
            requested_interval='1h',
        )
        _, decoded_1h = parser._decode_reply(raw_1h, 'AAPL', expected_interval='1h')
        self.assertTrue(all(b.requested_interval == '1h' for b in decoded_1h))
        with self.assertRaises(ValueError):
            parser._decode_reply(raw_1h, 'AAPL', expected_interval='1m')

        for bad_payload in (
            {'observed': '2026-11-23T14:31:00', 'normalized': True, 'symbol_identity': 'matched', 'rows': []},
            {'observed': observed.isoformat(), 'normalized': False, 'symbol_identity': 'matched', 'rows': []},
            {
                'observed': observed.isoformat(),
                'normalized': True,
                'symbol_identity': 'unknown',
                'rows': [['2026-11-23T14:31:00+00:00', 1, 1, 1, 1, 1], ['2026-11-23T14:30:00+00:00', 1, 1, 1, 1, 1]],
            },
            {
                'observed': observed.isoformat(),
                'normalized': True,
                'symbol_identity': 'unknown',
                'rows': [['2026-11-23T14:30:00+00:00', -1, 1, 1, 1, 1]],
            },
            {
                'observed': observed.isoformat(),
                'normalized': True,
                'symbol_identity': 'unknown',
                'rows': [['2026-11-23T14:30:00+00:00', 1, 1, 1, 1, 1]] * (parser._MAX_ROWS + 1),
            },
        ):
            with self.subTest(bad_payload=bad_payload):
                with self.assertRaises(ValueError):
                    parser._decode_reply(json.dumps(bad_payload).encode('ascii'), 'AAPL')

    def test_validate_monitor_parameters(self) -> None:
        symbols, interval, timeout = parser.validate_monitor_parameters(['AAPL', 'BRK.B'], interval=15, timeout=5)
        self.assertEqual((symbols, interval, timeout), (('AAPL', 'BRK.B'), 15.0, 5.0))
        for args in (
            ('AAPL', {}),
            ([], {}),
            (['AAPL', 'aapl'], {}),
            (['BAD SYMBOL'], {}),
            (['AAPL'], {'interval': 0}),
            (['AAPL'], {'timeout': float('inf')}),
            (['AAPL'], {'max_retries': -1}),
            (['AAPL'], {'cache_size': 0}),
            (['AAPL'], {'cache_size': True}),
        ):
            with self.subTest(args=args):
                with self.assertRaises(ValueError):
                    parser.validate_monitor_parameters(args[0], **args[1])

    def test_deduplication_cache_suppression_revision_and_lru_eviction(self) -> None:
        cache = parser.BarDeduplicationCache(2)
        first = _sample_bar(100.0, stamp='2026-11-23T14:30:00+00:00')
        second = _sample_bar(101.0, stamp='2026-11-23T14:31:00+00:00')
        third = _sample_bar(102.0, stamp='2026-11-23T14:32:00+00:00')
        self.assertEqual(cache.classify('AAPL', first), 'new')
        self.assertIsNone(cache.classify('AAPL', first))
        self.assertEqual(cache.classify('AAPL', second), 'new')
        self.assertIsNone(cache.classify('AAPL', first))  # refreshes first
        self.assertEqual(cache.classify('AAPL', third), 'new')  # evicts second
        self.assertEqual(cache.classify('AAPL', second), 'new')  # evicted -> new again
        revised = _sample_bar(102.5, stamp='2026-11-23T14:32:00+00:00')
        self.assertEqual(cache.classify('AAPL', revised), 'revised')
        identity_changed = _sample_bar(102.5, stamp='2026-11-23T14:32:00+00:00', identity='unknown')
        self.assertEqual(cache.classify('AAPL', identity_changed), 'revised')
        hourly = parser.Bar(
            'AAPL',
            datetime.fromisoformat('2026-11-23T14:32:00+00:00'),
            datetime(2026, 11, 23, 14, 33, tzinfo=timezone.utc),
            102.5,
            102.5,
            102.5,
            102.5,
            50,
            source=parser._YAHOO_SOURCE,
            requested_interval='1h',
            symbol_identity='unknown',
        )
        self.assertEqual(cache.classify('AAPL', hourly), 'revised')
        self.assertTrue(parser._json(first).endswith(b'\n'))


if __name__ == '__main__':
    unittest.main()

from __future__ import annotations

import importlib.util
import os
import unittest

HAS_DEPENDENCIES = all(importlib.util.find_spec(name) for name in ('duckdb', 'pandas', 'yfinance'))
if os.environ.get('BTE_REQUIRE_DATAFETCHER_TEST_DEPENDENCIES') == '1' and not HAS_DEPENDENCIES:
    raise RuntimeError('DataFetcher test dependencies are required; install DataFetcher/requirements.txt')
if HAS_DEPENDENCIES:
    import pandas as pd
    from DataFetcher.YahooHourlyGapFill import aggregate_complete_hours


@unittest.skipUnless(HAS_DEPENDENCIES, 'DataFetcher dependencies are not installed')
class YahooHourlyGapFillTest(unittest.TestCase):
    def setUp(self):
        self.minutes = pd.DataFrame(
            {
                'Open': [100.0 + i for i in range(60)],
                'High': [101.0 + i for i in range(60)],
                'Low': [99.0 + i for i in range(60)],
                'Close': [100.5 + i for i in range(60)],
                'Volume': [10.0] * 60,
            },
            index=pd.date_range('2026-12-29T14:00:00Z', periods=60, freq='min'),
        )

    def test_uses_exact_utc_hour_boundaries_and_ohlcv_aggregation(self):
        bars = aggregate_complete_hours(self.minutes, 'AAPL', pd.Timestamp('2026-12-29T15:00:00Z'))
        self.assertEqual(len(bars), 1)
        self.assertEqual(bars.iloc[0]['ts'], pd.Timestamp('2026-12-29T14:00:00Z'))
        self.assertEqual(tuple(bars.iloc[0][['open', 'high', 'low', 'close', 'volume']]),
                         (100.0, 160.0, 99.0, 159.5, 600.0))

    def test_missing_duplicate_and_open_hour_are_never_published(self):
        now = pd.Timestamp('2026-12-29T15:00:00Z')
        self.assertTrue(aggregate_complete_hours(self.minutes.drop(self.minutes.index[20]), 'AAPL', now).empty)
        self.assertTrue(aggregate_complete_hours(pd.concat([self.minutes, self.minutes.iloc[[0]]]), 'AAPL', now).empty)
        self.assertTrue(aggregate_complete_hours(self.minutes, 'AAPL', now - pd.Timedelta(seconds=1)).empty)

    def test_unknown_volume_and_invalid_prices_are_not_accepted(self):
        now = pd.Timestamp('2026-12-29T15:00:00Z')
        for column, value in [('Volume', 0), ('Volume', float('nan')), ('High', -1)]:
            broken = self.minutes.copy()
            broken.iloc[10, broken.columns.get_loc(column)] = value
            self.assertTrue(aggregate_complete_hours(broken, 'AAPL', now).empty)


@unittest.skipUnless(HAS_DEPENDENCIES, 'DataFetcher dependencies are not installed')
class YahooGapStorageTest(unittest.TestCase):
    def test_existing_databento_and_yahoo_rows_are_never_overwritten(self):
        import tempfile
        from pathlib import Path
        import duckdb
        from DataFetcher.MarketDataStore import databentoIdentity, saveBarsToDuckdb
        from DataFetcher.YahooHourlyGapFill import insert_missing_hours

        with tempfile.TemporaryDirectory() as directory:
            database = str(Path(directory) / 'market.duckdb')
            timestamps = pd.to_datetime(['2026-12-29T14:00:00Z', '2026-12-29T15:00:00Z'], utc=True)
            bars = pd.DataFrame({'symbol': ['AAPL', 'AAPL'], 'ts': timestamps,
                                 'open': [10., 20.], 'high': [12., 22.],
                                 'low': [9., 19.], 'close': [11., 21.], 'volume': [100., 200.]})
            saveBarsToDuckdb(bars.iloc[[0]], database, databentoIdentity('ohlcv-1h'))
            self.assertEqual(insert_missing_hours(bars, database), 1)
            changed = bars.copy()
            changed.loc[:, 'close'] = [10.5, 20.5]
            self.assertEqual(insert_missing_hours(changed, database), 0)
            with duckdb.connect(database, read_only=True) as connection:
                rows = connection.execute('select source, session, close from hourlyBars order by ts').fetchall()
            self.assertEqual(rows, [('databento', 'all', 11.0), ('yahoo', 'all', 21.0)])

    def test_resume_position_is_per_symbol_and_excludes_half_hour_yahoo(self):
        import tempfile
        from pathlib import Path
        from DataFetcher.MarketDataStore import YAHOO_IDENTITY, databentoIdentity, saveBarsToDuckdb
        from DataFetcher.YahooHourlyGapFill import load_resume_positions

        with tempfile.TemporaryDirectory() as directory:
            database = str(Path(directory) / 'market.duckdb')
            bars = pd.DataFrame({'symbol': ['AAPL', 'MSFT'],
                                 'ts': pd.to_datetime(['2026-12-29T14:00:00Z', '2026-12-29T12:00:00Z']),
                                 'open': [10., 20.], 'high': [12., 22.], 'low': [9., 19.],
                                 'close': [11., 21.], 'volume': [100., 200.]})
            saveBarsToDuckdb(bars, database, databentoIdentity('ohlcv-1h'))
            half_hour = bars.iloc[[0]].copy()
            half_hour['ts'] = pd.to_datetime(['2026-12-29T20:30:00Z'])
            saveBarsToDuckdb(half_hour, database, YAHOO_IDENTITY)
            result = load_resume_positions(database)
            self.assertEqual(result['AAPL'], pd.Timestamp('2026-12-29T15:00:00Z'))
            self.assertEqual(result['MSFT'], pd.Timestamp('2026-12-29T13:00:00Z'))

    def test_resume_works_on_original_legacy_schema_without_mutation(self):
        import tempfile
        from pathlib import Path
        import duckdb
        from DataFetcher.YahooHourlyGapFill import load_resume_positions

        with tempfile.TemporaryDirectory() as directory:
            database = str(Path(directory) / 'legacy.duckdb')
            with duckdb.connect(database) as connection:
                connection.execute('create table hourlyBars(symbol varchar, ts timestamptz, source varchar, schemaName varchar)')
                connection.execute("insert into hourlyBars values ('AAPL', '2026-12-29T14:00:00Z', 'databento', 'ohlcv-1h')")
            self.assertEqual(load_resume_positions(database)['AAPL'], pd.Timestamp('2026-12-29T15:00:00Z'))
            with duckdb.connect(database, read_only=True) as connection:
                self.assertEqual([row[0] for row in connection.execute('describe hourlyBars').fetchall()],
                                 ['symbol', 'ts', 'source', 'schemaName'])

    def test_insert_rejects_invalid_bars_without_modifying_existing_rows(self):
        import tempfile
        from pathlib import Path
        import duckdb
        from DataFetcher.MarketDataStore import databentoIdentity, saveBarsToDuckdb
        from DataFetcher.YahooHourlyGapFill import insert_missing_hours

        with tempfile.TemporaryDirectory() as directory:
            database = str(Path(directory) / 'market.duckdb')
            data = pd.DataFrame({'symbol': ['AAPL'], 'ts': pd.to_datetime(['2026-12-29T14:00:00Z']),
                                 'open': [10.], 'high': [12.], 'low': [9.], 'close': [11.], 'volume': [100.]})
            saveBarsToDuckdb(data, database, databentoIdentity('ohlcv-1h'))
            for field, value in [('volume', 0), ('high', 8), ('ts', pd.Timestamp('2026-12-29T15:30:00Z'))]:
                invalid = data.copy()
                invalid.loc[0, field] = value
                with self.assertRaises(ValueError):
                    insert_missing_hours(invalid, database)
            with duckdb.connect(database, read_only=True) as connection:
                self.assertEqual(connection.execute('select source, close from hourlyBars').fetchall(),
                                 [('databento', 11.0)])


@unittest.skipUnless(HAS_DEPENDENCIES, 'DataFetcher dependencies are not installed')
class MissingWindowTest(unittest.TestCase):
    def test_plans_only_absent_closed_hours_with_half_open_boundaries(self):
        from DataFetcher.YahooHourlyGapFill import plan_missing_windows

        start = pd.Timestamp('2026-12-29T10:00:00Z')
        end = pd.Timestamp('2026-12-29T16:20:00Z')
        known = [pd.Timestamp('2026-12-29T10:00:00Z'), pd.Timestamp('2026-12-29T12:00:00Z'),
                 pd.Timestamp('2026-12-29T13:00:00Z')]
        self.assertEqual(plan_missing_windows(start, end, known), [
            (pd.Timestamp('2026-12-29T11:00:00Z'), pd.Timestamp('2026-12-29T12:00:00Z')),
            (pd.Timestamp('2026-12-29T14:00:00Z'), pd.Timestamp('2026-12-29T16:00:00Z')),
        ])

    def test_empty_complete_and_invalid_ranges(self):
        from DataFetcher.YahooHourlyGapFill import plan_missing_windows

        start = pd.Timestamp('2026-12-29T10:00:00Z')
        self.assertEqual(plan_missing_windows(start, start, []), [])
        self.assertEqual(plan_missing_windows(start, start + pd.Timedelta('1h'), [start]), [])
        with self.assertRaises(ValueError):
            plan_missing_windows(pd.Timestamp('2026-12-29 10:00'), start, [])
        with self.assertRaises(ValueError):
            plan_missing_windows(start + pd.Timedelta('1h'), start, [])


@unittest.skipUnless(HAS_DEPENDENCIES, 'DataFetcher dependencies are not installed')
class GapSyncTest(unittest.TestCase):
    def test_sync_fetches_only_unstored_windows_and_is_idempotent(self):
        import tempfile
        from pathlib import Path
        from DataFetcher.MarketDataStore import databentoIdentity, saveBarsToDuckdb
        from DataFetcher.YahooHourlyGapFill import sync_window

        with tempfile.TemporaryDirectory() as directory:
            database = str(Path(directory) / 'market.duckdb')
            start = pd.Timestamp('2026-12-29T10:00:00Z')
            known = pd.DataFrame({'symbol': ['AAPL', 'AAPL'], 'ts': [start, start + pd.Timedelta('2h')],
                                  'open': [10., 12.], 'high': [12., 14.], 'low': [9., 11.],
                                  'close': [11., 13.], 'volume': [100., 200.]})
            saveBarsToDuckdb(known, database, databentoIdentity('ohlcv-1h'))
            requests = []
            def provider(symbol, begin, end):
                requests.append((symbol, begin, end))
                return pd.DataFrame({'Open': [10.] * 60, 'High': [12.] * 60, 'Low': [9.] * 60,
                                     'Close': [11.] * 60, 'Volume': [100.] * 60},
                                    index=pd.date_range(begin, periods=60, freq='min'))
            end = start + pd.Timedelta('3h')
            result = sync_window(database, 'AAPL', start, end, provider)
            self.assertEqual(result.inserted, 1)
            self.assertEqual(result.unresolved, ())
            self.assertEqual(requests, [('AAPL', start + pd.Timedelta('1h'), start + pd.Timedelta('2h'))])
            self.assertEqual(sync_window(database, 'AAPL', start, end, provider).inserted, 0)
            self.assertEqual(len(requests), 1)

    def test_provider_failure_leaves_window_unresolved(self):
        import tempfile
        from pathlib import Path
        from DataFetcher.MarketDataStore import databentoIdentity, saveBarsToDuckdb
        from DataFetcher.YahooHourlyGapFill import sync_window

        with tempfile.TemporaryDirectory() as directory:
            database = str(Path(directory) / 'market.duckdb')
            start = pd.Timestamp('2026-12-29T10:00:00Z')
            bar = pd.DataFrame({'symbol': ['AAPL'], 'ts': [start], 'open': [10.], 'high': [12.],
                                'low': [9.], 'close': [11.], 'volume': [100.]})
            saveBarsToDuckdb(bar, database, databentoIdentity('ohlcv-1h'))
            def provider(symbol, begin, end):
                raise RuntimeError('provider unavailable')
            result = sync_window(database, 'AAPL', start, start + pd.Timedelta('2h'), provider)
            self.assertEqual(result.inserted, 0)
            self.assertEqual(result.unresolved, ((start + pd.Timedelta('1h'), start + pd.Timedelta('2h')),))

    def test_failed_gap_is_persisted_and_removed_when_recovered(self):
        import tempfile
        from pathlib import Path
        import duckdb
        from DataFetcher.MarketDataStore import databentoIdentity, saveBarsToDuckdb
        from DataFetcher.YahooHourlyGapFill import sync_window

        with tempfile.TemporaryDirectory() as directory:
            database = str(Path(directory) / 'market.duckdb')
            start = pd.Timestamp('2026-12-29T10:00:00Z')
            bar = pd.DataFrame({'symbol': ['AAPL'], 'ts': [start], 'open': [10.], 'high': [12.],
                                'low': [9.], 'close': [11.], 'volume': [100.]})
            saveBarsToDuckdb(bar, database, databentoIdentity('ohlcv-1h'))
            def fails(symbol, begin, end):
                raise RuntimeError('unavailable')
            end = start + pd.Timedelta('2h')
            sync_window(database, 'AAPL', start, end, fails)
            with duckdb.connect(database, read_only=True) as connection:
                self.assertEqual(connection.execute('select symbol, ts from yahooUnresolvedHours').fetchall()[0][0], 'AAPL')
            def succeeds(symbol, begin, end):
                return pd.DataFrame({'Open': [10.] * 60, 'High': [12.] * 60, 'Low': [9.] * 60,
                                     'Close': [11.] * 60, 'Volume': [100.] * 60},
                                    index=pd.date_range(begin, periods=60, freq='min'))
            sync_window(database, 'AAPL', start, end, succeeds)
            with duckdb.connect(database, read_only=True) as connection:
                self.assertEqual(connection.execute('select count(*) from yahooUnresolvedHours').fetchone()[0], 0)

    def test_requests_are_bounded_to_seven_days(self):
        import tempfile
        from pathlib import Path
        from DataFetcher.MarketDataStore import databentoIdentity, saveBarsToDuckdb
        from DataFetcher.YahooHourlyGapFill import sync_window

        with tempfile.TemporaryDirectory() as directory:
            database = str(Path(directory) / 'market.duckdb')
            start = pd.Timestamp('2026-11-01T00:00:00Z')
            bar = pd.DataFrame({'symbol': ['AAPL'], 'ts': [start], 'open': [10.], 'high': [12.],
                                'low': [9.], 'close': [11.], 'volume': [100.]})
            saveBarsToDuckdb(bar, database, databentoIdentity('ohlcv-1h'))
            requests = []
            def empty(symbol, begin, end):
                requests.append((begin, end))
                return pd.DataFrame(index=pd.DatetimeIndex([], tz='UTC'),
                                    columns=['Open', 'High', 'Low', 'Close', 'Volume'])
            sync_window(database, 'AAPL', start, start + pd.Timedelta('10d'), empty)
            self.assertEqual(len(requests), 2)
            self.assertTrue(all(end - begin <= pd.Timedelta('7d') for begin, end in requests))


@unittest.skipUnless(HAS_DEPENDENCIES, 'DataFetcher dependencies are not installed')
class BackgroundUpdateTest(unittest.TestCase):
    def test_interrupted_progress_closes_update_session_and_keeps_recorded_gaps(self):
        import tempfile
        from pathlib import Path
        import duckdb
        from DataFetcher.MarketDataStore import databentoIdentity, saveBarsToDuckdb
        from DataFetcher.YahooHourlyGapFill import run_incremental_update

        with tempfile.TemporaryDirectory() as directory:
            database = str(Path(directory) / 'market.duckdb')
            now = pd.Timestamp('2026-12-29T12:30:00Z')
            start = now.floor('h') - pd.Timedelta('1d')
            frame = pd.DataFrame({'symbol': ['AAPL'], 'ts': [start], 'open': [10.], 'high': [12.],
                                  'low': [9.], 'close': [11.], 'volume': [100.]})
            saveBarsToDuckdb(frame, database, databentoIdentity('ohlcv-1h'))
            def empty(symbol, begin, end):
                return pd.DataFrame(index=pd.DatetimeIndex([], tz='UTC'))
            def fail_progress(item):
                raise RuntimeError('stop progress')
            with self.assertRaisesRegex(RuntimeError, 'stop progress'):
                run_incremental_update(database, now, empty, fail_progress)
            with duckdb.connect(database, read_only=True) as connection:
                self.assertGreater(connection.execute('select count(*) from yahooUnresolvedHours').fetchone()[0], 0)
                self.assertEqual(connection.execute("select count(*) from hourlyBars where source='databento'").fetchone()[0], 1)

    def test_updates_each_existing_symbol_and_remembers_older_unverified_range(self):
        import tempfile
        from pathlib import Path
        import duckdb
        from DataFetcher.MarketDataStore import databentoIdentity, saveBarsToDuckdb
        from DataFetcher.YahooHourlyGapFill import run_incremental_update

        with tempfile.TemporaryDirectory() as directory:
            database = str(Path(directory) / 'market.duckdb')
            now = pd.Timestamp('2026-12-29T12:30:00Z')
            old = now.floor('h') - pd.Timedelta('40d')
            frame = pd.DataFrame({'symbol': ['AAPL', 'MSFT'], 'ts': [old, old],
                                  'open': [10., 10.], 'high': [12., 12.], 'low': [9., 9.],
                                  'close': [11., 11.], 'volume': [100., 100.]})
            saveBarsToDuckdb(frame, database, databentoIdentity('ohlcv-1h'))
            calls = []
            tail_publications = []
            def provider(symbol, start, end):
                calls.append((symbol, start, end))
                return pd.DataFrame({'Open': [10.] * 60, 'High': [12.] * 60, 'Low': [9.] * 60,
                                     'Close': [11.] * 60, 'Volume': [100.] * 60},
                                    index=pd.date_range(start, periods=60, freq='min'))
            results = run_incremental_update(database, now, provider,
                                             on_tail_complete=lambda count: tail_publications.append((count, len(calls))))
            self.assertEqual([item.symbol for item in results], ['AAPL', 'MSFT'])
            self.assertEqual([item.inserted for item in results], [6, 6])
            self.assertEqual(len(calls), 12)
            self.assertEqual([call[0] for call in calls[:2]], ['AAPL', 'MSFT'])
            self.assertEqual(tail_publications, [(2, 2)])
            self.assertEqual(calls[0][1], now.floor('h') - pd.Timedelta('2h'))
            self.assertEqual(calls[2][1], now.floor('h') - pd.Timedelta('29d'))
            with duckdb.connect(database, read_only=True) as connection:
                self.assertEqual(connection.execute('select count(*) from yahooHistoricalCoverage').fetchone()[0], 2)
                self.assertGreater(connection.execute('select count(*) from yahooUnresolvedHours').fetchone()[0], 0)
                groups = connection.execute("select count(distinct row_group_id) from pragma_storage_info('yahooUnresolvedHours')").fetchone()[0]
                self.assertLessEqual(groups, 8)
            run_incremental_update(database, now, provider)
            self.assertEqual(len(calls), 12)


@unittest.skipUnless(HAS_DEPENDENCIES, 'DataFetcher dependencies are not installed')
class MixedExportTest(unittest.TestCase):
    def test_export_selects_databento_first_and_binds_source_manifest(self):
        import tempfile
        from pathlib import Path
        from DataFetcher.MarketDataStore import BarIdentity, databentoIdentity, saveBarsToDuckdb
        from DataFetcher.YahooHourlyGapFill import insert_missing_hours
        from DataFetcher.MixedSnapshotExport import export_mixed_snapshot_input
        from DataFetcher.SourceManifest import loadSourceManifest, sourceFileDeclaration

        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            database = str(root / 'market.duckdb')
            stamp = pd.Timestamp('2026-12-29T10:00:00Z')
            bars = pd.DataFrame({'symbol': ['AAPL', 'AAPL'], 'ts': [stamp, stamp + pd.Timedelta('1h')],
                                 'open': [10., 20.], 'high': [12., 22.], 'low': [9., 19.],
                                 'close': [11., 21.], 'volume': [100., 200.]})
            saveBarsToDuckdb(bars.iloc[[0]], database, databentoIdentity('ohlcv-1h'))
            insert_missing_hours(bars, database)
            duplicate = bars.iloc[[0]].copy()
            duplicate['ts'] = stamp
            saveBarsToDuckdb(duplicate, database, BarIdentity("yahoo", "ohlcv-1h", "all", "unknown"))
            result = export_mixed_snapshot_input(database, root / 'output', ['AAPL'])
            self.assertEqual(result, 2)
            data = pd.read_csv(root / 'output' / 'AAPL.csv')
            self.assertEqual(data['source'].tolist(), ['databento', 'yahoo'])
            self.assertEqual(data['session'].tolist(), ['all', 'all'])
            self.assertEqual(data['adjustmentBasis'].tolist(), ['raw', 'unknown'])
            self.assertEqual(loadSourceManifest(root / 'output' / 'SourceManifest.btesource'),
                             (sourceFileDeclaration(root / 'output' / 'AAPL.csv', 'ohlcv-1h'),))


@unittest.skipUnless(HAS_DEPENDENCIES, 'DataFetcher dependencies are not installed')
class YahooProviderTest(unittest.TestCase):
    def test_provider_rejects_mismatched_symbol_and_wrong_interval(self):
        from unittest.mock import patch
        from DataFetcher.YahooMarketUpdate import fetch_yahoo_minutes

        class Ticker:
            history_metadata = {'symbol': 'MSFT', 'dataGranularity': '1m'}
            def history(self, **kwargs):
                self.options = kwargs
                return pd.DataFrame({'Open': [10.], 'High': [12.], 'Low': [9.], 'Close': [11.], 'Volume': [1.]},
                                    index=pd.DatetimeIndex(['2026-12-29T10:00:00Z']))
        ticker = Ticker()
        start = pd.Timestamp('2026-12-29T10:00:00Z')
        with patch('yfinance.Ticker', return_value=ticker):
            with self.assertRaises(ValueError):
                fetch_yahoo_minutes('AAPL', start, start + pd.Timedelta('1h'))
            ticker.history_metadata = {'symbol': 'AAPL', 'dataGranularity': '1h'}
            with self.assertRaises(ValueError):
                fetch_yahoo_minutes('AAPL', start, start + pd.Timedelta('1h'))
            from collections import UserDict
            ticker.history_metadata = UserDict({'symbol': 'AAPL', 'dataGranularity': '1m'})
            self.assertEqual(len(fetch_yahoo_minutes('AAPL', start, start + pd.Timedelta('1h'))), 1)
            self.assertFalse(ticker.options['auto_adjust'])
            self.assertTrue(ticker.options['prepost'])

    def test_cooldown_avoids_repeating_recent_failed_requests(self):
        import tempfile
        from pathlib import Path
        from DataFetcher.MarketDataStore import databentoIdentity, saveBarsToDuckdb
        from DataFetcher.YahooHourlyGapFill import sync_window

        with tempfile.TemporaryDirectory() as directory:
            database = str(Path(directory) / 'market.duckdb')
            start = pd.Timestamp('2026-12-29T10:00:00Z')
            bar = pd.DataFrame({'symbol': ['AAPL'], 'ts': [start], 'open': [10.], 'high': [12.],
                                'low': [9.], 'close': [11.], 'volume': [100.]})
            saveBarsToDuckdb(bar, database, databentoIdentity('ohlcv-1h'))
            calls = []
            def fail(symbol, begin, end):
                calls.append((begin, end))
                raise RuntimeError('offline')
            end = start + pd.Timedelta('2h')
            sync_window(database, 'AAPL', start, end, fail, retry_after=pd.Timedelta('1h'))
            result = sync_window(database, 'AAPL', start, end, fail, retry_after=pd.Timedelta('1h'))
            self.assertEqual(len(calls), 1)
            self.assertEqual(result.unresolved, ((start + pd.Timedelta('1h'), end),))


@unittest.skipUnless(HAS_DEPENDENCIES, 'DataFetcher dependencies are not installed')
class SnapshotUpdateIntegrationTest(unittest.TestCase):
    def test_builder_job_closes_the_child_on_windows(self):
        import os
        import subprocess
        import sys
        from DataFetcher.YahooMarketUpdate import _windows_builder_job

        process = subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(30)'])
        try:
            close = _windows_builder_job(process)
            if os.name == 'nt':
                self.assertIsNotNone(close)
                self.assertIsNone(process.poll())
                close()
                process.wait(timeout=5)
                self.assertIsNotNone(process.poll())
            else:
                self.assertIsNone(close)
                self.assertIsNone(process.poll())
        finally:
            if process.poll() is None:
                process.kill()
                process.wait()

    def test_update_emits_old_and_new_immutable_snapshot_ids(self):
        import os
        import tempfile
        from pathlib import Path
        import duckdb
        from DataFetcher.MarketDataStore import databentoIdentity, saveBarsToDuckdb
        from DataFetcher.YahooMarketUpdate import update_once

        builder = os.environ.get('BTE_SNAPSHOT_BUILDER')
        if not builder:
            self.skipTest('BTE_SNAPSHOT_BUILDER is not set')
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            database = str(root / 'market.duckdb')
            start = pd.Timestamp('2026-12-29T10:00:00Z')
            bar = pd.DataFrame({'symbol': ['AAPL'], 'ts': [start], 'open': [10.], 'high': [12.],
                                'low': [9.], 'close': [11.], 'volume': [100.]})
            saveBarsToDuckdb(bar, database, databentoIdentity('ohlcv-1h'))
            def provider(symbol, begin, end):
                return pd.DataFrame({'Open': [10.] * 60, 'High': [12.] * 60, 'Low': [9.] * 60,
                                     'Close': [11.] * 60, 'Volume': [100.] * 60},
                                    index=pd.date_range(begin, periods=60, freq='min'))
            events = []
            update_once(database, root / 'snapshots', Path(builder), start + pd.Timedelta('2h'),
                        provider, events.append)
            progress = next(item for item in events if item['type'] == 'progress')
            self.assertIn('unresolved_ranges', progress)
            self.assertIn('historical_unverified', progress)
            snapshots = [item['snapshot_id'] for item in events if item['type'] == 'snapshot']
            self.assertEqual(len(snapshots), 2)
            self.assertNotEqual(snapshots[0], snapshots[1])
            self.assertEqual((root / 'snapshots' / 'CurrentMixedSnapshot').read_text().strip(), snapshots[1])
            self.assertTrue(all((root / 'snapshots' / 'Snapshots' / value / 'Manifest.btesnapshot').is_file()
                                for value in snapshots))
            from unittest.mock import patch
            with patch('subprocess.Popen', side_effect=AssertionError('unchanged data rebuilt')):
                update_once(database, root / 'snapshots', Path(builder), start + pd.Timedelta('2h'),
                            provider, lambda event: None)
            with duckdb.connect(database, read_only=True) as connection:
                self.assertEqual(connection.execute('select source, count(*) from hourlyBars group by source order by source').fetchall(),
                                 [('databento', 1), ('yahoo', 1)])

    def test_single_writer_lock_rejects_overlapping_updates(self):
        import tempfile
        from pathlib import Path
        from DataFetcher.YahooMarketUpdate import market_update_lock

        with tempfile.TemporaryDirectory() as directory:
            path = str(Path(directory) / 'market.duckdb')
            with market_update_lock(path):
                with self.assertRaises(BlockingIOError):
                    with market_update_lock(path):
                        self.fail('second updater acquired the lock')
            with market_update_lock(path):
                pass

    def test_snapshot_builder_supports_bounded_segment_size(self):
        import os
        import subprocess
        import tempfile
        from pathlib import Path
        from DataFetcher.MarketDataStore import databentoIdentity, saveBarsToDuckdb
        from DataFetcher.MixedSnapshotExport import export_mixed_snapshot_input

        builder = os.environ.get('BTE_SNAPSHOT_BUILDER')
        if not builder:
            self.skipTest('BTE_SNAPSHOT_BUILDER is not set')
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            database = str(root / 'market.duckdb')
            times = pd.date_range('2026-12-29T00:00:00Z', periods=8, freq='h')
            bars = pd.DataFrame({'symbol': ['AAPL'] * 8, 'ts': times, 'open': [10.] * 8,
                                 'high': [12.] * 8, 'low': [9.] * 8, 'close': [11.] * 8,
                                 'volume': [100.] * 8})
            saveBarsToDuckdb(bars, database, databentoIdentity('ohlcv-1h'))
            export_mixed_snapshot_input(database, root / 'source', ['AAPL'])
            command = [builder, '--profile', 'mixedAlignedHourly', '--rows-per-segment', '4',
                       str(root / 'source'), str(root / 'store'), 'a' * 64, 'b' * 64, 'AAPL']
            result = subprocess.run(command, capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(len(list((root / 'store' / 'Segments').glob('*.btedata'))), 2)
            command[4] = '0'
            self.assertNotEqual(subprocess.run(command, capture_output=True).returncode, 0)

    def test_rate_limit_stops_further_network_requests(self):
        from yfinance.exceptions import YFRateLimitError
        from DataFetcher.YahooMarketUpdate import RateLimitGuard
        calls = []
        def provider(symbol, start, end):
            calls.append(symbol)
            raise YFRateLimitError()
        guard = RateLimitGuard(provider, minimum_interval=0)
        with self.assertRaises(YFRateLimitError):
            guard('AAPL', None, None)
        with self.assertRaises(RuntimeError):
            guard('MSFT', None, None)
        self.assertEqual(calls, ['AAPL'])

    def test_expired_unresolved_hours_remain_visible_in_future_updates(self):
        import tempfile
        from pathlib import Path
        from DataFetcher.MarketDataStore import databentoIdentity, saveBarsToDuckdb
        from DataFetcher.YahooHourlyGapFill import run_incremental_update, sync_window
        with tempfile.TemporaryDirectory() as directory:
            database = str(Path(directory) / 'market.duckdb')
            old = pd.Timestamp('2026-10-22T10:00:00Z')
            now = pd.Timestamp('2026-12-29T12:00:00Z')
            bar = pd.DataFrame({'symbol': ['AAPL'], 'ts': [old], 'open': [10.], 'high': [12.],
                                'low': [9.], 'close': [11.], 'volume': [100.]})
            saveBarsToDuckdb(bar, database, databentoIdentity('ohlcv-1h'))
            def fail(symbol, begin, end):
                raise RuntimeError('offline')
            sync_window(database, 'AAPL', old, old + pd.Timedelta('2h'), fail)
            result = run_incremental_update(database, now, fail)[0]
            self.assertIn((old + pd.Timedelta('1h'), old + pd.Timedelta('2h')), result.unresolved)

    def test_snapshot_cache_does_not_reuse_corrupted_segment(self):
        import os
        import tempfile
        from pathlib import Path
        from unittest.mock import patch
        from DataFetcher.MarketDataStore import databentoIdentity, saveBarsToDuckdb
        from DataFetcher.YahooMarketUpdate import _build_snapshot, _publish_snapshot_pointer

        builder = os.environ.get('BTE_SNAPSHOT_BUILDER')
        if not builder:
            self.skipTest('BTE_SNAPSHOT_BUILDER is not set')
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            database = str(root / 'market.duckdb')
            bar = pd.DataFrame({'symbol': ['AAPL'], 'ts': [pd.Timestamp('2026-12-29T10:00:00Z')],
                                'open': [10.], 'high': [12.], 'low': [9.], 'close': [11.], 'volume': [100.]})
            saveBarsToDuckdb(bar, database, databentoIdentity('ohlcv-1h'))
            snapshot = _build_snapshot(database, root / 'store', Path(builder), ['AAPL'])
            _publish_snapshot_pointer(root / 'store', snapshot)
            segment = next((root / 'store' / 'Segments').glob('*.btedata'))
            segment.write_bytes(b'corrupt')
            with patch('subprocess.Popen', side_effect=RuntimeError('rebuild attempted')):
                with self.assertRaisesRegex(RuntimeError, 'rebuild attempted'):
                    _build_snapshot(database, root / 'store', Path(builder), ['AAPL'])

    @unittest.skipUnless(__import__('os').name == 'posix', 'POSIX subprocess and signal tests require POSIX')
    def test_terminating_updater_reaps_snapshot_builder(self):
        import os
        import signal
        import subprocess
        import sys
        import tempfile
        import time
        from pathlib import Path
        from DataFetcher.MarketDataStore import databentoIdentity, saveBarsToDuckdb

        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            database = str(root / 'market.duckdb')
            bar = pd.DataFrame({'symbol': ['AAPL'], 'ts': [pd.Timestamp('2026-12-29T10:00:00Z')],
                                'open': [10.], 'high': [12.], 'low': [9.], 'close': [11.], 'volume': [100.]})
            saveBarsToDuckdb(bar, database, databentoIdentity('ohlcv-1h'))
            pidfile = root / 'builder.pid'
            builder = root / 'builder.sh'
            builder.write_text(f'#!/bin/sh\necho $$ > "{pidfile}"\nexec sleep 30\n')
            builder.chmod(0o700)
            process = subprocess.Popen([sys.executable, '-m', 'DataFetcher.YahooMarketUpdate',
                '--db-path', database, '--snapshot-store', str(root / 'store'),
                '--snapshot-builder', str(builder)], cwd=Path(__file__).resolve().parents[3],
                stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            try:
                deadline = time.monotonic() + 10
                while not pidfile.exists() and process.poll() is None and time.monotonic() < deadline:
                    time.sleep(0.02)
                if process.poll() is not None:
                    _, stderr = process.communicate()
                    self.fail(f'updater exited before builder started: {stderr.decode(errors="replace")}')
                self.assertTrue(pidfile.exists(), 'builder did not start')
                child_pid = int(pidfile.read_text())
                process.send_signal(signal.SIGTERM)
                process.communicate(timeout=8)
                self.assertEqual(process.returncode, 143)
                with self.assertRaises(ProcessLookupError):
                    os.kill(child_pid, 0)
            finally:
                if process.poll() is None:
                    process.kill()
                    process.communicate()

    def test_regular_session_yahoo_does_not_block_aligned_hour(self):
        import tempfile
        from pathlib import Path
        import duckdb
        from DataFetcher.MarketDataStore import YAHOO_IDENTITY, saveBarsToDuckdb
        from DataFetcher.YahooHourlyGapFill import insert_missing_hours

        with tempfile.TemporaryDirectory() as directory:
            database = str(Path(directory) / 'market.duckdb')
            timestamp = pd.Timestamp('2026-12-29T10:00:00Z')
            bar = pd.DataFrame({'symbol': ['AAPL'], 'ts': [timestamp], 'open': [10.],
                                'high': [12.], 'low': [9.], 'close': [11.], 'volume': [100.]})
            saveBarsToDuckdb(bar, database, YAHOO_IDENTITY)
            self.assertEqual(insert_missing_hours(bar, database), 1)
            with duckdb.connect(database, read_only=True) as connection:
                self.assertEqual(connection.execute('select session from hourlyBars order by session').fetchall(),
                                 [('all',), ('regular',)])

    def test_unverified_old_window_is_not_retried_while_new_tail_is_requested(self):
        import tempfile
        from pathlib import Path
        import duckdb
        from DataFetcher.MarketDataStore import databentoIdentity, saveBarsToDuckdb
        from DataFetcher.YahooHourlyGapFill import sync_window
        with tempfile.TemporaryDirectory() as directory:
            database = str(Path(directory) / 'market.duckdb')
            start = pd.Timestamp('2026-12-29T10:00:00Z')
            bar = pd.DataFrame({'symbol': ['AAPL'], 'ts': [start], 'open': [10.], 'high': [12.],
                                'low': [9.], 'close': [11.], 'volume': [100.]})
            saveBarsToDuckdb(bar, database, databentoIdentity('ohlcv-1h'))
            calls = []
            def empty(symbol, begin, end):
                calls.append((begin, end))
                return pd.DataFrame(index=pd.DatetimeIndex([], tz='UTC'),
                                    columns=['Open', 'High', 'Low', 'Close', 'Volume'])
            sync_window(database, 'AAPL', start, start + pd.Timedelta('2h'), empty,
                        retry_after=pd.Timedelta('6h'), retry_unverified=False)
            with duckdb.connect(database) as connection:
                connection.execute("update yahooUnresolvedHours set checkedAt = current_timestamp - interval 2 hours")
            sync_window(database, 'AAPL', start, start + pd.Timedelta('3h'), empty,
                        retry_after=pd.Timedelta('6h'), retry_unverified=False)
            self.assertEqual(calls, [(start + pd.Timedelta('1h'), start + pd.Timedelta('2h')),
                                     (start + pd.Timedelta('2h'), start + pd.Timedelta('3h'))])

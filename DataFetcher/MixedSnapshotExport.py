"""Export a consistent, source-preserving DuckDB selection to snapshot inputs."""
from __future__ import annotations

import re
from pathlib import Path

from .SourceManifest import sourceFileDeclaration, writeSourceManifest

_SYMBOL = re.compile(r'^[A-Za-z0-9][A-Za-z0-9_.-]*$')


def export_mixed_snapshot_input(db_path: str, output_dir: Path, symbols: list[str]) -> int:
    import duckdb

    if not symbols or any(not isinstance(s, str) or not _SYMBOL.fullmatch(s) for s in symbols):
        raise ValueError('one or more safe symbols are required')
    if len({s.casefold() for s in symbols}) != len(symbols):
        raise ValueError('symbols must be unique on case-insensitive filesystems')
    output = Path(output_dir)
    output.mkdir(parents=True, exist_ok=False)
    connection = duckdb.connect(db_path, read_only=True)
    declarations = []
    total = 0
    try:
        connection.execute('BEGIN TRANSACTION')
        columns = {row[1] for row in connection.execute("PRAGMA table_info('hourlyBars')").fetchall()}
        identity_columns = {'session', 'adjustmentBasis'} & columns
        if identity_columns and identity_columns != {'session', 'adjustmentBasis'}:
            raise ValueError('incomplete source identity')
        if identity_columns:
            condition = "((source = 'databento' AND session = 'all' AND adjustmentBasis = 'raw') OR (source = 'yahoo' AND session = 'all' AND adjustmentBasis = 'unknown'))"
            session = 'session'
            basis = 'adjustmentBasis'
        else:
            condition = "source = 'databento'"
            session = "'all'"
            basis = "'raw'"
        query = f"""
          WITH selected AS (
            SELECT *, ROW_NUMBER() OVER (PARTITION BY symbol, ts ORDER BY
              CASE WHEN source = 'databento' THEN 0 ELSE 1 END) AS priority
            FROM hourlyBars WHERE symbol = ? AND schemaName = 'ohlcv-1h' AND {condition}
              AND date_trunc('hour', ts) = ts
          )
          SELECT symbol, strftime(timezone('UTC', ts), '%Y-%m-%dT%H:%M:%SZ') AS ts,
            CAST(CAST(ROUND(open, 9) AS DECIMAL(19,9)) AS VARCHAR) AS open,
            CAST(CAST(ROUND(high, 9) AS DECIMAL(19,9)) AS VARCHAR) AS high,
            CAST(CAST(ROUND(low, 9) AS DECIMAL(19,9)) AS VARCHAR) AS low,
            CAST(CAST(ROUND(close, 9) AS DECIMAL(19,9)) AS VARCHAR) AS close,
            CAST(CAST(ROUND(volume, 6) AS DECIMAL(19,6)) AS VARCHAR) AS volume,
            source, schemaName, {session} AS session, {basis} AS adjustmentBasis
          FROM selected WHERE priority = 1 ORDER BY ts
        """
        for symbol in sorted(symbols):
            frame = connection.execute(query, [symbol]).fetchdf()
            if frame.empty:
                raise ValueError(f'no aligned data for {symbol}')
            csv_path = output / f'{symbol}.csv'
            frame.to_csv(csv_path, index=False, lineterminator='\n')
            declarations.append(sourceFileDeclaration(csv_path, 'ohlcv-1h'))
            total += len(frame)
        writeSourceManifest(output, declarations)
        connection.execute('COMMIT')
        return total
    except Exception:
        connection.execute('ROLLBACK')
        raise
    finally:
        connection.close()

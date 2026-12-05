from __future__ import annotations

import logging
import math
from typing import Any

import duckdb
import pandas as pd

_LOGGER = logging.getLogger(__name__)


def splitObservation(ticker: Any, raw: pd.DataFrame, start: str, end: str) -> str:
    """Best-effort observations only; never certify coverage or adjustment basis."""
    events: set[str] = set()

    def collect(series: pd.Series) -> None:
        for timestamp, ratio in series.items():
            value = float(ratio)
            if not math.isfinite(value) or value < 0:
                raise ValueError("Invalid split ratio")
            if value == 0:
                continue
            eventTime = pd.Timestamp(timestamp)
            if eventTime.tzinfo is None or pd.isna(eventTime):
                raise ValueError("Split timestamp must be timezone-aware")
            events.add(
                f"event={eventTime.tz_convert('UTC').isoformat()};ratio={value:.17g}"
            )

    historyState = "unavailable"
    if "Stock Splits" in raw.columns:
        try:
            collect(raw["Stock Splits"])
            historyState = "known-unverified" if events else "empty-unverified"
        except (ValueError, TypeError):
            historyState = "failed"
    try:
        splits = ticker.get_splits(period="max")
        if not isinstance(splits, pd.Series):
            queryState = "unavailable"
        else:
            collect(splits)
            queryState = (
                "known-unverified"
                if not splits.empty and (splits != 0).any()
                else "empty-unverified"
            )
    except Exception:
        # Bar acquisition remains useful when the independent event query fails.
        _LOGGER.exception("Yahoo split event query failed; coverage remains unverified")
        queryState = "failed"
    state = "known-unverified" if events else queryState
    windowStart = pd.Timestamp(start)
    windowEnd = pd.Timestamp(end)
    windowStart = (
        windowStart.tz_localize("UTC")
        if windowStart.tzinfo is None
        else windowStart.tz_convert("UTC")
    )
    windowEnd = (
        windowEnd.tz_localize("UTC")
        if windowEnd.tzinfo is None
        else windowEnd.tz_convert("UTC")
    )
    return (
        f"state={state};source=yahoo;query=get_splits;queryPeriod=max;queryState={queryState};"
        f"historyState={historyState};barWindow=[{windowStart.isoformat()} to {windowEnd.isoformat()});"
        "eventScope=provider-returned-history-including-outside-bar-window;coverage=unverified"
        + (";" + ";".join(sorted(events)) if events else "")
    )


def saveSplitObservation(dbPath: str, symbol: str, observation: str) -> None:
    with duckdb.connect(dbPath) as connection:
        connection.execute(
            "CREATE TABLE IF NOT EXISTS yahooSplitObservations (symbol TEXT, observation TEXT, PRIMARY KEY(symbol, observation))"
        )
        connection.execute(
            "INSERT INTO yahooSplitObservations VALUES (?, ?) ON CONFLICT DO NOTHING",
            [symbol, observation],
        )


def loadSplitObservations(connection: duckdb.DuckDBPyConnection, symbol: str) -> str:
    exists = connection.execute(
        "SELECT COUNT(*) FROM information_schema.tables WHERE table_schema='main' AND table_name='yahooSplitObservations'"
    ).fetchone()[0]
    if not exists:
        return "state=unavailable;coverage=unverified;reason=not-checked"
    rows = connection.execute(
        "SELECT observation FROM yahooSplitObservations WHERE symbol=? ORDER BY observation",
        [symbol],
    ).fetchall()
    return (
        " / ".join(str(row[0]) for row in rows)
        or "state=unavailable;coverage=unverified;reason=not-checked"
    )

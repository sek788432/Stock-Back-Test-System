# Manual Trading Results

**Status:** Accepted design; implementation remains in progress.

**Owners:** [Engine and Results](EngineReplayPnL.md), [Data](DataLayer.md),
[Bindings and Frontend](FrontendQt.md), and the
[manual execution decision](../Decisions/ImportantDecisions.md#manual-trading-execution-and-result-identity).

## 1. Result identity and compatibility

Manual Trading uses Result schema 4. Schemas 2 and 3 retain their current
tables, validators, canonical hash frames, saved files, and migration behavior.
Schema 4 is not inferred from a schema-2/3 artifact and those schemas are never
rewritten in place.

Schema 4 retains the shared Result metadata, source-selection, data-span,
capability, and summary tables. It adds:

```sql
CREATE TABLE manual_session(canonical_json TEXT NOT NULL);
CREATE TABLE manual_records(
  sequence INTEGER PRIMARY KEY,
  record_type TEXT NOT NULL,
  timestamp_ms INTEGER NOT NULL,
  canonical_json TEXT NOT NULL
);
CREATE TABLE manual_request_outcomes(
  request_id TEXT PRIMARY KEY,
  payload_hash TEXT NOT NULL,
  first_sequence INTEGER NOT NULL,
  last_sequence INTEGER NOT NULL
);
```

The session table contains one canonical JSON object. It declares
`modeVersion`, `startMode` (`selectedDate` or `randomDayBlind`), the resolved
start bar index and UTC timestamp, initial capital in microdollars, execution
timeframe, price and numeric policy versions, commission and slippage policy,
and the pinned source coverage. The shared run descriptor identifies the one
symbol and immutable Data Selection. `manual_records` is the only functional
event stream for schema 4; it contains no duplicate schema-2/3 canonical rows.

Each record is canonical JSON with an exact `recordType` discriminator. V1
record types and required payloads are:

| Type | Required payload |
|---|---|
| `action` | Stable accepted-action ordinal, source bar index, effective bar index, action kind, requested side/quantity or percentage, and optional protection prices. |
| `order` | Stable order ID, revision, optional OCO group and replaced-order IDs, role, side, order type, quantity, activation bar index, status, and terminal/cancel reason when applicable. |
| `fill` | Stable fill and order IDs, source bar index and timestamp, side, whole-share quantity, fixed-point execution price, notional, fee, slippage attribution, and execution reason. |
| `portfolio` | Source bar index and timestamp, cash, position, open basis, mark, market value, equity, realized P&L, unrealized P&L, total P&L, and return, all in the existing fixed-point units. |
| `warning` | Source bar index and timestamp, stable warning code, and display text. |
| `terminal` | Terminal reason (`UserEnded`, `DataExhausted`, `Interrupted`, `Canceled`, or `Failed`) and the final committed bar index. |

Integer payloads are decimal JSON strings to preserve signed 64-bit values
across JSON implementations. Indices, ordinals, and revisions are nonnegative
JSON integers. Optional IDs and fixed-point levels are explicit `null` values.
The parser rejects unknown keys, missing required keys, noncanonical JSON,
unknown record types, invalid enum strings, numeric overflow, invalid
cross-record links, duplicate IDs/revisions, invalid state transitions, and
out-of-order sequence or bar indexes. `manual_request_outcomes` is operational
deduplication data and is excluded from canonical identity.

## 2. Canonical hash

Schema 4 uses the domain bytes `BTE-MANUAL-TRADING-RESULT`, followed by one
zero byte. It then writes tagged frames using the existing Results frame
encoding: one ASCII tag, one unsigned 64-bit big-endian payload length, and the
payload bytes.

1. `h`: canonical JSON containing schema version 4, mode version, start mode,
   resolved start index and timestamp, execution timeframe, initial capital,
   numeric/cost policies, universe, run range, and the complete immutable Data
   Selection identity and ordered segment spans.
2. `s`: canonical JSON from `manual_session`.
3. `m`: one canonical JSON payload for each `manual_records` row, in contiguous
   sequence order. Its record type is included in the payload.
4. `t`: terminal status, terminal reason, and final fixed-point summary.

Result ID, display name, wall-clock times, file paths, request IDs, UI layout,
indicator visibility and settings, playback speed, blind reveal consent, and
SQLite page bytes are excluded. The actual UTC timestamps and resolved blind
start identity are included. A different random draw that resolves to the same
functional session therefore has the same canonical identity.

## 3. Transaction and recovery boundaries

Source segments are pinned before Staging is visible. The initial transaction
stores the session descriptor and the starting portfolio checkpoint. Every
accepted user action commits its action and all resulting order revisions
atomically before acknowledgement. Every bar transition commits all fills,
order outcomes, warnings, and exactly one portfolio checkpoint atomically
before the execution cursor is acknowledged. The terminal transaction records
the final reason and summary and changes `running` to its terminal status.

Recovery validates SQLite integrity, schema, session descriptor, record
sequence, event order, order/fill links, checkpoint arithmetic, referenced
segments, and the committed canonical prefix before retaining a draft. An
uncommitted tail is discarded by SQLite transaction rollback. A validated
running Staging artifact becomes an `Interrupted` draft at its last committed
checkpoint; it never becomes Completed and it is never resumed. Invalid or
missing references follow the existing quarantine and recovery-notice policy.
Accepted actions with no later committed bar remain visible as pending when the
recovered event ledger says they were accepted.

An ambiguous write failure stops execution and reports the last acknowledged
checkpoint. The client must not retry a mutation with a new request ID.
Reusing a committed request ID with the same payload returns its committed
outcome; the same ID with a different payload is rejected. Request IDs and
payload hashes are durable operational data, but do not affect the Result hash.

Explicit Save publishes the same validated Result ID without rerunning the
Engine. Save failure leaves the recoverable draft and its pins intact. Discard
is an explicit lifecycle operation and releases pins only after validated
artifact removal. A saved review reads only the committed prefix and never
starts the Engine.

## 4. Review routing and blind presentation

Schema 4 routes to Manual Trading's read-only Sessions review. Generic Backtest
Replay rejects schema 4 before rendering. Shared Results rows may display a
Manual Trading type label, but blind rows use a relative session label and must
not expose absolute start/end timestamps, symbol/date combinations, raw event
JSON, source range, or an unmasked tooltip. The dedicated review reconstructs
chart candles from the persisted committed prefix and pinned source spans only.

Blind masking applies to chart axes, crosshair, hover details, accessibility,
orders, fills, trades, equity rows, status and error text, catalog metadata,
window title, and copy/export paths. It remains in effect after restart.
Terminal blind sessions may be revealed only after explicit confirmation.
Reveal metadata is stored outside the canonical Result hash. Missing or
invalid reveal metadata means dates remain hidden. Engine and canonical Results
retain actual UTC timestamps regardless of presentation mode.

## 5. Verification gates

Tests preserve schema-2/3 golden hashes and fixtures while covering schema-4
round trips, unknown schemas, malformed canonical JSON, event ordering, order
revision/OCO links, fixed-point arithmetic, deterministic hashes across
playback speeds, request deduplication, each transaction failure boundary,
crash recovery, missing data, explicit publication, blind-routing guards, and
read-only review without Engine construction.

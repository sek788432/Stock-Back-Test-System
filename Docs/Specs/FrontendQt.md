# Frontend (Qt)

> **Status:** Partially implemented. The current application contains the
> Script editor and first-milestone Python authoring workflow, the limited
> starter and Selectable Conditions Backtest workflows, Python Validate/Run/
> Cancel/Verify controls, Simulated Trading start-day playback, Results management,
> and Replay. Python execution is
> implemented behind the managed-runtime contract. The optional macOS Apple
> Silicon build bundles the pinned profile; the default developer build omits
> it. Complete Results management, broader engine workflows, signed installer
> integration, manual release acceptance, and release-quality UX remain
> planned. Completed runs can be
> persisted and handed directly to Replay.

This spec owns the Qt presentation interface: every screen the user sees, chart
presentation, and how the UI communicates with backend modules without blocking
or acquiring engine authority.

---

## 1. Framework choice — Qt 6 Widgets

The checked-in development baseline requires **Qt 6.8+** with **Widgets** and
currently uses **Qt Charts**; the current CI workflow installs Qt 6.9.x.
Version claims must follow
those files rather than an unpinned "current LTS" label.

### Why Widgets, not QML?

| Criterion | Widgets | QML / Qt Quick |
|---|---|---|
| Native look on desktop (titlebars, menus, file dialogs) | ★★★★★ | ★★★ (needs styling) |
| Engineer ramp-up if you already know C++ | ★★★★★ | ★★★ (JS + property bindings) |
| Tooling on all 3 OSes (Designer, Creator) | mature | mature |
| Performance for tabular data and forms | ★★★★★ | ★★★★ |
| Easy maintenance for one developer | ★★★★★ | ★★★ (JS + C++ split is more files) |

For a single-developer desktop tool that is form-heavy (strategy editor,
dashboards, dialogs), **Widgets wins on maintenance**. The current replay uses
Qt Charts inside a `QChartView`; no repository benchmark establishes an
animation or point-count performance contract.

### Chart direction

Qt Charts remains an implemented development baseline but cannot ship in the
Apache-2.0 distribution under its GPL/commercial terms. The accepted release
direction is a project-owned `QPainter` implementation behind `IChartView`.
The current development view uses separate synchronized price and volume panes,
with one OHLC candle and one colored volume bar per selected UTC Hourly bar or
Daily bucket. Replay progressively presents every selected bar without a fixed
frame cap; the release replacement must preserve this behavior and land with
functional, accessibility, and performance tests before distribution.

---

## 2. Window structure

The current **Help → Build Information** dialog displays launcher-provided
checkout path, branch, commit, dirty state, built executable SHA-256 and
selected immutable snapshot ID. Direct execution without launcher provenance
shows `unavailable` for missing fields. This is a diagnostic identity display,
not a verification of market-data quality or a substitute for testing the
actual launched workflow. The **Quit** action uses `QAction::QuitRole` and
routes to `QApplication::closeAllWindows()`, so macOS Quit and the menu action
run the same Strategy draft save guard as closing the window.

```
┌───────────────────────────────── stockBacktester ─────────────────────┐
│ Help                                                                  │
├───────────────────────────────────────────────────────────────────────┤
│ ┌─ Tabs ──────────────────────────────────────────────────────────┐   │
│ │ [Script] [Backtest] [Trading] [Results] [Replay]   │   │
│ ├─────────────────────────────────────────────────────────────────┤   │
│ │                                                                 │   │
│ │                  (active tab content)                           │   │
│ │                                                                 │   │
│ └─────────────────────────────────────────────────────────────────┘   │
└───────────────────────────────────────────────────────────────────────┘
```

### 2.0 Local market data status

When a local DuckDB and updater environment are configured, the app starts an
update process in the background and schedules another attempt hourly. A status
bar reports progress and **Data Gaps** lists per-symbol unverified history and
intervals; an absent hour can also mean a closed market or no trades. A newly
published mixed snapshot is adopted only after the shared Backtest/Trading
execution slot becomes free. Each started operation keeps its captured snapshot
ID. Selected Data Segments are validated at run time. Simulated Trading shows a
persistent research warning when the selected mixed snapshot includes the Yahoo
fallback contract. The Market Monitor remains a separate manual WebSocket
preview and does not write quotes to DuckDB.

### 2.1 Script tab

The first Python milestone is a focused editor and one recoverable draft, not a
saved Strategy library. It contains a Python source editor with the SMA sample,
whose periods and quantity are defined in its source. Its debug messages
appear in Diagnostics after Run and can be turned off with `debug = False`.
The page offers **Load `.py`**,
**Export `.py`**, **Check**, **Run**, and **Use in Backtest**. Draft source and
parameters are atomically autosaved; one prior valid generation supports
restart recovery. Load performs strict UTF-8 and size checks before replacing
the buffer. A dirty-buffer replacement presents **Save Draft**, **Discard**,
and **Cancel**. Validation displays stable error codes and source line/column
as selectable plain text.

Legacy draft parameter values remain in the persisted draft and are passed to
existing scripts for compatibility. The editor provides no parameter controls.
The source workspace contains a line-numbered, monospaced Python editor. The editor
does not wrap long source lines or rewrite the UTF-8 source for highlighting;
it supports the existing 1 MiB draft limit. Load/Export/Save Draft are grouped
as file actions, Check/Cancel are secondary validation actions. **Run** uses the
current Backtest configuration while keeping the Script page visible.
The symbol and dates can be edited in either page and stay synchronized. Both symbol fields support case-insensitive search and completion for the
active snapshot. A typed symbol must match a listed symbol to run. The status
and captured diagnostics appear on the Script page, where Cancel stops the
active run. If the draft changes during the run, its completion does not overwrite the
new draft's status or diagnostics; the run remains inspectable in Backtest.
**Use in Backtest** remains
the explicit handoff. The recovery draft location is shown on the page. Draft
persistence feedback and current validation/operation feedback use separate
accessible status labels, so
autosave success or failure cannot replace validation progress, cancellation,
or source errors. Empty diagnostics remain hidden; non-empty validation
diagnostics use a collapsed, keyboard-operable disclosure. Run diagnostics
open it automatically. The text is selectable and copyable.

**Use in Backtest** copies the current draft and parameters into Backtest setup
and switches pages; it never asks for consent or starts execution. At Run or
Verify time, the app freezes source, API/template versions, parameters, and the
selected immutable data/configuration identity, then requests explicit consent
for that source hash if needed. Source edits after capture remain a new draft
and cannot change the active execution.

Selectable Conditions remains available in Backtest with its existing form
contract; a complete reusable Strategy library, version history, import, Trash,
and restore are deferred. Nested groups, portfolio gates, generated Python,
and **Edit as Python** remain outside the first milestone.

Replay is entered from a stored Result and never starts a worker.

### 2.2 Backtest tab

The implemented page exposes symbol, range, capital, and whole-share quantity
controls plus a strategy selector. The fixed starter strategy remains available;
the Selectable Conditions option provides flat ALL/ANY buy and sell groups over
bar fields, close-change percentage, and the implemented indicator catalog. It
reports the run status, cash, position,
market value, equity, P&L, processed-bar count, and every fill in a multi-row
trade log. Each range calendar provides a directly selectable year dropdown
alongside the month control instead of requiring repeated previous/next
navigation. This is an incremental implementation of the layout below; saved
Run Configurations, the equity curve, complete metrics, and sortable/proxy-model
trade-log behavior remain planned.

Each Selectable Conditions metric updates its threshold suffix, tooltip, and
accessible description immediately to explain USD price or difference,
percent-point change, 0–100 oscillator level, or shares, with a concrete
example. This is a display-only mapping; it neither rescales the threshold nor
changes the condition's numeric domain. Period tooltips say actual bars
and explain warm-up. Metrics whose formula does not use a period say so;
their period remains visible and editable because its existing typed value
participates in strategy identity. This display-only slice does not normalize
that value or change identity semantics.

The Backtest page keeps one emphasized action for each state: **Run Backtest**
while idle when no current Result ID is available, **Cancel** while a Backtest
run or reproducibility verification is active, and **Save & Replay** when a
completed result has an available Result ID. Save Result and rerun remain
available as secondary actions. While a run is
active, the fill area says fills will appear when the run completes. A
completed run with no fills shows a compact empty state instead of a blank
table, while a run with fills shows the trade log. Equity and P&L lead the
visible summary; cash, position, market value, and processed bars are secondary.
Empty diagnostics stay hidden, and available
diagnostics remain in a collapsed, keyboard-operable disclosure with selectable
text. Run failures keep their status beside the Backtest controls and expose
their diagnostic text through the same disclosure. At 1024×768, the run
configuration, primary action, and current status remain visible, including
when Selectable Conditions is chosen. These presentation states do not alter
engine status, Result identity, saved data, or replay behavior.

| Region | Content |
|---|---|
| Top toolbar | Universe, range, timeframe, capital, costs, and Strategy from the Run Configuration; **Run** starts the default single active Backtest. |
| Center | Equity curve (`QLineSeries`) and optional presentation-only buy-and-hold overlay; benchmark alpha/beta remains deferred. |
| Right side panel | Summary metrics: total return, CAGR, Sharpe, max drawdown, win rate, # trades, exposure. |
| Bottom | Sortable trade log table (`QTableView` + `QSortFilterProxyModel`). |

**Cross-link.** A completed or diagnostic stored Result has a dedicated **Open
Replay** action.

The Script page exposes **Check** and **Cancel** for factory validation;
Backtest exposes Python **Run**, **Verify Reproducibility**, and a shared
**Cancel** action. These UI paths, source-hash consent, draft handoff, and
coordinator progress are implemented. The default developer app omits the
pinned managed runtime and reports a structured runtime-unavailable diagnostic.
Configure the macOS Apple Silicon app with
`BTE_BUNDLE_MANAGED_PYTHON_RUNTIME=ON` to assemble and embed the verified
profile; the optional bundle test starts a worker with that real profile. Signed
installer integration and manual end-to-end release acceptance remain planned.

Validate checks static constraints and the factory in a fresh managed worker
after hash-scoped consent; it creates no Result. Run freezes and executes one
source/parameter snapshot. The run panel shows bounded structured logs,
traceback with source line, terminal error code, fills, and Save Result / Save
& Replay / Discard actions. A normal run has no verification evidence and is
not shown with a verified label. The label appears only when matching three-run
evidence is available. If reading that evidence fails after a completed run,
the Result remains available and run diagnostics show the verification-status
warning.

Verify Reproducibility launches three fresh workers sequentially from one
frozen functional-input identity and shows attempt progress 1/3 through 3/3.
Cancel, mismatch, failure, and interruption remain distinct and never produce
a verified label. Only three completed attempts with identical canonical
hashes and inputs do. The verification record references each Result ID and
status/hash, stays separate from Result canonical records, and does not
auto-publish attempts. The user may continue editing the draft while a run is
active; edits to the current draft cannot change the frozen input used by
that run.

### 2.3 Replay tab — implemented modes and deferred UX

Replay opens saved Backtest Results. Use the saved Result picker or Backtest's
**Save & Replay**. Symbol and starting capital come from the stored run.
The **From (UTC)** and **Through (UTC)** dates default to the full stored
backtest period. Adjust either date to replay a smaller inclusive UTC date
range. Playback starts at the first available bar in the range and stops at
the last. Portfolio values still include earlier activity from the stored run.

The implemented limited **Result Replay** mode asynchronously lists and opens
validated `.bteresult` artifacts and retained Data Segments. It supports Hourly
and UTC Daily presentation, immediate first-frame display, cancellation and
stale-request rejection, step/back/seek/playback, an untruncated progressive
candle prefix, volume, synchronized persisted fill markers/rows, post-slice
portfolio values, partial-day labelling, and terminal reasons. Hourly can replay
every saved hourly candle and UTC Daily every aggregate daily candle over the
same saved range. Changing timeframe preserves the current UTC date when
that date exists in the destination timeline. Within that date, Replay restores
the first destination frame at or after the current anchor time, or the date's
final frame when the anchor is later than its available bars. A Daily-to-Hourly
switch anchors at UTC midnight, so a date whose first hourly bar is at 01:00
resumes at that first actual bar. Replay setup is collapsed by default behind a
keyboard-focusable **Show replay setup** toggle. The chart has
a 500-pixel minimum height, occupies at least 55% of the Replay viewport at the
tested 1024×768, 1200×800, and 1440×900 sizes, and shares a vertical splitter
with the portfolio/trade details so users can adjust their relative height.
At 1024×768, 1200×800, and 1440×900, expanded setup groups the saved
Result and UTC date controls. The collapsed setup shows the active Result and
catalog status. It does not invoke Strategy,
Python, indicator scheduling, order evaluation, or Engine execution. Complete
warning/log/metric presentation and marker detail interaction remain planned. A
limited Results-management page is implemented.

When no candles have been reached, the chart replaces empty axes with an
actionable message and hides the unused volume pane. Playback, seek, and zoom
actions that cannot operate stay disabled. Result seeking is enabled only for a nonempty selected range. Each time Replay
becomes visible, it refreshes the saved Result selector without resetting the
current result or cursor. If a Result open is pending, refresh waits for it.

The headline UX. Layout:

```
┌─────────────────────────────────────────────────────────────────────┐
│  ▸ Show replay setup                                                │
│  ◀ Back  ▶ Play  Step   Speed [1× 5× 10× max]  ███████░░░  Out In  │
├─────────────────────────────────────────────────────────────────────┤
│                                                                     │
│        ▲                                                            │
│        │       ╷  ╷  ╶─                                             │
│        │   ╷╷  │  │     ▼ Sell @ 187.20                             │
│        │  ╶┤│ ╶┤  │                                                 │
│        │   ││  │  │     ▲ Buy  @ 173.40                             │
│        │   │   │  │                                                 │
│        └──────────────────────────────────────────────────►         │
│                                                                     │
├──────────────────┬──────────────────────────────────────────────────┤
│  Cash:  $9,830   │   Equity curve so far  ╱╲╱╲╱╲                    │
│  Held:  20 AAPL  │                                                  │
│  Mkt:   $3,744   │   Realized P/L:  +$214.30                        │
│  Total: $13,574  │   Unrealized:    -$ 12.10                        │
└──────────────────┴──────────────────────────────────────────────────┘
             ↕ draggable chart/details splitter
```

Interactions:
- **Speed control** — 1× presents one persisted slice per second; max presents
  records without intentional delay. It does not pace engine execution.
- **Pause / Step** — `Space` pauses/resumes presentation; `→` presents the next
  persisted slice. Presentation starts with one candle; playback, step, speed,
  seek, and back grow or shrink the visible `0..cursor` candle prefix together
  with its portfolio state. Reached candles are not discarded after 500 frames.
- **Scrub bar** — seek within validated persisted checkpoints/records and
  referenced bars; seeking never reconstructs fills by rerunning the engine.
  Fill markers and synchronized trade rows appear with the persisted fill bar;
  rewinding hides both future candles and their fills.
- **Trade markers** — persisted buys use green upward triangles and sells use
  red downward triangles. A Buy glyph is placed below the containing candle's
  low; a Sell glyph is placed above its high. Both share that candle's x-position,
  so the visual mark remains adjacent to the correct K bar. The 16-pixel glyph
  bounding box leaves sixteen logical pixels of clearance from the wick; its
  triangle tip is slightly farther away. A fixed 33-pixel display reserve on
  each price edge prevents clipping at supported Replay sizes. The pixel-derived
  padding is capped at half the visible price span for very short plots; the
  existing one-USD display-padding floor still applies to flat/near-flat prices.
  Plots under 132 logical pixels may not fit the full reserve. Height-only
  resize recalculates this reserve. Price ticks may extend below zero as visual
  whitespace for a positive low near zero; the stored OHLC and financial values
  are never changed.
  Buy fills sharing a displayed candle use one triangle without a leader. Its
  tooltip retains the first reached fill's details and, for multiple Buys,
  states the reached fill count and points to the complete trade log. Group by
  displayed candle, not identical fill time: Hourly uses its source bar and
  Daily uses its UTC-date candle. Coincident Sell fills remain deterministically
  separated with leader lines; a single Sell has no leader. Every fill's exact
  timestamp and price remain unchanged in persisted results and synchronized
  per-fill trade rows. The chart retains one price point per fill at its
  containing candle's x slot, not an exact-time x coordinate. Rewind/replacement resets groups and their counts; future
  fills cannot contribute to a displayed tooltip. Daily glyphs anchor to their containing UTC candle
  while retaining the actual fill time. Click-to-open fill details remains
  planned.
- **Cursor inspector** — the current Qt Charts adapter has a crosshair; an
  OHLCV/indicator side popup remains planned.
- **Volume** — the current adapter draws one direction-colored histogram bar
  per selected K bar in a separate lower pane. Its UTC time axis shares the
  upper price pane's range and horizontal plot geometry; its y axis shows
  whole shares independently of quote-price ticks. The planned project-owned
  release chart may replace the adapter without changing the saved OHLCV.

### 2.4 Results tab

The current Results tab has a limited asynchronous saved/Trash catalog,
read-only details, same-ID Open Replay, Rename, confirmed Move to Trash and
Restore. The catalog and detail content stay side by side: the compact catalog
is on the left, and the detail pane scrolls vertically independently of the
catalog's row scrolling. A new selection clears the previous detail context;
**View Details** loads the selected Result and starts its details at the top.
Refreshing the same location keeps the selected immutable Result ID and
detail scroll position if that Result remains available; a missing Result or a
Saved Results/Trash switch clears the old selection and detail context. The
detail pane is keyboard focusable and supports Page Up/Page Down, and the
catalog has no horizontal scrolling. The layout supports 1024×768, 1200×800,
and 1440×900 windows.

A saved Result's optional display name is shown first in the catalog and Replay
selector; the immutable ID remains visible in the read-only detail content and
is still used for all navigation and storage operations. The Backtest save
actions offer an optional name field, and legacy unnamed artifacts display
their ID.
The current proxy-model catalog filters by case-insensitive name or Result ID,
status, saved UTC date, verified Strategy ID, universe/symbol, timeframe, and
overlapping UTC run date. A filter or refresh keeps the exact selected Result
ID only while it remains visible; hidden or unavailable selections clear their
details and gated actions. Metadata filters consume fields copied from a fully
validated Result and its integrity-checked summary index.

The accepted complete page is separate from Script. Its proxy-model table
shows the stored result's Strategy, universe, timeframe, range, status,
completion time,
valid total return, result-schema version, canonical-hash state, and data
availability. Actions are Show Details, Open Replay, Compare, Export, Import,
Move to Trash, and Restore. Filters cover Strategy, universe/symbol, timeframe,
status, and date, with separate Active and 30-day Trash views.

Imports are untrusted data. The UI validates them without executing embedded
source. **Open Replay** remains disabled with a structured reason when the
result or referenced data is invalid or unavailable.

The current **View Details** pane lists the persisted capabilities for schema-2
and schema-3 Results as Supported or Unavailable. It also shows persisted
warning records as selectable plain text; when no warning was recorded it says
so explicitly. Unavailable families remain unavailable and are not represented
by synthesized values. The details heading stays visible above a word-wrapped,
selectable plain-text viewport. Long unbroken tokens wrap within the viewport
instead of widening the details pane. The viewport scrolls vertically only when
its content exceeds the pane, remains keyboard-focusable, and keeps the list
beside the details. Selecting another Result starts the viewport at the top;
refreshing the same selected Result preserves its scroll position. Tab from the
result list reaches the details viewport before the focus sequence returns to
the toolbar.

---

### 2.5 Trading tab — recorded simulation and blind practice

The **Trading** tab is titled **Simulated Trading**. Its symbol picker shares the
verified symbol model with Backtest, supports case-insensitive filtering, and
remains disabled until the snapshot symbol list is available. It asynchronously
loads the selected symbol's immutable `ohlcv-1h` snapshot, resolves
**Select Date** to the first actual data-day bar on or after the requested UTC
date, or chooses **Random Day (Blind)** uniformly across distinct eligible UTC
data days. An eligible start has at least one later actual bar. Empty,
unsupported, or exhausted selections display a status and do not enable
playback. The chart starts with the selected bar. **Step** reveals one more
actual bar. **Play/Pause** uses 1×, 2× or 5× presentation speed and reveals
only the reached prefix. Snapshot loading and
date resolution stay in Bindings. The chart labels blind bars with relative
days and its accessible chart summary uses a relative bar ordinal. The page
also provides a whole-share Buy, Sell Short and full-position Close order ticket.
Buy, Sell Short and Close
commands are admitted at the latest reached close and use the next actual bar
open with the existing adverse-slippage policy. Entry sizing accepts whole shares
or a percentage of available cash; percentage size floors to the largest
affordable whole-share amount using the reached close plus estimated slippage
and reserves that estimate. Short entries require available cash to cover the
estimated position notional and may produce negative equity after adverse price
movement. A working market order can be canceled before the
next bar. The account panel reports fixed-point cash, equity, position shares,
and realized/unrealized P&L from the Bindings adapter over the Engine. The setup
locks after the session starts. A resizable history area shows Orders, Fills,
Closed Trades, and the per-bar Equity Curve. Blind-session history uses relative
day and bar labels and does not display absolute timestamps.
Numeric Stop Loss and Take Profit
controls accept cents and apply protection from the next actual bar. Stops sit
below the current price for long positions and above it for short positions,
with targets on the opposite side. Edits pause
playback, invalid changes preserve the prior accepted levels, and removal is
explicit. Accepted protection is drawn as draggable, color-distinct chart lines;
the price axis includes accepted levels even when they are outside the visible
candles, so both lines remain visible and draggable.
Dragging pauses playback, previews a cent-snapped level, and commits on release
inside the price pane. Escape and release outside cancel the preview. A stop wins
if both levels touch within one bar. Optional chart indicators include SMA 20,
SMA 50, EMA 20, Bollinger Bands, MACD, RSI, and stochastic %K/%D. Indicator
visibility is user-controlled and saved as presentation preferences; MACD, RSI,
and stochastic use resizable lower panes.

Recorded sessions write canonical schema-4 action, order, fill, portfolio,
warning, and terminal events while trading. **Sessions** opens saved and
recoverable drafts in read-only review; drafts can be explicitly saved or
discarded. Save publishes the same recorded result without rerunning the engine.
When a Result remains valid but its pinned data is unavailable, Sessions keeps
the entry visible with an unavailable status and explains the error on open.
An interrupted running session is recovered as a read-only draft at its last
committed checkpoint. Ambiguous journal-write failures freeze trading and offer
recovery on the next app launch. Closing an active recorded session prompts the
user to keep editing, end and save, or end and discard.
Backtest runs and reproducibility verification share one app-wide execution
slot with Simulated Trading sessions; a second Engine operation is rejected until
the current run or session releases the slot.

Blind dates remain hidden in playback, accessible chart summaries, axes,
trade-marker tooltips, account history, Results rows, and generic Replay routes.
The chart, tables, and status use relative day/bar labels.
Revealing a terminal blind session requires confirmation; reveal preference is
presentation metadata outside the canonical Result hash. Generic Replay rejects
Simulated Trading results and routes them to the read-only Sessions review.

### 2.6 Market Monitor tab — developer-only dual-track research monitor

The **Market Monitor** tab (`MarketMonitorTab`) is a standalone macOS/POSIX
developer research page mounted after **Replay**. It supervises an explicitly
configured external Python interpreter running
`DataFetcher/YahooDualTrackMonitor.py` over a single UI-thread `QProcess` and
parses bounded JSON lines (`schema_version: 1`, 64 KiB line limit, 512 KiB
buffer limit, 200-line diagnostics log).

- **Strict manual start:** the tab starts idle and never connects to Yahoo on
  startup or tab switch. It displays a concise warning banner covering the
  unofficial dual-track source (WebSocket tick preview plus HTTP OHLCV polling
  with `1h` default and optional `1m`), unknown latency/finality/adjustment
  basis, and Yahoo Terms of Service authorization requirements. Advanced path
  and polling options (`Bar Interval`, `Poll Interval`, `Timeout`, `Stale
  Threshold`, `Python Executable`, `Monitor Script`) sit inside a collapsible
  **Developer Settings** group that defaults to collapsed when valid paths are
  configured and auto-expands when missing or invalid.
- **Complete isolation:** it does not reuse the bundled strategy Python
  runtime, never falls back to system Python or auto-installs packages, writes
  no DuckDB or Result files, and does not interact with Backtest or Simulated
  Trading.
- **Distinct dual-track presentation:** WSS preview ticks (`is_final_ohlcv:
  false`) populate price, colorized signed change/percent, session, day volume,
  and compact UTC receipt time separately from HTTP OHLCV bars (`is_final_ohlcv:
  false`, `bar_interval: "1h" | "1m"`), whose finality is unverified; they adapt column headers (`1h` / `1m`),
  render missing volume/OHLC as `N/A`, and show symbol identity plus local
  `new`/`revised` change markers. Full ISO-8601 timestamps stay in cell
  tooltips. Per-symbol HTTP failures aggregate cleanly across requested symbols
  (`Active`, `Partial (X/Y failed)`, `Failing (X/Y)`, `Exhausted`) so one
  invalid ticker does not mask healthy symbols as globally exhausted; row
  status cells combine WSS and HTTP states, sanitized allowlisted error `detail`
  codes appear in the diagnostics log and tooltips, and the log auto-clears on
  restart with a manual **Clear Log** button and auto-scroll.
- **Bounded shutdown and platform scope:** stopping or closing the window sends
  `SIGTERM`, waits up to the bounded termination timeout, and escalates to
  `SIGKILL` if needed. Windows is visibly disabled as unsupported.

## 3. View-model seam

Catalog requests carry value-owned entries and typed recovery notices from
one opened Results store. Results, Replay, and Backtest's Unsaved Runs show
English preservation warnings beside usable entries; Replay keeps these
warnings outside its collapsed setup. The warning text is plain, selectable
text and does not offer deletion, quarantine, or automatic repair. A subsequent
successful catalog refresh replaces the notices, including hiding an empty
notice set. Catalog initialization failures remain distinct from a successful
catalog containing preserved-artifact notices. The notice label exposes the
same current English text through its accessible name and is hidden when a
successful refresh returns no notices.

- **Implemented baseline:**
  [`ReplaySessionVm`](../../Src/Bindings/Include/Bte/Bindings/ReplaySessionVm.h)
  is a synchronous, dependency-light adapter over the current bar-only Replay.
  It owns the backend with `std::unique_ptr`; its portfolio values are explicitly
  placeholders, not engine accounting.
- **Implemented result adapter:**
  [`ResultReplay`](../../Src/Bindings/Include/Bte/Bindings/ResultReplay.h)
  validates persisted results/data and exposes indexed immutable presentation
  frames. Its complete immutable timeline is the chart context; its bounded
  cursor history is not a chart-window contract. `ReplayTab` owns independent
  catalog and open
  [`ResultReplayRequests`](../../Src/Bindings/Include/Bte/Bindings/ResultReplayRequests.h)
  channels; those Bindings objects own concurrency, cancellation,
  per-channel stale-generation rejection, and queued immutable completion.
- **Target:** Qt-facing adapters receive immutable progress/result values from
  an engine worker through queued delivery. Views never hold backend pointers or
  call widgets from workers.
- **Python execution target:** an owned Bindings session carries immutable
  source/configuration values into Engine and owns the associated
  `PythonWorkerStrategy`. A generation ID travels with Validate, Run, Cancel,
  and Verify completions; a view applies only values for its live request and
  current widget lifetime. Destroying or switching a page cannot deliver a
  stale completion to a replacement draft. Cancel reaches the active parent
  process even while the worker is blocked in user code.
- Fixed-point `Money`, `Price`, and `Quantity` remain authoritative through the
  engine/result seam. Conversion to display numbers or strings occurs only in
  the presentation adapter.
- Empty successful values and typed failures remain distinct; adapters surface
  structured errors instead of substituting empty charts or placeholder state.

---

## 4. Chart abstraction

The implemented development
[`IChartView`](../../Src/Frontend/Include/Bte/Frontend/IChartView.h) seam can
replace or append bars and set or clear persisted fill markers.
`QtChartsCandlestickView` renders price candles over aligned per-bar volume,
persisted Buy/Sell markers, crosshair, pan, and zoom. Its Hourly time labels
include date and hour, Daily labels include date, and the time axis declares
UTC. Price and volume use separate y axes, so shares cannot rescale quote
prices. Both use ordered actual-bar slots and one bottom UTC-label row in a
visually continuous, vertically stacked chart surface; the plot reserves
approximately 80–85% of its
height for price and 15–20% for volume. The default sliding viewport targets
roughly 24 pixels per selected bar slot and a 16–20-pixel candle body; zoom
adjusts density and body width.
Price auto-range uses the high and low of candles in the visible viewport and,
in Trading, any active protective prices;
reached candles outside the viewport do not affect its scale. Volume auto-range
uses only visible volume and includes zero. Flat prices, high-volume extremes,
sparse prefixes, and zero-volume series retain finite, readable scales. Trade
markers may reserve visual padding beyond the candle range, but they do not
change the price data range.
`ResultReplay` owns the validated immutable timeline and replay cursor.
`ReplayTab` coordinates playback and viewport controls; the chart widget owns
`ReplayBarViewport`, the visual transform, slot mapping, autoscaling, and
drawing. One slot mapping drives candles, volume, markers, and UTC axes so
their coordinates cannot drift. Empty timelines make viewport operations
no-ops; wheel zoom is bounded, and pan, zoom, and resize remain clamped to
reached bars. When a candle has been reached, the viewport keeps at least one
candle visible. Result and data failures retain their structured errors rather
than being presented as fabricated or apparently successful replay data.
Price and volume use automatic plot layout with shared left insets so rendered
grids and series agree. Geometry updates are queued to avoid reentering Qt's
axis-range notifications. Insets retain their largest intrinsic label width,
not the already compensated plot position, so changing labels cannot accumulate
rounded blank margins during playback. This reservation is retained within a
timeline to avoid visible-boundary feedback, and reset on timeline replacement
or timeframe change. Volume batches replace hidden-series points once; newly
reached trade rows emit one insertion and one bounded cell-update notification.
When zoom temporarily hides the newest reached candle, Follow latest can
recenter immediately even before another replay frame arrives. Horizontal pan
enters Review history without changing the replay cursor, and playback does
not move the reviewed range. Wheel zoom anchors near the pointer;
button zoom anchors at the viewport center. Reset restores default density and
Follow latest. Fit reached bars is available only when each candle remains
legible. Timeframe changes rebuild the displayed series and reset viewport
state; resizing preserves the visible anchor as far as the new width allows.
Viewport navigation never changes the immutable result timeline or reveals
bars beyond the replay cursor. The accepted release adapter is project-owned
`QPainter`; it must not leak rendering types into the backend or alter
persisted ordering.

Indicator/corporate-action overlays, accessible marker-detail navigation, and
the release chart remain planned interface additions. K-line Replay consumes
persisted result values rather than asking the chart to execute engine logic.

---

## 5. Persistence

| What | Location contract | Format/status |
|---|---|---|
| Script | `QStandardPaths::AppLocalDataLocation/Strategies/PythonDraft` | One recoverable `python-draft.json` plus its previous recovery copy; users can import and export source as `.py`. A saved Strategy library is not implemented. |
| Backtest Results | `QStandardPaths::AppLocalDataLocation/Results/{Staging,Drafts,Results,Trash,Quarantine,Leases}` | Schema-2 and schema-3 `.bteresult` artifacts use opaque 32-digit lowercase hexadecimal Result IDs. The limited management UI supports the implemented catalog actions; the complete page remains planned. |
| Data and runtimes | Immutable release snapshots are under `QStandardPaths::AppLocalDataLocation/Data`; the managed runtime is bundled under app `Resources/RuntimeProfiles/{profileId}`. | Referenced immutable data segments and the optional pinned macOS runtime bundle are implemented. Runtime profiles are not stored in a user-writable app-data directory. |
| Settings and layout | OS-appropriate application data directory | Planned UI-only state; never a mutable market-data path |

One future Core path resolver owns these locations and is redirectable in tests.
Writers stage, validate, flush, and promote artifacts without clobbering on
the same filesystem.

---

## 6. Theming

Light/dark theming, QSS resources, and matching Qt Charts themes are planned.
Exact resource paths are not a public contract until the files exist.

---

## 7. Internationalization

Wrap all user-visible strings in `tr(...)`. Translation catalogs are planned;
their exact paths are not a current contract.

---

## 8. Accessibility

- Every widget has `accessibleName`.
- Every action is keyboard-accessible. Tab can focus the Replay page itself
  and shows a visible focus indicator; while it has focus, Replay shortcuts
  include `Space` play/pause and arrow-key stepping. Focused controls retain
  their native keyboard behavior.
- The Replay chart shows a compact accessible summary that updates
  with the latest reached bar's UTC time, OHLCV, reached-bar count, and buy/sell
  fill counts accumulated among reached bars. The summary is hidden while no
  candles are loaded. Before playback starts, the chart explains how to reach
  the first bar. The description is available from both the chart adapter and
  its Qt Charts viewport.
- The empty chart state gives the next action in visible text and the same
  accessible description. Playback actions are disabled when no timeline is
  loaded, and backward stepping or zoom stays disabled until reached bars
  support those actions.
- The Replay trade log has the accessible name `Trade log`, is reachable by
  Tab from the seek control, and supports single-row keyboard navigation.
  Persisted fill rows expose their buy/sell details through accessible
  descriptions.
- Color choices for buy/sell markers also use shape (▲/▼) so colorblind users still distinguish.

---

## 9. Tests

Current registered frontend tests cover the application shell, current Backtest
page, bar-only and result-backed Replay states, asynchronous switching and
destruction, the Qt Charts candle/volume/marker adapter, and Bindings result
frames. The Python Script milestone also covers status ownership during
autosave/cancellation, the standalone line-numbered syntax editor, responsive
workspace geometry at the 960 px threshold, diagnostics keyboard/copy behavior,
and action reachability at supported desktop sizes. It also covers draft
editing, import/export, validation and consent flows, plus a managed-runtime GUI
backtest that saves and opens the ordinary result in Replay when the runtime is
available. These tests do not prove saved Strategy/complete Result library
pages, the full five-row editor, or the project-owned release chart.

The remaining future behaviors require positive, negative, and boundary tests
for one/five/six condition rows, invalid conditions, responsive layout, inner
scroll threshold, keyboard reorder, complete Result library flows, hash/schema
failures, Trash/Restore, atomic recovery, and **Open Replay** eligibility. The
release chart also requires deterministic render-geometry, interaction, and
accessibility tests; visual inspection alone is not evidence.

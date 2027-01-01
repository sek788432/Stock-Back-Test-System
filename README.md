# Stock-Back-Test-System

A cross-platform C++ desktop application for backtesting and replaying stock trading strategies, with a Python pipeline that ingests Databento OHLCV bars into DuckDB.

> **Current status:** the repository implements CSV-backed K-line playback,
> a streaming technical-indicator catalog, a limited trading simulator,
> and a limited Selectable Conditions
> path. The Backtest page can combine up to two typed buy
> conditions and two typed sell conditions with ALL/ANY logic; signals are
> long-only orders eligible at the next actual bar open. The current single-symbol
> path records `.bteresult` files and presents retained immutable segments,
> volume, fills, and portfolio values in Replay. Complete order/accounting and
> public release snapshots remain planned. The Python editor, Backtest
> integration, worker backend, C++ SMA scheduling, bounded history transport,
> reproducibility evidence, and optional macOS Apple Silicon runtime bundle are
> implemented and covered by tests. The default developer build omits that
> profile; the documented bundle build includes CPython so users need not
> install it separately. Signed installer integration and manual release
> acceptance remain planned. See
> [`Docs/Specs/BacktestReplayProduct.md`](Docs/Specs/BacktestReplayProduct.md)
> for exact capability status.

> Simulated Trading supports selecting symbols from the verified local snapshot,
> date-based or blind hourly playback, long-only paper orders with stop/target
> protection, session P&L, and saved session review. Multi-symbol, short-sale,
> non-hourly execution, and public market-data distribution are not supported.

> **Local market data:** when the user-owned DuckDB and updater environment are
> configured, the desktop app updates existing symbols in the background and
> builds immutable mixed-source research snapshots. Existing Databento rows are
> preserved; Yahoo fallback coverage and adjustment basis are unverified. The
> **Data Gaps** view distinguishes unverified intervals from confirmed trading.
> Public-release data requirements are unchanged.

> **Engine authority:** the accepted trading engine is project-owned C++.
> Selectable Conditions and the managed Python worker may submit commands to it;
> neither Python nor K-line Replay is a second execution engine.

> **AI agents:** read [`AGENTS.md`](AGENTS.md) before touching anything in this repo. It's mandatory.

## Where to start

| You are… | Start with |
|---|---|
| AI coding agent | [`AGENTS.md`](AGENTS.md) → [`Docs/Governance/AGENTS.md`](Docs/Governance/AGENTS.md) |
| Human contributor | [`Docs/Governance/CONTRIBUTING.md`](Docs/Governance/CONTRIBUTING.md) → [`Docs/Onboarding.md`](Docs/Onboarding.md) |
| Reading the design | [`Docs/Specs/`](Docs/Specs/README.md) |
| Reading the Backtest and Replay contract | [`Docs/Specs/EngineReplayPnL.md`](Docs/Specs/EngineReplayPnL.md) |
| Building the C++ tree | [`Docs/BUILD.md`](Docs/BUILD.md) (`./RunTest.sh` builds and runs unit tests) |
| Reviewing a PR | [`Docs/ReviewPlaybook.md`](Docs/ReviewPlaybook.md) |
| Cutting a release | [`Docs/ReleaseProcess.md`](Docs/ReleaseProcess.md) |
| Looking for license / changelog | [`LICENSE`](LICENSE) / [`Docs/Governance/CHANGELOG.md`](Docs/Governance/CHANGELOG.md) |

## Repository layout

| Path | What's there |
|---|---|
| [`DataFetcher/`](DataFetcher/README.md) | Python pipeline (Databento → DuckDB → CSV). |
| `StockData/` | Data files (DuckDB + extracted CSVs). |
| `Src/` | C++ backend modules, Qt bindings/frontend, and application shell. Build instructions: [`Docs/BUILD.md`](Docs/BUILD.md). |
| [`Docs/Specs/`](Docs/Specs/README.md) | System architecture and module specs. |
| [`Docs/Governance/`](Docs/Governance/) | `AGENTS.md`, `CONTRIBUTING.md`, and `CHANGELOG.md`; the Apache-2.0 project license is at repository root. |
| [`Docs/Decisions/`](Docs/Decisions/) | Living important decisions and the dependency inventory. |
| [`.agents/skills/`](.agents/skills/README.md) | The canonical project skills for AI agents, including repository-specific C++ rules. |
| [`.github/`](.github/) | PR/issue templates and the implemented CI workflow. |
| [`Tools/DocumentationPolicy.json`](Tools/DocumentationPolicy.json) | Exact documentation paths and ownership groups enforced by the project standards checker. |

Module-specific docs live next to their code (e.g. [`DataFetcher/README.md`](DataFetcher/README.md)). The architectural specs live under [`Docs/Specs/`](Docs/Specs/README.md).

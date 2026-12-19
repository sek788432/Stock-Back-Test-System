#pragma once

#include "Bte/Core/Bar.h"
#include "Bte/Core/Cancellation.h"
#include "Bte/Core/Result.h"
#include "Bte/Data/ReleaseSnapshot.h"
#include "Bte/Results/ResultStore.h"
#include "Bte/Strategy/SelectableStrategy.h"
#include "Bte/Strategy/Strategy.h"

#include <algorithm> // IWYU pragma: keep
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace bte::engine {

inline constexpr std::int64_t maximumStarterQuantityShares =
    strategy::maximumStrategyQuantityShares;

enum class StarterOrderStatus : std::uint8_t {
  filled,
  rejectedInsufficientCash,
  cancelledNoFutureMarketData,
  completedNoSignal,
};

enum class BacktestOrderSide : std::uint8_t { buy, sell };

struct BacktestRequest {
  std::vector<core::Bar> bars;
  /// Optional actual pre-range bars for a strategy's bounded warm-up/history.
  /// They are never executed, persisted, or shown in Replay.
  // NOLINTNEXTLINE(readability-redundant-member-init): aggregate defaults.
  std::vector<core::Bar> historyBars{};
  std::string symbol = "PRIMARY";
  std::int64_t initialCapitalMicrodollars = 0;
  std::int64_t quantityShares = 0;
  std::optional<strategy::SelectableStrategyPlan> selectableStrategy =
      std::nullopt;
  /// Immutable snapshot context for Task 17; it is never processed as a bar.
  std::optional<strategy::PreviousDataDayClose> previousDataDayClose =
      std::nullopt;
  /// Bounded immutable UTC data-day history; warm-up summaries are never bars.
  // NOLINTNEXTLINE(readability-redundant-member-init): aggregate defaults.
  std::vector<strategy::PreviousDataDaySummary> previousDataDays{};
  /// When supplied, a different last actual bar produces an Incomplete
  /// StaleFinalMark diagnostic instead of eligible final metrics.
  std::optional<core::Timestamp> requiredFinalMarkTimestamp = std::nullopt;
  /// Exact snapshot values corresponding to `bars` when executing recorded
  /// immutable data; empty for the floating-point developer path.
  // NOLINTNEXTLINE(readability-redundant-member-init): aggregate defaults.
  std::vector<data::SnapshotBar> authoritativeBars{};
};

struct BacktestFill {
  core::Timestamp timestamp;
  BacktestOrderSide side = BacktestOrderSide::buy;
  std::int64_t quantityShares = 0;
  std::int64_t priceNanodollars = 0;
  std::int64_t amountMicrodollars = 0;
};

struct BacktestResult {
  StarterOrderStatus orderStatus =
      StarterOrderStatus::cancelledNoFutureMarketData;
  std::optional<BacktestFill> fill;
  std::vector<BacktestFill> fills;
  std::int64_t initialCapitalMicrodollars = 0;
  std::int64_t cashMicrodollars = 0;
  std::int64_t marketValueMicrodollars = 0;
  std::int64_t equityMicrodollars = 0;
  std::int64_t pnlMicrodollars = 0;
  std::int64_t finalPriceNanodollars = 0;
  std::int64_t positionShares = 0;
  std::size_t barsProcessed = 0;
  std::vector<results::CanonicalRecord> canonicalRecords;
  results::RunStatus status = results::RunStatus::running;
  bool diagnosticsComplete = true;
  std::optional<core::Error> terminalError;
};

struct RecordedBacktestOutcome {
  std::optional<BacktestResult> backtest;
  results::FinalizedResult persisted;
  results::RunStatus status = results::RunStatus::incomplete;
  std::optional<core::Error> terminalError;
};

/// Owns one validated engine run. Batch execution calls runToCompletion;
/// Paced execution calls advance once for each user-authorized slice. Both
/// paths use the same state transition and canonical-record implementation.
class BacktestExecution final {
private:
  struct ConstructionKey final {};
  struct Impl;

public:
  using RecordedResultObserver =
      std::function<core::Result<void>(const std::string &)>;
  explicit BacktestExecution(ConstructionKey, std::unique_ptr<Impl> impl);
  ~BacktestExecution();
  BacktestExecution(const BacktestExecution &) = delete;
  BacktestExecution &operator=(const BacktestExecution &) = delete;
  BacktestExecution(BacktestExecution &&) = delete;
  BacktestExecution &operator=(BacktestExecution &&) = delete;

  [[nodiscard]] static core::Result<std::unique_ptr<BacktestExecution>>
  start(BacktestRequest request);
  /// Allows cancellation while actual and warm-up bars are validated.
  [[nodiscard]] static core::Result<std::unique_ptr<BacktestExecution>>
  start(BacktestRequest request, const core::CancellationToken &cancellation);
  /// Starts the same Engine lifecycle with a caller-owned typed Strategy.
  /// The request must not also contain a Selectable Conditions plan.
  [[nodiscard]] static core::Result<std::unique_ptr<BacktestExecution>>
  start(BacktestRequest request, std::unique_ptr<strategy::Strategy> strategy);
  /// Preserves the startup validation cancellation path for typed Strategies.
  [[nodiscard]] static core::Result<std::unique_ptr<BacktestExecution>>
  start(BacktestRequest request, std::unique_ptr<strategy::Strategy> strategy,
        const core::CancellationToken &cancellation);
  /// Owns a durable writer; advance commits each complete bar before progress.
  [[nodiscard]] static core::Result<std::unique_ptr<BacktestExecution>>
  startRecorded(BacktestRequest request, const results::ResultStore &store,
                const results::RunDescriptor &descriptor,
                const core::CancellationToken &cancellation = {},
                const RecordedResultObserver &onResultCreated = {});
  [[nodiscard]] static core::Result<std::unique_ptr<BacktestExecution>>
  startRecorded(BacktestRequest request,
                std::unique_ptr<strategy::Strategy> strategy,
                const results::ResultStore &store,
                const results::RunDescriptor &descriptor,
                const core::CancellationToken &cancellation = {},
                const RecordedResultObserver &onResultCreated = {});
  [[nodiscard]] core::Result<void>
  advance(const core::CancellationToken &cancellation = {});
  [[nodiscard]] core::Result<void>
  runToCompletion(const core::CancellationToken &cancellation = {});
  [[nodiscard]] results::RunStatus status() const noexcept;
  [[nodiscard]] const BacktestResult &result() const noexcept;
  [[nodiscard]] const std::optional<core::Error> &
  terminalError() const noexcept;
  [[nodiscard]] core::Result<RecordedBacktestOutcome>
  finalizeAndRecord(results::ResultWriter &writer);
  [[nodiscard]] core::Result<RecordedBacktestOutcome> finalizeRecorded();

private:
  [[nodiscard]] static core::Result<std::unique_ptr<BacktestExecution>>
  startWithStrategy(BacktestRequest request,
                    std::unique_ptr<strategy::Strategy> strategy,
                    bool useLegacySelection,
                    const core::CancellationToken &cancellation);
  [[nodiscard]] static core::Result<std::unique_ptr<BacktestExecution>>
  startRecordedWithStrategy(BacktestRequest request,
                            std::unique_ptr<strategy::Strategy> strategy,
                            const results::ResultStore &store,
                            const results::RunDescriptor &descriptor,
                            const core::CancellationToken &cancellation,
                            const RecordedResultObserver &onResultCreated,
                            bool useLegacySelection);
  // The borrowed writer is attached only inside this synchronous entry point.
  friend core::Result<RecordedBacktestOutcome>
  runBacktestAndRecord(const BacktestRequest &request,
                       results::ResultWriter &writer,
                       const core::CancellationToken &cancellation);
  std::unique_ptr<Impl> impl_;
};

struct TradingAccountState final {
  std::int64_t initialCapitalMicrodollars = 0;
  std::int64_t cashMicrodollars = 0;
  std::int64_t marketValueMicrodollars = 0;
  std::int64_t equityMicrodollars = 0;
  std::int64_t pnlMicrodollars = 0;
  std::int64_t finalPriceNanodollars = 0;
  std::int64_t positionShares = 0;
  std::size_t barsProcessed = 0;
  results::RunStatus status = results::RunStatus::running;
};

struct TradingSnapshot final {
  TradingAccountState account;
  std::vector<BacktestFill> newFills;
  std::size_t currentBarIndex = 0;
  std::int64_t realizedPnlMicrodollars = 0;
  std::int64_t unrealizedPnlMicrodollars = 0;
  std::optional<std::int64_t> activeStopLossNanodollars;
  std::optional<std::int64_t> activeTakeProfitNanodollars;
  std::optional<results::TradingFillReason> protectiveFillReason = std::nullopt;
  bool protectionAmbiguityWarning = false;
  std::int64_t queuedQuantityShares = 0;
  std::int64_t reservedCashMicrodollars = 0;
  bool hasWorkingOrder = false;
  bool lastOrderRejectedInsufficientCash = false;
  bool hasNextBar = false;
  std::string terminalReason;
};

/// Advances a whole-share long or short practice account through actual bars.
/// Orders accepted at a reached bar close are eligible at the next open.
class TradingExecution final {
private:
  struct Impl;

public:
  explicit TradingExecution(std::unique_ptr<Impl> impl);
  ~TradingExecution();
  TradingExecution(const TradingExecution &) = delete;
  TradingExecution &operator=(const TradingExecution &) = delete;
  TradingExecution(TradingExecution &&) = delete;
  TradingExecution &operator=(TradingExecution &&) = delete;

  [[nodiscard]] static core::Result<std::unique_ptr<TradingExecution>>
  start(std::vector<core::Bar> bars, std::size_t startBarIndex,
        std::int64_t initialCapitalMicrodollars);
  [[nodiscard]] core::Result<void> buy(std::int64_t quantityShares);
  [[nodiscard]] core::Result<void> sellShort(std::int64_t quantityShares);
  [[nodiscard]] core::Result<void>
  sellShortByCashPercent(std::int32_t percentBasisPoints);
  [[nodiscard]] core::Result<void>
  buyByCashPercent(std::int32_t percentBasisPoints);
  [[nodiscard]] core::Result<void> cancelWorkingOrder();
  [[nodiscard]] core::Result<void> closePosition();
  [[nodiscard]] core::Result<void>
  setProtection(std::optional<std::int64_t> stopLossNanodollars,
                std::optional<std::int64_t> takeProfitNanodollars);
  [[nodiscard]] core::Result<TradingSnapshot> advance();
  [[nodiscard]] core::Result<TradingSnapshot> end();
  [[nodiscard]] TradingSnapshot snapshot() const;

private:
  std::unique_ptr<Impl> impl_;
};

/// Runs either the compatibility starter order or a typed Selectable Conditions
/// plan. Signals become market orders eligible only at the next actual bar.
[[nodiscard]] core::Result<BacktestResult>
runBacktest(const BacktestRequest &request,
            const core::CancellationToken &cancellation = {});

/// Executes an already-described run and finalizes its authoritative timeline
/// as a durable completed or diagnostic draft for explicit publication.
[[nodiscard]] core::Result<RecordedBacktestOutcome>
runBacktestAndRecord(const BacktestRequest &request,
                     results::ResultWriter &writer,
                     const core::CancellationToken &cancellation = {});

/// Preferred complete recording seam. Validation and Strategy construction
/// finish before the writer is created, so rejected configurations leave no
/// staged, draft, or published Result artifact.
[[nodiscard]] core::Result<RecordedBacktestOutcome>
runBacktestAndRecord(const BacktestRequest &request,
                     const results::ResultStore &store,
                     const results::RunDescriptor &descriptor,
                     const core::CancellationToken &cancellation = {});

/// Executes and records a caller-supplied typed Strategy using the same
/// validation-before-writer and per-slice durability rules.
[[nodiscard]] core::Result<RecordedBacktestOutcome> runBacktestAndRecord(
    const BacktestRequest &request,
    std::unique_ptr<strategy::Strategy> strategy,
    const results::ResultStore &store, const results::RunDescriptor &descriptor,
    const core::CancellationToken &cancellation = {},
    const BacktestExecution::RecordedResultObserver &onResultCreated = {});

} // namespace bte::engine

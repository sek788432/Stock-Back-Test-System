#pragma once

#include "Bte/Core/Bar.h"
#include "Bte/Core/Result.h"
#include "Bte/Data/ReleaseSnapshot.h" // IWYU pragma: export
#include "Bte/Results/ResultStore.h"  // IWYU pragma: export

#include "Bte/Core/Cancellation.h"
#include <chrono> // IWYU pragma: keep
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace bte::bindings {

struct TradingData final {
  std::vector<core::Bar> bars;
  data::DataSelectionIdentity identity;
  std::string researchWarning;
};

struct TradingStart final {
  std::size_t barIndex = 0;
  std::int64_t utcDayOffset = 0;
  bool operator==(const TradingStart &) const = default;
};

struct TradingFill final {
  core::Timestamp timestamp;
  bool isBuy = false;
  std::int64_t quantityShares = 0;
  std::int64_t priceNanodollars = 0;
  std::int64_t amountMicrodollars = 0;
};

struct TradingAccount final {
  std::int64_t cashMicrodollars = 0;
  std::int64_t equityMicrodollars = 0;
  std::int64_t positionShares = 0;
  std::int64_t queuedQuantityShares = 0;
  std::int64_t reservedCashMicrodollars = 0;
  bool hasWorkingOrder = false;
  std::int64_t realizedPnlMicrodollars = 0;
  std::int64_t unrealizedPnlMicrodollars = 0;
  std::int64_t marketValueMicrodollars = 0;
  std::int64_t openBasisMicrodollars = 0;
  std::int64_t markPriceNanodollars = 0;
  std::int64_t totalPnlMicrodollars = 0;
  std::int64_t returnPartsPerBillion = 0;
  std::optional<std::int64_t> stopLossNanodollars;
  std::optional<std::int64_t> takeProfitNanodollars;
  bool protectionFilled = false;
  bool protectionAmbiguityWarning = false;
  bool isEnded = false;
  std::string terminalReason;
  std::size_t currentBarIndex = 0;
  bool lastOrderRejectedInsufficientCash = false;
  bool hasNextBar = false;
  std::vector<TradingFill> fills;
};

struct TradingSavedSession final {
  results::ResultSummary summary;
  bool isDraft = false;
};

struct TradingSessionReview final {
  results::OpenedResultWithData opened;
  bool isDraft = false;
};

class TradingSession final {
private:
  struct Impl;

public:
  explicit TradingSession(std::unique_ptr<Impl> impl);
  ~TradingSession();
  TradingSession(const TradingSession &) = delete;
  TradingSession &operator=(const TradingSession &) = delete;
  TradingSession(TradingSession &&) = delete;
  TradingSession &operator=(TradingSession &&) = delete;

  [[nodiscard]] static core::Result<std::unique_ptr<TradingSession>>
  start(std::vector<core::Bar> bars, std::size_t startBarIndex,
        std::int64_t initialCapitalMicrodollars);
  [[nodiscard]] static core::Result<std::unique_ptr<TradingSession>>
  startRecorded(std::vector<core::Bar> bars, std::size_t startBarIndex,
                std::int64_t initialCapitalMicrodollars,
                const std::filesystem::path &resultStore,
                const std::filesystem::path &dataStore,
                const data::DataSelectionIdentity &identity, std::string symbol,
                results::TradingStartMode startMode);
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
  [[nodiscard]] core::Result<TradingAccount> advance();
  [[nodiscard]] core::Result<TradingAccount> end();
  [[nodiscard]] core::Result<results::FinalizedResult> save();
  [[nodiscard]] core::Result<void> discard();
  [[nodiscard]] const std::string &resultId() const noexcept;
  [[nodiscard]] TradingAccount snapshot() const;
  [[nodiscard]] bool persistenceFailed() const noexcept;

private:
  [[nodiscard]] core::Result<void>
  recordShortOrder(std::optional<std::int32_t> percentBasisPoints);
  std::unique_ptr<Impl> impl_;
};

struct TradingDataRequest final {
  std::filesystem::path dataStore;
  std::string snapshotId;
  std::string symbol;
};

[[nodiscard]] core::Result<TradingData>
loadTradingData(const TradingDataRequest &request,
                const core::CancellationToken &cancellation = {});

[[nodiscard]] core::Result<std::vector<TradingSavedSession>>
listTradingSessions(const std::filesystem::path &resultStore,
                    const std::filesystem::path &dataStore,
                    const core::CancellationToken &cancellation = {});

[[nodiscard]] core::Result<TradingSessionReview>
openTradingSession(const std::filesystem::path &resultStore,
                   const std::filesystem::path &dataStore,
                   const std::string &resultId,
                   const core::CancellationToken &cancellation = {});

[[nodiscard]] core::Result<results::FinalizedResult>
publishTradingDraft(const std::filesystem::path &resultStore,
                    const std::filesystem::path &dataStore,
                    const std::string &resultId);

[[nodiscard]] core::Result<void>
discardTradingDraft(const std::filesystem::path &resultStore,
                    const std::filesystem::path &dataStore,
                    const std::string &resultId);

[[nodiscard]] core::Result<TradingStart>
resolveTradingDate(std::span<const core::Bar> bars,
                   core::Timestamp requestedUtcDate);

[[nodiscard]] core::Result<TradingStart>
chooseRandomTradingDay(std::span<const core::Bar> bars, std::uint64_t seed);

} // namespace bte::bindings

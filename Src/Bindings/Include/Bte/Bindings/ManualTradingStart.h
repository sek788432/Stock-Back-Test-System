#pragma once

#include "Bte/Core/Bar.h"
#include "Bte/Core/Result.h"
#include "Bte/Data/ReleaseSnapshot.h" // IWYU pragma: export
#include "Bte/Results/ResultStore.h"  // IWYU pragma: export

#include "Bte/Core/Cancellation.h"
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace bte::bindings {

struct ManualTradingData final {
  std::vector<core::Bar> bars;
  data::DataSelectionIdentity identity;
};

struct ManualTradingStart final {
  std::size_t barIndex = 0;
  std::int64_t utcDayOffset = 0;
  bool operator==(const ManualTradingStart &) const = default;
};

struct ManualTradingFill final {
  core::Timestamp timestamp;
  bool isBuy = false;
  std::int64_t quantityShares = 0;
  std::int64_t priceNanodollars = 0;
  std::int64_t amountMicrodollars = 0;
};

struct ManualTradingAccount final {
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
  std::vector<ManualTradingFill> fills;
};

struct ManualTradingSavedSession final {
  results::ResultSummary summary;
  bool isDraft = false;
};

struct ManualTradingSessionReview final {
  results::OpenedResultWithData opened;
  bool isDraft = false;
};

class ManualTradingSession final {
private:
  struct Impl;

public:
  explicit ManualTradingSession(std::unique_ptr<Impl> impl);
  ~ManualTradingSession();
  ManualTradingSession(const ManualTradingSession &) = delete;
  ManualTradingSession &operator=(const ManualTradingSession &) = delete;
  ManualTradingSession(ManualTradingSession &&) = delete;
  ManualTradingSession &operator=(ManualTradingSession &&) = delete;

  [[nodiscard]] static core::Result<std::unique_ptr<ManualTradingSession>>
  start(std::vector<core::Bar> bars, std::size_t startBarIndex,
        std::int64_t initialCapitalMicrodollars);
  [[nodiscard]] static core::Result<std::unique_ptr<ManualTradingSession>>
  startRecorded(std::vector<core::Bar> bars, std::size_t startBarIndex,
                std::int64_t initialCapitalMicrodollars,
                const std::filesystem::path &resultStore,
                const std::filesystem::path &dataStore,
                const data::DataSelectionIdentity &identity, std::string symbol,
                results::ManualTradingStartMode startMode);
  [[nodiscard]] core::Result<void> buy(std::int64_t quantityShares);
  [[nodiscard]] core::Result<void>
  buyByCashPercent(std::int32_t percentBasisPoints);
  [[nodiscard]] core::Result<void> cancelWorkingOrder();
  [[nodiscard]] core::Result<void> closePosition();
  [[nodiscard]] core::Result<void>
  setProtection(std::optional<std::int64_t> stopLossNanodollars,
                std::optional<std::int64_t> takeProfitNanodollars);
  [[nodiscard]] core::Result<ManualTradingAccount> advance();
  [[nodiscard]] core::Result<ManualTradingAccount> end();
  [[nodiscard]] core::Result<results::FinalizedResult> save();
  [[nodiscard]] core::Result<void> discard();
  [[nodiscard]] const std::string &resultId() const noexcept;
  [[nodiscard]] ManualTradingAccount snapshot() const;
  [[nodiscard]] bool persistenceFailed() const noexcept;

private:
  std::unique_ptr<Impl> impl_;
};

struct ManualTradingDataRequest final {
  std::filesystem::path dataStore;
  std::string snapshotId;
  std::string symbol;
};

[[nodiscard]] core::Result<ManualTradingData>
loadManualTradingData(const ManualTradingDataRequest &request,
                      const core::CancellationToken &cancellation = {});

[[nodiscard]] core::Result<std::vector<ManualTradingSavedSession>>
listManualTradingSessions(const std::filesystem::path &resultStore,
                          const std::filesystem::path &dataStore,
                          const core::CancellationToken &cancellation = {});

[[nodiscard]] core::Result<ManualTradingSessionReview>
openManualTradingSession(const std::filesystem::path &resultStore,
                         const std::filesystem::path &dataStore,
                         const std::string &resultId,
                         const core::CancellationToken &cancellation = {});

[[nodiscard]] core::Result<results::FinalizedResult>
publishManualTradingDraft(const std::filesystem::path &resultStore,
                          const std::filesystem::path &dataStore,
                          const std::string &resultId);

[[nodiscard]] core::Result<void>
discardManualTradingDraft(const std::filesystem::path &resultStore,
                          const std::filesystem::path &dataStore,
                          const std::string &resultId);

[[nodiscard]] core::Result<ManualTradingStart>
resolveManualTradingDate(std::span<const core::Bar> bars,
                         core::Timestamp requestedUtcDate);

[[nodiscard]] core::Result<ManualTradingStart>
chooseRandomManualTradingDay(std::span<const core::Bar> bars,
                             std::uint64_t seed);

} // namespace bte::bindings

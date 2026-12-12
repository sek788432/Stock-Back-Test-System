#pragma once

#include "Bte/Core/Bar.h"
#include "Bte/Core/Result.h"
#include "Bte/Data/ReleaseSnapshot.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>
#include <optional>
#include <span>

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
  std::optional<std::int64_t> stopLossNanodollars;
  std::optional<std::int64_t> takeProfitNanodollars;
  bool protectionAmbiguityWarning = false;
  bool isEnded = false;
  std::string terminalReason;
  std::size_t currentBarIndex = 0;
  bool lastOrderRejectedInsufficientCash = false;
  bool hasNextBar = false;
  std::vector<ManualTradingFill> fills;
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
  [[nodiscard]] core::Result<void> buy(std::int64_t quantityShares);
  [[nodiscard]] core::Result<void> buyByCashPercent(std::int32_t percentBasisPoints);
  [[nodiscard]] core::Result<void> cancelWorkingOrder();
  [[nodiscard]] core::Result<void> closePosition();
  [[nodiscard]] core::Result<void>
  setProtection(std::optional<std::int64_t> stopLossNanodollars,
                std::optional<std::int64_t> takeProfitNanodollars);
  [[nodiscard]] core::Result<ManualTradingAccount> advance();
  [[nodiscard]] core::Result<ManualTradingAccount> end();
  [[nodiscard]] ManualTradingAccount snapshot() const;

private:
  std::unique_ptr<Impl> impl_;
};

[[nodiscard]] core::Result<ManualTradingData>
loadManualTradingData(const std::filesystem::path &dataStore,
                      const std::string &snapshotId, const std::string &symbol,
                      const core::CancellationToken &cancellation = {});

[[nodiscard]] core::Result<ManualTradingStart>
resolveManualTradingDate(std::span<const core::Bar> bars,
                         core::Timestamp requestedUtcDate);

[[nodiscard]] core::Result<ManualTradingStart>
chooseRandomManualTradingDay(std::span<const core::Bar> bars,
                             std::uint64_t seed);

} // namespace bte::bindings

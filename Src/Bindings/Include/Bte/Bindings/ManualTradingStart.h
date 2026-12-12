#pragma once

#include "Bte/Core/Bar.h"
#include "Bte/Core/Result.h"
#include "Bte/Data/ReleaseSnapshot.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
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

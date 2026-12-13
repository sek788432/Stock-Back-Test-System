#pragma once

#include "Bte/Results/ResultStore.h"

#include "Bte/Core/Bar.h"
#include "Bte/Core/Result.h"
#include <cstdint>
#include <string>
#include <string_view>

namespace bte::results::detail {

[[nodiscard]] core::Result<std::string>
serializeManualTradingDescriptor(const ManualTradingDescriptor &descriptor);
[[nodiscard]] core::Result<ManualTradingDescriptor>
parseManualTradingDescriptor(std::string_view canonicalJson);
[[nodiscard]] core::Result<std::string>
serializeManualTradingRecord(const ManualTradingRecord &record);
[[nodiscard]] core::Result<ManualTradingRecord>
parseManualTradingRecord(std::uint64_t sequence, core::Timestamp timestamp,
                         std::string_view canonicalJson);

} // namespace bte::results::detail

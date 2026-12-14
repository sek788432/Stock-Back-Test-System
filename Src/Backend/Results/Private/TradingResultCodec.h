#pragma once

#include "Bte/Results/ResultStore.h"

#include "Bte/Core/Bar.h"
#include "Bte/Core/Result.h"
#include <cstdint>
#include <string>
#include <string_view>

namespace bte::results::detail {

[[nodiscard]] core::Result<std::string>
serializeTradingDescriptor(const TradingDescriptor &descriptor);
[[nodiscard]] core::Result<TradingDescriptor>
parseTradingDescriptor(std::string_view canonicalJson);
[[nodiscard]] core::Result<std::string>
serializeTradingRecord(const TradingRecord &record);
[[nodiscard]] core::Result<TradingRecord>
parseTradingRecord(std::uint64_t sequence, core::Timestamp timestamp,
                   std::string_view canonicalJson);

} // namespace bte::results::detail

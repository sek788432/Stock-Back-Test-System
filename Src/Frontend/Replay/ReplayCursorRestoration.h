#pragma once

#include "Bte/Bindings/ResultReplay.h"

#include <cstddef>
#include <optional>
#include <span>

namespace bte::frontend::detail {

[[nodiscard]] std::optional<std::size_t>
replayCursorPosition(std::span<const bindings::ResultReplayFrame> timeline,
                     core::Timestamp anchor);

} // namespace bte::frontend::detail

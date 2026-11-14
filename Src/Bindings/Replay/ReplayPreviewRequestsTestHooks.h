#pragma once

#include <cstdint>

namespace bte::bindings::testing {

void blockNextReplayPreviewUntilCancelled() noexcept;
[[nodiscard]] bool replayPreviewWorkerStarted() noexcept;
[[nodiscard]] std::uint64_t replayPreviewRequestCount() noexcept;
void clearReplayPreviewRequestHooks() noexcept;

} // namespace bte::bindings::testing

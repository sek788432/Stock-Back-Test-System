#pragma once

#include "Bte/Bindings/BacktestSessionVm.h"
#include "Bte/Core/Result.h"

#include <exception>
#include <string>
#include <utility>

namespace bte::frontend::detail {

using SnapshotSummaryResult =
    core::Result<bindings::BacktestDataSnapshotSummary>;

inline SnapshotSummaryResult snapshotSummaryFailureResult() noexcept {
  auto error = core::Error{};
  error.code = core::ErrorCode::internal;
  return error;
}

template <typename Loader, typename ErrorFactory>
SnapshotSummaryResult loadSnapshotSummaryWithoutExceptions(
    const bindings::PersistedBacktestStorage &storage, Loader &&load,
    ErrorFactory &&makeError) noexcept {
  try {
    return std::forward<Loader>(load)(storage);
  } catch (const std::exception &error) {
    try {
      return SnapshotSummaryResult{
          makeError(core::ErrorCode::internal,
                    "Unable to load Backtest snapshot summary: " +
                        std::string{error.what()})};
    } catch (...) {
      return snapshotSummaryFailureResult();
    }
  } catch (...) {
    try {
      return SnapshotSummaryResult{
          makeError(core::ErrorCode::internal,
                    "Unable to load Backtest snapshot summary")};
    } catch (...) {
      return snapshotSummaryFailureResult();
    }
  }
}

inline SnapshotSummaryResult loadSnapshotSummaryWithoutExceptions(
    const bindings::PersistedBacktestStorage &storage) noexcept {
  return loadSnapshotSummaryWithoutExceptions(
      storage,
      [](const bindings::PersistedBacktestStorage &persistedStorage) {
        return bindings::loadBacktestDataSnapshotSummary(
            persistedStorage.dataStore, persistedStorage.snapshotId);
      },
      [](const core::ErrorCode code, std::string message) {
        return core::makeError(code, std::move(message));
      });
}

} // namespace bte::frontend::detail

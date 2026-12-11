#pragma once

#include "Bte/Core/Cancellation.h"

#include <cstdint>
#include <functional>
#include <string>

namespace bte::results::testing {

enum class FailurePoint : std::uint8_t {
  none,
  schemaCreation,
  recordTransaction,
  hashFinalization,
  close,
  promotion,
  draftPromotionMove,
  draftDiscardRemoval,
  catalogVisibility,
  databaseOpen,
  sqlExecution,
  statementPreparation,
  textBinding,
  integerBinding,
  optionalIntegerBinding,
  statementExecution,
  migrationCopy,
  migrationWrite,
  migrationValidation,
};

void failNext(FailurePoint point) noexcept;
void failAfter(FailurePoint point, std::uint32_t occurrencesToSkip) noexcept;
void clearFailure();
[[nodiscard]] bool failurePending() noexcept;
[[nodiscard]] bool consumeCatalogIndexFailure(FailurePoint point) noexcept;
void forceNextResultId(std::string resultId);
void cancelNextOpenResultWithDataAfterReaderOpen(
    core::CancellationSource *source) noexcept;
void setCatalogInitializationLockAttemptHook(std::function<void()> hook);
void setCatalogInitializationHook(std::function<void()> hook);
void setCatalogInitializationFinishedHook(std::function<void()> hook);
void setCatalogMigrationBeforeBeginHook(std::function<void()> hook);
void setCatalogMigrationCheckHook(std::function<void()> hook);
void resetCatalogSummaryIndexCounts() noexcept;
void resetCatalogSummaryIndexTimings() noexcept;
void resetRecordAppendTimings() noexcept;
[[nodiscard]] std::uint64_t catalogFullValidationCountForTesting() noexcept;
[[nodiscard]] std::uint64_t catalogSummaryIndexHitCountForTesting() noexcept;
[[nodiscard]] std::uint64_t
catalogArtifactHashMicrosecondsForTesting() noexcept;
[[nodiscard]] std::uint64_t
catalogSelectionCheckMicrosecondsForTesting() noexcept;
[[nodiscard]] std::uint64_t
recordStatementPrepareNanosecondsForTesting() noexcept;
[[nodiscard]] std::uint64_t recordBatchWriteNanosecondsForTesting() noexcept;
[[nodiscard]] std::uint64_t recordDurableCommitNanosecondsForTesting() noexcept;

} // namespace bte::results::testing

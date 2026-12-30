#pragma once

#include "Bte/Core/Bar.h"
#include "Bte/Core/Cancellation.h"
#include "Bte/Core/Result.h"
#include "Bte/Core/Time.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace bte::data {

inline constexpr std::string_view yahooResearchWarning =
    "Yahoo research only; provider=yahoo; session=regular; "
    "adjustmentBasis=unknown; "
    "historical Yahoo prices are generally already split-adjusted, but "
    "exceptions are possible and individual series are not verified; volume "
    "basis unverified; "
    "split events best-effort or unavailable; split-event coverage "
    "unknown/unverified; "
    "no automatic split adjustment; later splits may alter historical prices "
    "even outside the selected range; calendar completeness unverified";

enum class SnapshotProfile : std::uint8_t {
  vendorExtendedHours,
  yahooRegularSession,
  mixedAlignedHourly,
};

[[nodiscard]] std::string_view
snapshotProfileName(SnapshotProfile profile) noexcept;
[[nodiscard]] std::optional<SnapshotProfile>
parseSnapshotProfile(std::string_view name) noexcept;

enum class SnapshotBarSource : std::uint8_t {
  unspecified = 0,
  databento = 1,
  yahoo = 2
};

inline constexpr std::string_view mixedResearchWarning =
    "Mixed Databento and Yahoo research data; Yahoo adjustment and volume "
    "basis "
    "are unverified; missing intervals may remain; no automatic split "
    "adjustment";

struct SnapshotBar {
  core::Timestamp timestamp;
  std::int64_t openNanodollars = 0;
  std::int64_t highNanodollars = 0;
  std::int64_t lowNanodollars = 0;
  std::int64_t closeNanodollars = 0;
  std::int64_t volumeMicroshares = 0;
  SnapshotBarSource source = SnapshotBarSource::unspecified;

  bool operator==(const SnapshotBar &) const = default;
};

struct SnapshotHistoryClose {
  core::Timestamp timestamp;
  std::int64_t closeNanodollars = 0;

  bool operator==(const SnapshotHistoryClose &) const = default;
};

struct SnapshotDataDaySummary {
  core::Timestamp utcDateStart;
  std::int64_t highNanodollars = 0;
  std::int64_t lowNanodollars = 0;
  std::int64_t closeNanodollars = 0;

  bool operator==(const SnapshotDataDaySummary &) const = default;
};

inline constexpr std::size_t maximumSnapshotHistoryDataDays = 10'000;

// Data-only aggregate initializers do not produce reliably attributable gcov
// branches across supported compilers. GCOVR_EXCL_START
struct DataSegmentSpan {
  std::size_t segmentOrdinal = 0;
  std::string symbol;
  std::string segmentId;
  std::string segmentHash;
  std::size_t firstRow = 0;
  std::size_t rowCount = 0;
  core::Timestamp firstTimestamp;
  core::Timestamp lastTimestamp;

  bool operator==(const DataSegmentSpan &) const = default;
};
// GCOVR_EXCL_STOP

struct DataSelectionIdentity {
  std::string snapshotId;
  std::string calendarHash;
  std::string splitManifestHash;
  std::string timeframe;
  std::string profile;
  std::vector<DataSegmentSpan> spans;

  bool operator==(const DataSelectionIdentity &) const = default;
};

struct SnapshotSelection {
  std::vector<SnapshotBar> bars;
  DataSelectionIdentity identity;
  std::optional<SnapshotHistoryClose> preRangeDataDayClose;
  std::vector<SnapshotDataDaySummary> preRangeDataDays;
};

struct SnapshotBuildRequest {
  std::filesystem::path sourceDirectory;
  std::filesystem::path storeDirectory;
  std::vector<std::string> symbols;
  std::size_t rowsPerSegment = 512;
  std::string calendarHash;
  std::string splitManifestHash;
  SnapshotProfile profile = SnapshotProfile::vendorExtendedHours;
};

struct SnapshotBuildResult {
  std::string snapshotId;
  std::vector<std::string> segments;
  std::size_t segmentCount = 0;
  std::size_t barCount = 0;
};

struct ReleaseSnapshotSummary {
  std::string snapshotId;
  std::string profile;
  std::string timeframe;
  std::vector<std::string> symbols;
  std::size_t barCount = 0;
};

struct SnapshotSelectRequest {
  std::vector<std::string> symbols;
  core::DateRange range;
  std::string timeframe;
};

[[nodiscard]] core::Result<SnapshotBuildResult>
buildReleaseSnapshot(const SnapshotBuildRequest &request,
                     const core::CancellationToken &cancellation = {});

/// Removes one published snapshot while preserving segments pinned by Results
/// or other published snapshots.
[[nodiscard]] core::Result<void>
removeReleaseSnapshot(const std::filesystem::path &storeDirectory,
                      const std::string &snapshotId);

class ReleaseSnapshotReader final {
private:
  struct ConstructionKey final {};
  struct Impl;

public:
  explicit ReleaseSnapshotReader(ConstructionKey, std::unique_ptr<Impl> impl);
  ~ReleaseSnapshotReader();
  ReleaseSnapshotReader(const ReleaseSnapshotReader &) = delete;
  ReleaseSnapshotReader &operator=(const ReleaseSnapshotReader &) = delete;
  ReleaseSnapshotReader(ReleaseSnapshotReader &&) = delete;
  ReleaseSnapshotReader &operator=(ReleaseSnapshotReader &&) = delete;

  [[nodiscard]] static core::Result<std::unique_ptr<ReleaseSnapshotReader>>
  open(const std::filesystem::path &storeDirectory,
       const std::string &snapshotId,
       const core::CancellationToken &cancellation = {});

  /// Validates the manifest and only the requested symbols' segments. An empty
  /// symbol list is manifest-only; selection outside the list is rejected.
  [[nodiscard]] static core::Result<std::unique_ptr<ReleaseSnapshotReader>>
  openForSymbols(const std::filesystem::path &storeDirectory,
                 const std::string &snapshotId,
                 const std::vector<std::string> &symbols,
                 const core::CancellationToken &cancellation = {});

  /// Opens only the segments named by a persisted selection. General range and
  /// history queries require a complete snapshot reader.
  [[nodiscard]] static core::Result<std::unique_ptr<ReleaseSnapshotReader>>
  openExact(const std::filesystem::path &storeDirectory,
            const DataSelectionIdentity &identity,
            const core::CancellationToken &cancellation = {});

  [[nodiscard]] core::Result<SnapshotSelection>
  select(const SnapshotSelectRequest &request,
         const core::CancellationToken &cancellation = {}) const;

  [[nodiscard]] const std::string &researchWarning() const noexcept;

  /// Returns the latest source close before a UTC date boundary. The boundary
  /// must be midnight UTC; no earlier row is represented by an empty value.
  [[nodiscard]] core::Result<std::optional<SnapshotHistoryClose>>
  lastCloseBeforeUtcDate(
      std::string_view symbol, core::Timestamp utcDateStart,
      const core::CancellationToken &cancellation = {}) const;

  /// Returns up to the latest `count` UTC dates containing source rows strictly
  /// before the UTC date boundary, in chronological order. High, low, and
  /// close include every stored source row for each date under the profile.
  /// `count` must be between one and maximumSnapshotHistoryDataDays.
  [[nodiscard]] core::Result<std::vector<SnapshotDataDaySummary>>
  lastDataDaysBeforeUtcDate(
      std::string_view symbol, core::Timestamp utcDateStart, std::size_t count,
      const core::CancellationToken &cancellation = {}) const;

  /// Reopens the exact immutable rows previously selected. Every identity and
  /// span field is verified against the loaded snapshot; range reselection is
  /// intentionally not permitted at this seam.
  [[nodiscard]] core::Result<SnapshotSelection>
  readExact(const DataSelectionIdentity &identity,
            const core::CancellationToken &cancellation = {}) const;

  /// Validates the exact immutable rows named by an identity without
  /// materializing a combined SnapshotSelection bar vector.
  [[nodiscard]] core::Result<void>
  validateExact(const DataSelectionIdentity &identity,
                const core::CancellationToken &cancellation = {}) const;

  [[nodiscard]] ReleaseSnapshotSummary summary() const;

private:
  [[nodiscard]] static core::Result<std::unique_ptr<ReleaseSnapshotReader>>
  openImpl(const std::filesystem::path &storeDirectory,
           const std::string &snapshotId, const DataSelectionIdentity *identity,
           const std::vector<std::string> *symbols,
           const core::CancellationToken &cancellation);
  std::unique_ptr<Impl> impl_;
};

} // namespace bte::data

#include "Bte/Results/ResultStore.h"
#include "Bte/Core/Path.h"

#include "Bte/Core/CanonicalJson.h"
#include "Bte/Core/Digest.h"
#include "Bte/Core/Result.h"
#include "Bte/Core/Time.h"
#include "Bte/Data/ReleaseSnapshot.h"
#include "Bte/Data/SegmentRetention.h"

#include "ResultCatalogSummaryIndex.h"
#include "ResultProvenanceCodec.h"
#include "ResultStoreTestHooks.h"
#include "TradingResultCodec.h"

#include <sqlite3.h>

#include <algorithm>
#include <array>
#if defined(BTE_ENABLE_TEST_HOOKS)
#include <atomic>
#endif
#include <charconv>
#include <chrono>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional> // IWYU pragma: keep
#include <initializer_list>
#include <iterator>
#include <memory>
#include <mutex>
#include <nlohmann/detail/input/json_sax.hpp>      // IWYU pragma: keep
#include <nlohmann/detail/iterators/iter_impl.hpp> // IWYU pragma: keep
#include <nlohmann/detail/json_ref.hpp>
#include <nlohmann/json.hpp>
#include <nlohmann/json_fwd.hpp>
#include <optional>
#include <random>
#include <ranges> // IWYU pragma: keep
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace bte::results {
namespace {

using core::parseCanonicalJson;
using core::serializeCanonicalJson;

constexpr std::int64_t schemaTwoVersion = 2;
constexpr std::int64_t schemaThreeVersion = 3;
constexpr std::int64_t schemaFourVersion = 4;
constexpr std::int64_t schemaVersion = schemaTwoVersion;
constexpr std::string_view numericPolicy = "fixed-point-v1";
constexpr std::string_view aggregationPolicy = "utcCalendarDayV1";

enum class DataValidationPolicy : std::uint8_t { deferToCaller, validateExact };
enum class ResultStatusPolicy : std::uint8_t { terminalOnly, allowRunning };

struct DataSelectionIdentityHash final {
  [[nodiscard]] std::size_t
  operator()(const data::DataSelectionIdentity &identity) const noexcept {
    std::size_t seed = 0;
    const auto mix = [&seed]<typename Value>(const Value &value) {
      seed ^=
          std::hash<Value>{}(value) + 0x9e3779b9U + (seed << 6U) + (seed >> 2U);
    };
    mix(identity.snapshotId);
    mix(identity.calendarHash);
    mix(identity.splitManifestHash);
    mix(identity.timeframe);
    mix(identity.profile);
    for (const auto &span : identity.spans) {
      mix(span.segmentOrdinal);
      mix(span.symbol);
      mix(span.segmentId);
      mix(span.segmentHash);
      mix(span.firstRow);
      mix(span.rowCount);
      mix(core::time::toUnixMillis(span.firstTimestamp));
      mix(core::time::toUnixMillis(span.lastTimestamp));
    }
    return seed;
  }
};

struct DataSelectionValidationCache final {
  std::unordered_set<data::DataSelectionIdentity, DataSelectionIdentityHash>
      validatedSelections;
};

[[nodiscard]] ResultCapabilities
capabilitiesFor(const RunDescriptor &descriptor) {
  auto capabilities = ResultCapabilities{};
  if (descriptor.schemaVersion == schemaThreeVersion &&
      descriptor.provenance.strategyMode == StrategyMode::python) {
    capabilities.strategyLogs = true;
  }
  if (descriptor.schemaVersion == schemaFourVersion) {
    capabilities.trades = true;
  }
  return capabilities;
}

#if defined(BTE_ENABLE_TEST_HOOKS)
std::atomic<testing::FailurePoint> &configuredFailurePoint() {
  static std::atomic<testing::FailurePoint> value{testing::FailurePoint::none};
  return value;
}

std::atomic<std::uint32_t> &configuredFailureSkips() {
  static std::atomic<std::uint32_t> value{0};
  return value;
}

std::atomic<core::CancellationSource *> &
openResultWithDataCancellationSource() {
  static std::atomic<core::CancellationSource *> value{nullptr};
  return value;
}

std::atomic<std::uint64_t> &catalogFullValidationCount() {
  static std::atomic<std::uint64_t> value{0};
  return value;
}

std::mutex &catalogMigrationBeforeBeginHookMutex() {
  static std::mutex value;
  return value;
}

std::function<void()> &catalogMigrationBeforeBeginHook() {
  static std::function<void()> value;
  return value;
}

void observeCatalogMigrationBeforeBegin() {
  auto hook = std::function<void()>{};
  {
    const std::scoped_lock lock{catalogMigrationBeforeBeginHookMutex()};
    hook = catalogMigrationBeforeBeginHook();
  }
  if (hook) {
    hook();
  }
}

std::mutex &catalogInitializationLockAttemptHookMutex() {
  static std::mutex value;
  return value;
}

std::function<void()> &catalogInitializationLockAttemptHook() {
  static std::function<void()> value;
  return value;
}

void observeCatalogInitializationLockAttempt() {
  auto hook = std::function<void()>{};
  {
    const std::scoped_lock lock{catalogInitializationLockAttemptHookMutex()};
    hook = catalogInitializationLockAttemptHook();
  }
  if (hook) {
    hook();
  }
}

std::mutex &catalogInitializationHookMutex() {
  static std::mutex value;
  return value;
}

std::function<void()> &catalogInitializationHook() {
  static std::function<void()> value;
  return value;
}

void observeCatalogInitialization() {
  auto hook = std::function<void()>{};
  {
    const std::scoped_lock lock{catalogInitializationHookMutex()};
    hook = catalogInitializationHook();
  }
  if (hook) {
    hook();
  }
}

std::mutex &catalogInitializationFinishedHookMutex() {
  static std::mutex value;
  return value;
}

std::function<void()> &catalogInitializationFinishedHook() {
  static std::function<void()> value;
  return value;
}

void observeCatalogInitializationFinished() {
  auto hook = std::function<void()>{};
  {
    const std::scoped_lock lock{catalogInitializationFinishedHookMutex()};
    hook = catalogInitializationFinishedHook();
  }
  if (hook) {
    hook();
  }
}

std::mutex &catalogMigrationCheckHookMutex() {
  static std::mutex value;
  return value;
}

std::function<void()> &catalogMigrationCheckHook() {
  static std::function<void()> value;
  return value;
}

void observeCatalogMigrationCheck() {
  auto hook = std::function<void()>{};
  {
    const std::scoped_lock lock{catalogMigrationCheckHookMutex()};
    hook = catalogMigrationCheckHook();
  }
  if (hook) {
    hook();
  }
}

std::atomic<std::uint64_t> &catalogSummaryIndexHitCount() {
  static std::atomic<std::uint64_t> value{0};
  return value;
}

std::atomic<std::uint64_t> &catalogArtifactHashMicroseconds() {
  static std::atomic<std::uint64_t> value{0};
  return value;
}

std::atomic<std::uint64_t> &catalogSelectionCheckMicroseconds() {
  static std::atomic<std::uint64_t> value{0};
  return value;
}

std::atomic<std::uint64_t> &recordStatementPrepareNanoseconds() {
  static std::atomic<std::uint64_t> value{0};
  return value;
}

std::atomic<std::uint64_t> &recordBatchWriteNanoseconds() {
  static std::atomic<std::uint64_t> value{0};
  return value;
}

std::atomic<std::uint64_t> &recordDurableCommitNanoseconds() {
  static std::atomic<std::uint64_t> value{0};
  return value;
}

std::mutex &forcedResultIdMutex() {
  static std::mutex value;
  return value;
}

std::optional<std::string> &forcedResultId() {
  static std::optional<std::string> value;
  return value;
}

std::optional<std::string> consumeForcedResultId() {
  std::scoped_lock lock{forcedResultIdMutex()};
  return std::exchange(forcedResultId(), std::nullopt);
}

bool consumeFailure(const testing::FailurePoint point) noexcept {
  if (configuredFailurePoint().load() != point) {
    return false;
  }
  auto skips = configuredFailureSkips().load();
  while (skips > 0) {
    if (configuredFailureSkips().compare_exchange_weak(skips, skips - 1)) {
      return false;
    }
  }
  auto expected = point;
  return configuredFailurePoint().compare_exchange_strong(
      expected, testing::FailurePoint::none);
}
#else
constexpr bool consumeFailure(testing::FailurePoint) noexcept { return false; }
#endif

core::Error storageError(std::string message) {
  return core::makeError(core::ErrorCode::internal, std::move(message));
}

core::Error injectedFailure(const std::string_view operation) {
  return storageError("Injected Result store failure at " +
                      std::string{operation});
}

core::Result<void> moveNoClobber(const std::filesystem::path &source,
                                 const std::filesystem::path &destination,
                                 const std::string_view operation) {
  std::error_code errorCode;
  std::filesystem::create_hard_link(source, destination, errorCode);
  if (errorCode) {
    return storageError(std::string{operation} +
                        " without clobbering: " + errorCode.message());
  }
  std::filesystem::remove(source, errorCode);
  if (errorCode) {
    std::error_code rollbackError;
    std::filesystem::remove(destination, rollbackError);
    return storageError(std::string{operation} + ": " + errorCode.message());
  }
  return {};
}

bool hasResultArtifact(const std::filesystem::path &root,
                       const std::string_view resultId) {
  for (const auto *directory :
       {"Staging", "Drafts", "Results", "Trash", "Quarantine"}) {
    for (const auto *suffix :
         {".bteresult", ".purging.bteresult", ".discarding.bteresult"}) {
      if (std::filesystem::exists(root / directory /
                                  (std::string{resultId} + suffix))) {
        return true;
      }
    }
  }
  return false;
}

bool hasSiblingResultArtifact(const std::filesystem::path &root,
                              const std::string_view resultId,
                              const std::filesystem::path &currentPath) {
  const auto current = currentPath.lexically_normal();
  for (const auto *directory : {"Staging", "Drafts", "Results", "Trash"}) {
    for (const auto *suffix :
         {".bteresult", ".purging.bteresult", ".discarding.bteresult"}) {
      const auto candidate =
          (root / directory / (std::string{resultId} + suffix))
              .lexically_normal();
      if (candidate != current && std::filesystem::exists(candidate)) {
        return true;
      }
    }
  }
  return false;
}

class Database final {
public:
  Database() = default;
  ~Database() {
    if (handle_ != nullptr) {
      sqlite3_close_v2(handle_);
    }
  }
  Database(const Database &) = delete;
  Database &operator=(const Database &) = delete;
  Database(Database &&) = delete;
  Database &operator=(Database &&) = delete;

  [[nodiscard]] core::Result<void> open(const std::filesystem::path &path,
                                        const int flags) {
    if (consumeFailure(testing::FailurePoint::databaseOpen)) {
      return injectedFailure("database open");
    }
    // The manifest pins this exact SQLite ABI; exercising a mismatch would
    // require replacing the process dependency. GCOVR_EXCL_START
    if (sqlite3_libversion_number() != 3'053'004) {
      return core::makeError(core::ErrorCode::schemaMismatch,
                             "SQLite 3.53.4 is required");
    }
    // GCOVR_EXCL_STOP
    if (sqlite3_open_v2(core::pathUtf8(path).c_str(), &handle_, flags,
                        nullptr) != SQLITE_OK) {
      return error("Unable to open Result database");
    }
    sqlite3_busy_timeout(handle_, 5'000);
    return {};
  }

  [[nodiscard]] core::Result<void> execute(const std::string_view sql) {
    if (consumeFailure(testing::FailurePoint::sqlExecution)) {
      return injectedFailure("SQL execution");
    }
    char *message = nullptr;
    const auto status = sqlite3_exec(handle_, std::string{sql}.c_str(), nullptr,
                                     nullptr, &message);
    const auto detail =
        message == nullptr ? std::string{} : std::string{message};
    sqlite3_free(message);
    if (status != SQLITE_OK) {
      return storageError("SQLite operation failed: " + detail);
    }
    return {};
  }

  [[nodiscard]] sqlite3 *handle() const noexcept { return handle_; }

  [[nodiscard]] core::Result<void> close() {
    // This private handle is closed once after all scoped statements have
    // ended; neither defensive branch has an executable test path.
    // GCOVR_EXCL_START
    if (handle_ == nullptr) {
      return {};
    }
    if (sqlite3_close(handle_) != SQLITE_OK) {
      return error("Unable to close Result database");
    }
    // GCOVR_EXCL_STOP
    handle_ = nullptr;
    return {};
  }

  void observeCancellation(const core::CancellationToken &cancellation) {
    cancellation_ = cancellation;
    sqlite3_progress_handler(
        handle_, 1'000,
        [](void *context) {
          const auto *token =
              static_cast<const core::CancellationToken *>(context);
          return token->isCancellationRequested() ? 1 : 0;
        },
        &cancellation_);
  }

  [[nodiscard]] core::Error error(const std::string &message) const {
    const auto detail =
        handle_ == nullptr ? std::string{} : sqlite3_errmsg(handle_);
    return storageError(detail.empty() ? message : message + ": " + detail);
  }

private:
  sqlite3 *handle_ = nullptr;
  core::CancellationToken cancellation_;
};

class Statement final {
public:
  Statement() = default;
  ~Statement() {
    if (handle_ != nullptr) {
      sqlite3_finalize(handle_);
    }
  }
  Statement(const Statement &) = delete;
  Statement &operator=(const Statement &) = delete;
  Statement(Statement &&) = delete;
  Statement &operator=(Statement &&) = delete;

  [[nodiscard]] core::Result<void> prepare(Database &database,
                                           const std::string_view sql) {
    database_ = &database;
    if (consumeFailure(testing::FailurePoint::statementPreparation)) {
      return injectedFailure("statement preparation");
    }
#if defined(BTE_ENABLE_TEST_HOOKS)
    const auto started = std::chrono::steady_clock::now();
#endif
    if (sqlite3_prepare_v2(database.handle(), std::string{sql}.c_str(), -1,
                           &handle_, nullptr) != SQLITE_OK) {
      return database.error("Unable to prepare Result statement");
    }
#if defined(BTE_ENABLE_TEST_HOOKS)
    recordStatementPrepareNanoseconds().fetch_add(static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - started)
            .count()));
#endif
    return {};
  }

  [[nodiscard]] core::Result<void> text(const int index,
                                        const std::string_view value) {
    if (consumeFailure(testing::FailurePoint::textBinding) ||
        sqlite3_bind_text(handle_, index, value.data(),
                          static_cast<int>(value.size()),
                          SQLITE_TRANSIENT) != SQLITE_OK) {
      return database_->error("Unable to bind Result text");
    }
    return {};
  }

  [[nodiscard]] core::Result<void> integer(const int index,
                                           const std::int64_t value) {
    if (consumeFailure(testing::FailurePoint::integerBinding) ||
        sqlite3_bind_int64(handle_, index, value) != SQLITE_OK) {
      return database_->error("Unable to bind Result integer");
    }
    return {};
  }

  [[nodiscard]] core::Result<void>
  optionalInteger(const int index, const std::optional<std::int64_t> value) {
    if (consumeFailure(testing::FailurePoint::optionalIntegerBinding)) {
      return database_->error("Unable to bind optional Result integer");
    }
    const auto status = value.has_value()
                            ? sqlite3_bind_int64(handle_, index, *value)
                            : sqlite3_bind_null(handle_, index);
    if (status != SQLITE_OK) {
      return database_->error("Unable to bind optional Result integer");
    }
    return {};
  }

  [[nodiscard]] core::Result<void> done() {
    if (consumeFailure(testing::FailurePoint::statementExecution) ||
        sqlite3_step(handle_) != SQLITE_DONE) {
      return database_->error("Unable to execute Result statement");
    }
    return {};
  }

  [[nodiscard]] core::Result<void> resetAndClear() {
    if (sqlite3_reset(handle_) != SQLITE_OK ||
        sqlite3_clear_bindings(handle_) != SQLITE_OK) {
      return database_->error("Unable to reset Result statement");
    }
    return {};
  }

  [[nodiscard]] int step() { return sqlite3_step(handle_); }
  [[nodiscard]] sqlite3_stmt *handle() const noexcept { return handle_; }

private:
  Database *database_ = nullptr;
  sqlite3_stmt *handle_ = nullptr;
};

core::Result<std::unique_ptr<Database>>
openDatabase(const std::filesystem::path &path, const bool readOnly = false,
             const bool createIfMissing = true) {
  auto database = std::make_unique<Database>();
  const auto flags = readOnly ? SQLITE_OPEN_READONLY | SQLITE_OPEN_FULLMUTEX
                              : SQLITE_OPEN_READWRITE | SQLITE_OPEN_FULLMUTEX |
                                    (createIfMissing ? SQLITE_OPEN_CREATE : 0);
  auto opened = database->open(path, flags);
  if (!opened.ok()) {
    return opened.error();
  }
  return database;
}

bool validHash(const std::string_view value) {
  return value.size() == 64 &&
         std::ranges::all_of(value, [](const char character) {
           return (character >= '0' && character <= '9') ||
                  (character >= 'a' && character <= 'f');
         });
}

bool validResultId(const std::string_view value) {
  return value.size() == 32 &&
         std::ranges::all_of(value, [](const char character) {
           return (character >= '0' && character <= '9') ||
                  (character >= 'a' && character <= 'f');
         });
}

core::Result<std::filesystem::path>
existingResultPath(const std::filesystem::path &root,
                   const std::string &resultId) {
  if (!validResultId(resultId)) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Result ID is invalid");
  }
  const auto path = root / "Results" / (resultId + ".bteresult");
  if (!std::filesystem::exists(path)) {
    return core::makeError(core::ErrorCode::notFound, "Result is unavailable");
  }
  return path;
}

std::size_t utf8SequenceLength(const unsigned char lead) {
  if (lead < 0x80) {
    return 1;
  }
  if (lead >= 0xC2 && lead <= 0xDF) {
    return 2;
  }
  if (lead >= 0xE0 && lead <= 0xEF) {
    return 3;
  }
  if (lead >= 0xF0 && lead <= 0xF4) {
    return 4;
  }
  return 0;
}

bool validUtf8SecondByte(const unsigned char lead, const unsigned char second) {
  if (second < 0x80 || second > 0xBF) {
    return false;
  }
  if (lead == 0xE0 || lead == 0xF0) {
    return second >= (lead == 0xE0 ? 0xA0 : 0x90);
  }
  if (lead == 0xED || lead == 0xF4) {
    return second <= (lead == 0xED ? 0x9F : 0x8F);
  }
  return true;
}

bool validUtf8(const std::string_view value) {
  for (std::size_t index = 0; index < value.size();) {
    const auto lead = static_cast<unsigned char>(value[index]);
    const auto length = utf8SequenceLength(lead);
    if (length == 0 || index + length > value.size()) {
      return false;
    }
    if (length > 1 && !validUtf8SecondByte(
                          lead, static_cast<unsigned char>(value[index + 1]))) {
      return false;
    }
    for (auto offset = 2U; offset < length; ++offset) {
      const auto continuation =
          static_cast<unsigned char>(value[index + offset]);
      if (continuation < 0x80 || continuation > 0xBF) {
        return false;
      }
    }
    index += length;
  }
  return true;
}

bool validDisplayName(const std::string_view value) {
  if (value.empty() || value.size() > 160 || value.front() == ' ' ||
      value.back() == ' ') {
    return false;
  }
  return validUtf8(value) &&
         std::ranges::none_of(value, [](const unsigned char character) {
           return character < 32 || character == 127;
         });
}

core::Result<void> writeDisplayName(const std::filesystem::path &path,
                                    const std::string_view displayName) {
  auto database = openDatabase(path, false, false);
  if (!database.ok()) {
    return database.error();
  }
  for (const auto *const sql : {"BEGIN IMMEDIATE",
                                "CREATE TABLE IF NOT EXISTS "
                                "result_display_name(name TEXT NOT NULL)",
                                "DELETE FROM result_display_name"}) {
    auto executed = database.value()->execute(sql);
    if (!executed.ok()) {
      return executed.error();
    }
  }
  {
    Statement name;
    auto prepared = name.prepare(*database.value(),
                                 "INSERT INTO result_display_name VALUES(?1)");
    if (!prepared.ok()) {
      return prepared.error();
    }
    auto bound = name.text(1, displayName);
    if (!bound.ok()) {
      return bound.error();
    }
    auto inserted = name.done();
    if (!inserted.ok()) {
      return inserted.error();
    }
  }
  auto committed = database.value()->execute("COMMIT");
  if (!committed.ok()) {
    return committed.error();
  }
  Statement checkpoint;
  auto prepared =
      checkpoint.prepare(*database.value(), "PRAGMA wal_checkpoint(TRUNCATE)");
  if (!prepared.ok() || checkpoint.step() != SQLITE_ROW ||
      sqlite3_column_int(checkpoint.handle(), 0) != 0) {
    return storageError("Result display name checkpoint is blocked");
  }
  return {};
}

bool validRunStatus(const RunStatus status) {
  return status >= RunStatus::running && status <= RunStatus::incomplete;
}

bool validStrategyMode(const StrategyMode mode) {
  return mode == StrategyMode::starter ||
         mode == StrategyMode::selectableConditions ||
         mode == StrategyMode::python || mode == StrategyMode::legacyUnrecorded;
}

bool validProvenanceAvailability(
    const std::map<std::string, ProvenanceAvailabilityState> &availability) {
  static constexpr std::array<std::string_view, 13> requiredKeys{
      "aggregationPolicy", "costs",         "dataSelection",
      "engineBuild",       "numericPolicy", "runtimeProfile",
      "runtimePackages",   "seed",          "strategyApi",
      "strategyArtifact",  "strategyMode",  "strategyTemplate",
      "timeframe",
  };
  if (availability.size() != requiredKeys.size()) {
    return false;
  }
  return std::ranges::all_of(requiredKeys, [&availability](const auto key) {
    const auto entry = availability.find(std::string{key});
    return entry != availability.end() &&
           (entry->second == ProvenanceAvailabilityState::recorded ||
            entry->second == ProvenanceAvailabilityState::legacyUnrecorded);
  });
}

core::Result<void>
validateRuntimeInstalledFiles(const nlohmann::json &installedFiles) {
  static const std::set<std::string> installedFileKeys{"path", "sha256"};
  std::set<std::string> installedFilePaths;
  for (const auto &file : installedFiles) {
    if (!file.is_object() || file.size() != installedFileKeys.size() ||
        !std::ranges::all_of(
            installedFileKeys,
            [&file](const auto &key) { return file.contains(key); }) ||
        !file.at("path").is_string() || !file.at("sha256").is_string()) {
      return core::makeError(core::ErrorCode::invalidArgument,
                             "Runtime installed-file metadata is invalid");
    }
    const auto path = file.at("path").get<std::string>();
    const auto hash = file.at("sha256").get<std::string>();
    if (path.empty() || !validHash(hash) ||
        !installedFilePaths.insert(path).second) {
      return core::makeError(core::ErrorCode::invalidArgument,
                             "Runtime installed-file metadata is invalid");
    }
  }

  return {};
}

core::Result<void>
validateRuntimePackages(const RuntimeProfileProvenance &runtime,
                        const nlohmann::json &components) {
  auto packages = runtime.packages;
  std::ranges::sort(packages, {}, &RuntimePackageIdentity::name);
  if (std::ranges::adjacent_find(packages, {}, &RuntimePackageIdentity::name) !=
      packages.end()) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Runtime package identities are duplicated");
  }
  std::vector<RuntimePackageIdentity> manifestPackages;
  manifestPackages.reserve(components.size());
  for (const auto &component : components) {
    if (!component.is_object()) {
      return core::makeError(core::ErrorCode::invalidArgument,
                             "Runtime package manifest entry is invalid");
    }
    const auto name = component.find("name");
    const auto version = component.find("version");
    const auto hash = component.find("artifactSha256");
    static const std::set<std::string> packageKeys{
        "artifactSha256", "licenses", "name", "upstreamUrl", "version"};
    if (component.size() != packageKeys.size() ||
        !std::ranges::all_of(packageKeys,
                             [&component](const auto &key) {
                               return component.contains(key);
                             }) ||
        name == component.end() || !name->is_string() ||
        version == component.end() || !version->is_string() ||
        hash == component.end() || !hash->is_string() ||
        !component.at("licenses").is_array() ||
        component.at("licenses").empty() ||
        !component.at("upstreamUrl").is_string()) {
      return core::makeError(core::ErrorCode::invalidArgument,
                             "Runtime package manifest entry is invalid");
    }
    manifestPackages.push_back({
        .name = name->get<std::string>(),
        .version = version->get<std::string>(),
        .artifactHash = hash->get<std::string>(),
    });
  }
  std::ranges::sort(manifestPackages, {}, &RuntimePackageIdentity::name);
  if (manifestPackages != packages ||
      std::ranges::any_of(packages, [](const auto &package) {
        return package.name.empty() || package.version.empty() ||
               !validHash(package.artifactHash);
      })) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Runtime package set does not match its manifest");
  }
  const auto stockbt = std::ranges::find(packages, std::string{"stockbt"},
                                         &RuntimePackageIdentity::name);
  if (stockbt == packages.end() ||
      stockbt->artifactHash != runtime.stockbtSourceHash) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Runtime stockbt source hash is inconsistent");
  }
  return {};
}

core::Result<void>
validateRuntimeProvenance(const RuntimeProfileProvenance &runtime) {
  constexpr std::size_t maximumManifestBytes = std::size_t{1024} * 1024U;
  if (runtime.canonicalManifestJson.size() > maximumManifestBytes) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Runtime profile manifest exceeds 1 MiB");
  }
  auto manifest = parseCanonicalJson(runtime.canonicalManifestJson);
  if (!manifest.ok() || !manifest.value().is_object()) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Runtime profile manifest is invalid");
  }
  const auto canonicalManifest = serializeCanonicalJson(manifest.value());
  if (!canonicalManifest.ok() ||
      canonicalManifest.value() != runtime.canonicalManifestJson ||
      !validHash(runtime.manifestHash) ||
      runtime.manifestHash != core::sha256(runtime.canonicalManifestJson) ||
      runtime.profileId.empty() || runtime.pythonVersion.empty() ||
      runtime.pythonAbi.empty() || !validHash(runtime.stockbtSourceHash)) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Runtime profile provenance is inconsistent");
  }

  const auto &value = manifest.value();
  static const std::set<std::string> manifestKeys{"architecture",
                                                  "components",
                                                  "installedFiles",
                                                  "platform",
                                                  "profileBuilderVersion",
                                                  "profileId",
                                                  "pythonAbi",
                                                  "pythonExecutable",
                                                  "pythonVersion",
                                                  "schemaVersion",
                                                  "stockbtApiVersion",
                                                  "stockbtSourceSha256"};
  struct StringFieldExpectation {
    std::string_view key;
    std::string_view expected;
  };
  constexpr auto stringFieldMatches =
      [](const nlohmann::json &object,
         const StringFieldExpectation &expectation) {
        const auto entry = object.find(std::string{expectation.key});
        return entry != object.end() && entry->is_string() &&
               entry->get_ref<const std::string &>() == expectation.expected;
      };
  const auto components = value.find("components");
  const auto schema = value.find("schemaVersion");
  const auto installedFiles = value.find("installedFiles");
  const auto builder = value.find("profileBuilderVersion");
  const auto pythonExecutable = value.find("pythonExecutable");
  if (value.size() != manifestKeys.size() ||
      !std::ranges::all_of(
          manifestKeys,
          [&value](const auto &key) { return value.contains(key); }) ||
      schema == value.end() || !schema->is_number_unsigned() ||
      schema->get<std::uint64_t>() != 1 ||
      !stringFieldMatches(value, {"platform", "macos"}) ||
      !stringFieldMatches(value, {"architecture", "arm64"}) ||
      !stringFieldMatches(value, {"stockbtApiVersion", "1"}) ||
      builder == value.end() || !builder->is_string() ||
      builder->get_ref<const std::string &>().empty() ||
      pythonExecutable == value.end() || !pythonExecutable->is_string() ||
      pythonExecutable->get_ref<const std::string &>().empty() ||
      installedFiles == value.end() || !installedFiles->is_array() ||
      installedFiles->empty() ||
      !stringFieldMatches(value, {"profileId", runtime.profileId}) ||
      !stringFieldMatches(value, {"pythonVersion", runtime.pythonVersion}) ||
      !stringFieldMatches(value, {"pythonAbi", runtime.pythonAbi}) ||
      !stringFieldMatches(value,
                          {"stockbtSourceSha256", runtime.stockbtSourceHash}) ||
      components == value.end() || !components->is_array() ||
      components->size() != runtime.packages.size()) {
    return core::makeError(
        core::ErrorCode::invalidArgument,
        "Runtime profile identity does not match its manifest");
  }

  const auto installedFileValidation =
      validateRuntimeInstalledFiles(*installedFiles);
  if (!installedFileValidation.ok()) {
    return installedFileValidation.error();
  }
  return validateRuntimePackages(runtime, *components);
}

core::Result<void> validateCanonicalRecord(const CanonicalRecord &record,
                                           const RunDescriptor &descriptor,
                                           const core::ErrorCode errorCode) {
  const auto invalid = [&](const std::string &message) {
    return core::makeError(errorCode, message);
  };
  if (record.family < RecordFamily::order ||
      record.family > RecordFamily::terminalDiagnostic ||
      record.side < OrderSide::none || record.side > OrderSide::sell) {
    return invalid("Canonical record enum is invalid");
  }
  if (std::ranges::find(descriptor.universe, record.symbol) ==
          descriptor.universe.end() ||
      record.timestamp < descriptor.range.start ||
      record.timestamp >= descriptor.range.end) {
    return invalid("Canonical record identity or timestamp is invalid");
  }
  switch (record.family) {
  case RecordFamily::order:
    if (record.side == OrderSide::none || !record.quantityShares.has_value() ||
        *record.quantityShares <= 0) {
      return invalid("Canonical order payload is invalid");
    }
    break;
  case RecordFamily::fill:
    if (record.side == OrderSide::none || !record.quantityShares.has_value() ||
        *record.quantityShares <= 0 || !record.priceNanodollars.has_value() ||
        *record.priceNanodollars <= 0 ||
        !record.amountMicrodollars.has_value() ||
        *record.amountMicrodollars < 0) {
      return invalid("Canonical fill payload is invalid");
    }
    break;
  case RecordFamily::portfolio:
    if (record.side != OrderSide::none ||
        !record.cashMicrodollars.has_value() ||
        !record.marketValueMicrodollars.has_value() ||
        !record.equityMicrodollars.has_value() ||
        !record.pnlMicrodollars.has_value() ||
        !record.positionShares.has_value()) {
      return invalid("Canonical portfolio payload is invalid");
    }
    break;
  case RecordFamily::cost:
    if (record.side == OrderSide::none || !record.quantityShares.has_value() ||
        *record.quantityShares <= 0 || !record.amountMicrodollars.has_value() ||
        *record.amountMicrodollars < 0) {
      return invalid("Canonical cost payload is invalid");
    }
    break;
  case RecordFamily::warning:
  case RecordFamily::log:
  case RecordFamily::terminalDiagnostic:
    if (record.side != OrderSide::none || record.text.empty()) {
      return invalid("Canonical diagnostic payload is invalid");
    }
    break;
  }
  return {};
}

core::Result<void>
validatePythonStrategyProvenance(const ResultProvenance &provenance) {
  constexpr std::size_t maximumStrategySourceBytes = std::size_t{1024} * 1024U;
  if (provenance.sourceUtf8.empty() || provenance.sourceHash.empty() ||
      provenance.sourceUtf8.size() > maximumStrategySourceBytes ||
      provenance.sourceUtf8.find('\0') != std::string::npos ||
      provenance.sourceUtf8.find('\r') != std::string::npos ||
      provenance.sourceUtf8.starts_with("\xef\xbb\xbf") ||
      provenance.sourceHash != core::sha256(provenance.sourceUtf8) ||
      !validHash(provenance.sourceHash) || provenance.apiVersion.empty() ||
      provenance.templateVersion.empty() ||
      !provenance.canonicalPlanJson.empty() || !provenance.planHash.empty() ||
      !provenance.runtime.has_value()) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Python Strategy provenance is incomplete");
  }
  if (!std::ranges::all_of(
          provenance.provenanceAvailability, [](const auto &entry) {
            return entry.second == ProvenanceAvailabilityState::recorded;
          })) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "New Python provenance cannot be legacy-unrecorded");
  }
  const auto sourceJson =
      serializeCanonicalJson(nlohmann::json(provenance.sourceUtf8));
  if (!sourceJson.ok()) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Python Strategy source is not valid UTF-8");
  }
  return validateRuntimeProvenance(*provenance.runtime);
}

core::Result<void>
validateSelectableStrategyProvenance(const ResultProvenance &provenance) {
  if (!provenance.sourceUtf8.empty() || !provenance.sourceHash.empty() ||
      provenance.apiVersion.empty() || provenance.templateVersion.empty() ||
      provenance.canonicalPlanJson.empty() || !validHash(provenance.planHash) ||
      provenance.runtime.has_value()) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Selectable Strategy provenance is incomplete");
  }
  auto plan = parseCanonicalJson(provenance.canonicalPlanJson);
  if (!plan.ok() || !plan.value().is_object()) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Selectable Strategy plan is invalid");
  }
  const auto canonicalPlan = serializeCanonicalJson(plan.value());
  if (!canonicalPlan.ok() ||
      canonicalPlan.value() != provenance.canonicalPlanJson) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Selectable Strategy plan is not canonical");
  }
  return {};
}

core::Result<void>
validateUnattributedStrategyProvenance(const ResultProvenance &provenance) {
  if (provenance.runtime.has_value()) {
    return core::makeError(
        core::ErrorCode::invalidArgument,
        "Non-Python Result cannot contain a runtime profile");
  }
  if (provenance.strategyMode == StrategyMode::legacyUnrecorded) {
    const auto isRecorded = [&provenance](const std::string_view key) {
      const auto entry =
          provenance.provenanceAvailability.find(std::string{key});
      return entry != provenance.provenanceAvailability.end() &&
             entry->second == ProvenanceAvailabilityState::recorded;
    };
    if (isRecorded("strategyApi") || isRecorded("strategyArtifact") ||
        isRecorded("strategyMode") || isRecorded("strategyTemplate") ||
        isRecorded("runtimeProfile") || isRecorded("runtimePackages")) {
      return core::makeError(
          core::ErrorCode::invalidArgument,
          "Legacy Strategy provenance cannot claim unrecorded values");
    }
  }
  return {};
}

core::Result<void>
validateSchemaThreeStrategyProvenance(const ResultProvenance &provenance) {
  switch (provenance.strategyMode) {
  case StrategyMode::python:
    return validatePythonStrategyProvenance(provenance);
  case StrategyMode::selectableConditions:
    return validateSelectableStrategyProvenance(provenance);
  case StrategyMode::starter:
  case StrategyMode::legacyUnrecorded:
    return validateUnattributedStrategyProvenance(provenance);
  }
  return core::makeError(core::ErrorCode::invalidArgument,
                         "Schema-3 Strategy mode is invalid");
}

core::Result<void>
validateSchemaThreeProvenance(const RunDescriptor &descriptor) {
  const auto &provenance = descriptor.provenance;
  constexpr std::size_t maximumCanonicalParametersBytes =
      std::size_t{64} * 1024U;
  const auto costsRecorded =
      provenance.provenanceAvailability.contains("costs") &&
      provenance.provenanceAvailability.at("costs") ==
          ProvenanceAvailabilityState::recorded;
  const auto engineBuildRecorded =
      provenance.provenanceAvailability.contains("engineBuild") &&
      provenance.provenanceAvailability.at("engineBuild") ==
          ProvenanceAvailabilityState::recorded;
  const auto seedRecorded =
      provenance.provenanceAvailability.contains("seed") &&
      provenance.provenanceAvailability.at("seed") ==
          ProvenanceAvailabilityState::recorded;
  if (provenance.timeframe != descriptor.dataSelection.timeframe ||
      (provenance.engineBuild.has_value() != engineBuildRecorded) ||
      (provenance.engineBuild.has_value() && provenance.engineBuild->empty()) ||
      (provenance.seed.has_value() != seedRecorded) ||
      (provenance.costProfile.has_value() != costsRecorded) ||
      (provenance.commissionRatePartsPerBillion.has_value() != costsRecorded) ||
      (provenance.slippageRatePartsPerBillion.has_value() != costsRecorded) ||
      (provenance.costProfile.has_value() && provenance.costProfile->empty()) ||
      provenance.canonicalParametersJson.size() >
          maximumCanonicalParametersBytes ||
      (provenance.commissionRatePartsPerBillion.has_value() &&
       *provenance.commissionRatePartsPerBillion < 0) ||
      (provenance.slippageRatePartsPerBillion.has_value() &&
       *provenance.slippageRatePartsPerBillion < 0) ||
      !validStrategyMode(provenance.strategyMode) ||
      !validProvenanceAvailability(provenance.provenanceAvailability)) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Schema-3 Result provenance is invalid");
  }
  auto parameters = parseCanonicalJson(provenance.canonicalParametersJson);
  if (!parameters.ok() ||
      (provenance.strategyMode == StrategyMode::legacyUnrecorded
           ? !parameters.value().is_null()
           : !parameters.value().is_object())) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Schema-3 strategy parameters are invalid");
  }
  const auto canonicalParameters = serializeCanonicalJson(parameters.value());
  if (!canonicalParameters.ok() ||
      canonicalParameters.value() != provenance.canonicalParametersJson) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Schema-3 strategy parameters are not canonical");
  }
  if (provenance.strategyMode == StrategyMode::python &&
      descriptor.strategyHash != provenance.sourceHash) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Python strategy hash does not match its source");
  }
  return validateSchemaThreeStrategyProvenance(provenance);
}

constexpr RunStatus tradingTerminalStatus(TradingTerminalReason reason) {
  switch (reason) {
  case TradingTerminalReason::userEnded:
  case TradingTerminalReason::dataExhausted:
    return RunStatus::completed;
  case TradingTerminalReason::interrupted:
    return RunStatus::interrupted;
  case TradingTerminalReason::canceled:
    return RunStatus::canceled;
  case TradingTerminalReason::failed:
    return RunStatus::failed;
  }
  return RunStatus::failed;
}

core::Result<void> validateDescriptor(const RunDescriptor &descriptor) {
  const auto supportedSchema = descriptor.schemaVersion == schemaTwoVersion ||
                               descriptor.schemaVersion == schemaThreeVersion ||
                               descriptor.schemaVersion == schemaFourVersion;
  if (descriptor.universe.empty() ||
      descriptor.range.start >= descriptor.range.end ||
      descriptor.initialCapitalMicrodollars <= 0 ||
      descriptor.strategyId.empty() || !validHash(descriptor.strategyHash) ||
      !supportedSchema || !validHash(descriptor.dataSelection.snapshotId) ||
      descriptor.dataSelection.timeframe != "ohlcv-1h" ||
      descriptor.dataSelection.profile.empty() ||
      descriptor.dataSelection.spans.empty()) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Run descriptor is invalid");
  }
  const auto &sessionMetadata = descriptor.trading;
  if ((descriptor.schemaVersion == schemaFourVersion) !=
      sessionMetadata.has_value()) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Simulated Trading Result descriptor is invalid");
  }
  if (sessionMetadata.has_value()) {
    if (descriptor.strategyId != "manual-trading" ||
        sessionMetadata->initialCapitalMicrodollars !=
            descriptor.initialCapitalMicrodollars ||
        sessionMetadata->resolvedStartTimestamp < descriptor.range.start ||
        sessionMetadata->resolvedStartTimestamp >= descriptor.range.end) {
      return core::makeError(core::ErrorCode::invalidArgument,
                             "Simulated Trading Result descriptor is invalid");
    }
    const auto serialized =
        detail::serializeTradingDescriptor(descriptor.trading.value());
    if (!serialized.ok()) {
      return serialized.error();
    }
  }
  auto universe = descriptor.universe;
  std::ranges::sort(universe);
  if (std::ranges::adjacent_find(universe) != universe.end()) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Run universe must contain unique symbols");
  }
  std::optional<std::size_t> previousOrdinal;
  for (const auto &span : descriptor.dataSelection.spans) {
    if ((previousOrdinal.has_value() &&
         *previousOrdinal >= span.segmentOrdinal) ||
        !std::ranges::binary_search(universe, span.symbol) ||
        !validHash(span.segmentId) || span.segmentHash != span.segmentId ||
        span.rowCount == 0 || span.firstTimestamp > span.lastTimestamp) {
      return core::makeError(core::ErrorCode::invalidArgument,
                             "Data Selection span is invalid");
    }
    previousOrdinal = span.segmentOrdinal;
  }
  if (descriptor.schemaVersion == schemaThreeVersion) {
    return validateSchemaThreeProvenance(descriptor);
  }
  return {};
}

core::Result<void>
validateDataSelection(const std::filesystem::path &dataRoot,
                      const data::DataSelectionIdentity &identity,
                      const core::CancellationToken &cancellation = {},
                      DataSelectionValidationCache *cache = nullptr) {
  if (cancellation.isCancellationRequested()) {
    return core::makeError(core::ErrorCode::cancelled,
                           "Data Selection validation was cancelled");
  }
  if (cache != nullptr && cache->validatedSelections.contains(identity)) {
    return {};
  }
  auto reader =
      data::ReleaseSnapshotReader::openExact(dataRoot, identity, cancellation);
  if (!reader.ok()) {
    return reader.error();
  }
  if (cache != nullptr) {
    cache->validatedSelections.insert(identity);
  }
  return {};
}

std::string joinUniverse(const std::vector<std::string> &universe) {
  std::string joined;
  for (const auto &symbol : universe) {
    if (!joined.empty()) {
      joined.push_back('\n');
    }
    joined.append(symbol);
  }
  return joined;
}

std::vector<std::string> splitUniverse(const std::string_view joined) {
  std::vector<std::string> universe;
  std::size_t start = 0;
  while (start <= joined.size()) {
    const auto end = joined.find('\n', start);
    universe.emplace_back(joined.substr(start, end - start));
    if (end == std::string_view::npos) {
      break;
    }
    start = end + 1;
  }
  return universe;
}

nlohmann::json
dataSelectionIndexJson(const data::DataSelectionIdentity &identity) {
  nlohmann::json spans = nlohmann::json::array();
  for (const auto &span : identity.spans) {
    spans.push_back(
        {{"firstRow", std::to_string(span.firstRow)},
         {"firstTimestampUnixMillis",
          std::to_string(core::time::toUnixMillis(span.firstTimestamp))},
         {"lastTimestampUnixMillis",
          std::to_string(core::time::toUnixMillis(span.lastTimestamp))},
         {"manifestOrdinal", std::to_string(span.segmentOrdinal)},
         {"rowCount", std::to_string(span.rowCount)},
         {"segmentHash", span.segmentHash},
         {"segmentId", span.segmentId},
         {"symbol", span.symbol}});
  }
  return {{"aggregationProfile", identity.profile},
          {"calendarHash", identity.calendarHash},
          {"snapshotId", identity.snapshotId},
          {"sourceTimeframe", identity.timeframe},
          {"splitManifestHash", identity.splitManifestHash},
          {"spans", std::move(spans)}};
}

std::optional<std::size_t> parseIndexSize(const nlohmann::json &value) {
  if (!value.is_string()) {
    return std::nullopt;
  }
  std::size_t parsed = 0;
  const auto text = value.get<std::string>();
  if (text.empty()) {
    return std::nullopt;
  }
  const auto conversion =
      std::from_chars(text.data(), text.data() + text.size(), parsed);
  if (conversion.ec != std::errc{} ||
      conversion.ptr != text.data() + text.size()) {
    return std::nullopt;
  }
  return parsed;
}

std::optional<std::int64_t> parseIndexInteger(const nlohmann::json &value) {
  if (!value.is_string()) {
    return std::nullopt;
  }
  std::int64_t parsed = 0;
  const auto text = value.get<std::string>();
  if (text.empty()) {
    return std::nullopt;
  }
  const auto conversion =
      std::from_chars(text.data(), text.data() + text.size(), parsed);
  if (conversion.ec != std::errc{} ||
      conversion.ptr != text.data() + text.size()) {
    return std::nullopt;
  }
  return parsed;
}

core::Result<data::DataSelectionIdentity>
parseDataSelectionIndexJson(const std::string_view serialized) {
  auto parsed = parseCanonicalJson(serialized);
  if (!parsed.ok() || !parsed.value().is_object() ||
      parsed.value().size() != 6 ||
      !parsed.value().contains("aggregationProfile") ||
      !parsed.value()["aggregationProfile"].is_string() ||
      !parsed.value().contains("calendarHash") ||
      !parsed.value()["calendarHash"].is_string() ||
      !parsed.value().contains("snapshotId") ||
      !parsed.value()["snapshotId"].is_string() ||
      !parsed.value().contains("sourceTimeframe") ||
      !parsed.value()["sourceTimeframe"].is_string() ||
      !parsed.value().contains("splitManifestHash") ||
      !parsed.value()["splitManifestHash"].is_string() ||
      !parsed.value().contains("spans") ||
      !parsed.value()["spans"].is_array()) {
    return core::makeError(core::ErrorCode::schemaMismatch,
                           "Result summary index selection is invalid");
  }
  const auto &json = parsed.value();
  data::DataSelectionIdentity identity{
      .snapshotId = json["snapshotId"].get<std::string>(),
      .calendarHash = json["calendarHash"].get<std::string>(),
      .splitManifestHash = json["splitManifestHash"].get<std::string>(),
      .timeframe = json["sourceTimeframe"].get<std::string>(),
      .profile = json["aggregationProfile"].get<std::string>(),
      .spans = {},
  };
  for (const auto &span : json["spans"]) {
    if (!span.is_object() || span.size() != 8 || !span.contains("firstRow") ||
        !span.contains("firstTimestampUnixMillis") ||
        !span.contains("lastTimestampUnixMillis") ||
        !span.contains("manifestOrdinal") || !span.contains("rowCount") ||
        !span.contains("segmentHash") || !span["segmentHash"].is_string() ||
        !span.contains("segmentId") || !span["segmentId"].is_string() ||
        !span.contains("symbol") || !span["symbol"].is_string()) {
      return core::makeError(core::ErrorCode::schemaMismatch,
                             "Result summary index span is invalid");
    }
    const auto firstRow = parseIndexSize(span["firstRow"]);
    const auto firstTimestamp =
        parseIndexInteger(span["firstTimestampUnixMillis"]);
    const auto lastTimestamp =
        parseIndexInteger(span["lastTimestampUnixMillis"]);
    const auto ordinal = parseIndexSize(span["manifestOrdinal"]);
    const auto rowCount = parseIndexSize(span["rowCount"]);
    if (!firstRow || !firstTimestamp || !lastTimestamp || !ordinal ||
        !rowCount) {
      return core::makeError(core::ErrorCode::schemaMismatch,
                             "Result summary index span values are invalid");
    }
    identity.spans.push_back({
        .segmentOrdinal = *ordinal,
        .symbol = span["symbol"].get<std::string>(),
        .segmentId = span["segmentId"].get<std::string>(),
        .segmentHash = span["segmentHash"].get<std::string>(),
        .firstRow = *firstRow,
        .rowCount = *rowCount,
        .firstTimestamp = core::time::fromUnixMillis(*firstTimestamp),
        .lastTimestamp = core::time::fromUnixMillis(*lastTimestamp),
    });
  }
  return identity;
}

core::Result<std::string>
hashArtifactFile(const std::filesystem::path &path,
                 const core::CancellationToken &cancellation) {
#if defined(BTE_ENABLE_TEST_HOOKS)
  const auto started = std::chrono::steady_clock::now();
#endif
  std::ifstream input(path, std::ios::binary);
  if (!input.is_open()) {
    return storageError("Unable to read Result artifact for summary index");
  }
  core::Sha256Accumulator digest;
  std::array<char, std::size_t{64} * 1024> buffer{};
  while (input) {
    if (cancellation.isCancellationRequested()) {
      return core::makeError(core::ErrorCode::cancelled,
                             "Result catalog load was cancelled");
    }
    input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
    const auto count = input.gcount();
    if (count > 0) {
      digest.update(std::as_bytes(
          std::span{buffer.data(), static_cast<std::size_t>(count)}));
    }
  }
  if (input.bad()) {
    return storageError("Unable to read Result artifact for summary index");
  }
#if defined(BTE_ENABLE_TEST_HOOKS)
  catalogArtifactHashMicroseconds().fetch_add(static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::microseconds>(
          std::chrono::steady_clock::now() - started)
          .count()));
#endif
  return digest.finalize();
}

std::string textColumn(sqlite3_stmt *statement, const int column) {
  const auto *value = sqlite3_column_text(statement, column);
  if (value == nullptr) {
    return {};
  }
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): SQLite
  return std::string{reinterpret_cast<const char *>(value)};
}

std::optional<std::int64_t> optionalIntegerColumn(sqlite3_stmt *statement,
                                                  const int column) {
  if (sqlite3_column_type(statement, column) == SQLITE_NULL) {
    return std::nullopt;
  }
  return sqlite3_column_int64(statement, column);
}

void appendUnsigned(std::string &bytes, const std::uint64_t value) {
  for (int shift = 56; shift >= 0; shift -= 8) {
    bytes.push_back(static_cast<char>((value >> shift) & 0xffU));
  }
}

void appendFrame(std::string &bytes, const char tag,
                 const std::string_view value) {
  bytes.push_back(tag);
  appendUnsigned(bytes, value.size());
  bytes.append(value);
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): typed canonical frame
void appendInteger(std::string &bytes, const char tag,
                   const std::int64_t value) {
  // Integer frames always carry eight bytes. Write directly into the canonical
  // stream instead of constructing a temporary string for every record field.
  bytes.push_back(tag);
  appendUnsigned(bytes, 8);
  appendUnsigned(bytes, static_cast<std::uint64_t>(value));
}

void appendOptionalInteger(std::string &bytes, const char tag,
                           const std::optional<std::int64_t> value) {
  if (!value.has_value()) {
    appendFrame(bytes, tag, std::string_view{});
    return;
  }
  appendInteger(bytes, tag, *value);
}

std::string canonicalHashSchemaTwo(
    const RunDescriptor &descriptor,
    const std::vector<CanonicalRecord> &records, const RunStatus status,
    const std::string_view terminalReason, const FinalSummary &summary,
    const std::span<const CanonicalRecord> terminalTail = {}) {
  std::string bytes{"BTE-CANONICAL-RESULT"};
  bytes.push_back('\0');
  appendInteger(bytes, 'v', schemaVersion);
  for (const auto &symbol : descriptor.universe) {
    appendFrame(bytes, 'u', symbol);
  }
  appendInteger(bytes, 's', core::time::toUnixMillis(descriptor.range.start));
  appendInteger(bytes, 'e', core::time::toUnixMillis(descriptor.range.end));
  appendInteger(bytes, 'c', descriptor.initialCapitalMicrodollars);
  appendFrame(bytes, 'i', descriptor.strategyId);
  appendFrame(bytes, 'h', descriptor.strategyHash);
  appendFrame(bytes, 'n', std::string{numericPolicy});
  appendFrame(bytes, 'a', std::string{aggregationPolicy});
  appendFrame(bytes, 'd', descriptor.dataSelection.snapshotId);
  appendFrame(bytes, 'd', descriptor.dataSelection.calendarHash);
  appendFrame(bytes, 'd', descriptor.dataSelection.splitManifestHash);
  appendFrame(bytes, 'd', descriptor.dataSelection.timeframe);
  appendFrame(bytes, 'd', descriptor.dataSelection.profile);
  for (const auto &span : descriptor.dataSelection.spans) {
    appendInteger(bytes, 'o', static_cast<std::int64_t>(span.segmentOrdinal));
    appendFrame(bytes, 'y', span.symbol);
    appendFrame(bytes, 'g', span.segmentId);
    appendFrame(bytes, 'g', span.segmentHash);
    appendInteger(bytes, 'r', static_cast<std::int64_t>(span.firstRow));
    appendInteger(bytes, 'r', static_cast<std::int64_t>(span.rowCount));
    appendInteger(bytes, 't', core::time::toUnixMillis(span.firstTimestamp));
    appendInteger(bytes, 't', core::time::toUnixMillis(span.lastTimestamp));
  }
  for (const auto part :
       {std::span<const CanonicalRecord>{records}, terminalTail}) {
    for (const auto &record : part) {
      appendInteger(bytes, 'q', static_cast<std::int64_t>(record.sequence));
      appendInteger(bytes, 't', core::time::toUnixMillis(record.timestamp));
      appendFrame(bytes, 'y', record.symbol);
      appendInteger(bytes, 'f', static_cast<std::int64_t>(record.family));
      appendInteger(bytes, 'x', static_cast<std::int64_t>(record.side));
      appendOptionalInteger(bytes, '1', record.quantityShares);
      appendOptionalInteger(bytes, '2', record.priceNanodollars);
      appendOptionalInteger(bytes, '3', record.amountMicrodollars);
      appendOptionalInteger(bytes, '4', record.cashMicrodollars);
      appendOptionalInteger(bytes, '5', record.marketValueMicrodollars);
      appendOptionalInteger(bytes, '6', record.equityMicrodollars);
      appendOptionalInteger(bytes, 'p', record.pnlMicrodollars);
      appendOptionalInteger(bytes, '7', record.positionShares);
      appendFrame(bytes, 'm', record.text);
    }
  }
  appendInteger(bytes, 'z', static_cast<std::int64_t>(status));
  appendFrame(bytes, 'm', terminalReason);
  appendOptionalInteger(bytes, '8', summary.finalEquityMicrodollars);
  appendOptionalInteger(bytes, '9', summary.pnlMicrodollars);
  return core::sha256(bytes);
}

std::string familyName(const RecordFamily family) {
  switch (family) {
  case RecordFamily::order:
    return "order";
  case RecordFamily::fill:
    return "fill";
  case RecordFamily::portfolio:
    return "portfolio";
  case RecordFamily::cost:
    return "cost";
  case RecordFamily::warning:
    return "warning";
  case RecordFamily::log:
    return "log";
  case RecordFamily::terminalDiagnostic:
    return "terminal-diagnostic";
  }
  return {};
}

std::string sideName(const OrderSide side) {
  switch (side) {
  case OrderSide::none:
    return "none";
  case OrderSide::buy:
    return "buy";
  case OrderSide::sell:
    return "sell";
  }
  return {};
}

std::string runStatusName(const RunStatus status) {
  switch (status) {
  case RunStatus::running:
    return "running";
  case RunStatus::completed:
    return "completed";
  case RunStatus::failed:
    return "failed";
  case RunStatus::canceled:
    return "canceled";
  case RunStatus::interrupted:
    return "interrupted";
  case RunStatus::incomplete:
    return "incomplete";
  }
  return {};
}

nlohmann::json optionalDomainValue(const std::optional<std::int64_t> value) {
  return value.has_value() ? nlohmann::json(std::to_string(*value))
                           : nlohmann::json(nullptr);
} // GCOVR_EXCL_LINE: the compiler emits no executable instruction here.

nlohmann::json provenanceAvailabilityJson(const ResultProvenance &provenance) {
  nlohmann::json result = nlohmann::json::object();
  for (const auto &[key, state] : provenance.provenanceAvailability) {
    const auto name = detail::availabilityName(state);
    result[key] = name.has_value() ? nlohmann::json(std::string{*name})
                                   : nlohmann::json(nullptr);
  }
  return result;
}

void updateCanonicalFrame(core::Sha256Accumulator &digest, const char tag,
                          const std::string_view payload) {
  const auto length = static_cast<std::uint64_t>(payload.size());
  std::array<std::byte, 9> frameHeader{};
  frameHeader.front() = static_cast<std::byte>(static_cast<unsigned char>(tag));
  auto payloadLength = length;
  for (auto byte = frameHeader.rbegin(); byte != frameHeader.rend() - 1;
       ++byte) {
    *byte = static_cast<std::byte>(payloadLength & 0xffU);
    payloadLength >>= 8U;
  }
  digest.update(frameHeader);
  digest.update(std::as_bytes(std::span{payload.data(), payload.size()}));
}

core::Result<void> updateCanonicalJsonFrame(core::Sha256Accumulator &digest,
                                            const char tag,
                                            const nlohmann::json &value) {
  const auto payload = serializeCanonicalJson(value);
  if (!payload.ok()) {
    return payload.error();
  }
  updateCanonicalFrame(digest, tag, payload.value());
  return {};
}

core::Result<void>
updateSchemaThreeIdentityFrames(core::Sha256Accumulator &digest,
                                const RunDescriptor &descriptor) {
  const auto &provenance = descriptor.provenance;
  const auto optionalIntegerText =
      [](const std::optional<std::int64_t> value) -> nlohmann::json {
    return value.has_value() ? nlohmann::json(std::to_string(*value))
                             : nlohmann::json(nullptr);
  };
  const auto optionalString =
      [](const std::optional<std::string> &value) -> nlohmann::json {
    return value.has_value() ? nlohmann::json(*value) : nlohmann::json(nullptr);
  };

  const nlohmann::json header{
      {"aggregationPolicy", aggregationPolicy},
      {"commissionRatePartsPerBillion",
       optionalIntegerText(provenance.commissionRatePartsPerBillion)},
      {"costProfile", optionalString(provenance.costProfile)},
      {"engineBuild", optionalString(provenance.engineBuild)},
      {"hashFrameVersion", 3},
      {"initialCapitalMicrodollars",
       std::to_string(descriptor.initialCapitalMicrodollars)},
      {"numericPolicy", numericPolicy},
      {"provenanceAvailability", provenanceAvailabilityJson(provenance)},
      {"rangeEndUnixMillis",
       std::to_string(core::time::toUnixMillis(descriptor.range.end))},
      {"rangeStartUnixMillis",
       std::to_string(core::time::toUnixMillis(descriptor.range.start))},
      {"schemaVersion", 3},
      {"seed", optionalIntegerText(provenance.seed)},
      {"slippageRatePartsPerBillion",
       optionalIntegerText(provenance.slippageRatePartsPerBillion)},
      {"strategyHash", descriptor.strategyHash},
      {"strategyId", descriptor.strategyId},
      {"strategyMode",
       std::string{detail::strategyModeName(provenance.strategyMode)}},
      {"timeframe", provenance.timeframe},
      {"universe", descriptor.universe},
  };
  auto updated = updateCanonicalJsonFrame(digest, 'h', header);
  if (!updated.ok()) {
    return updated.error();
  }

  const auto parameters =
      parseCanonicalJson(provenance.canonicalParametersJson);
  if (!parameters.ok()) {
    return parameters.error();
  }
  nlohmann::json canonicalPlan = nullptr;
  if (!provenance.canonicalPlanJson.empty()) {
    auto parsedPlan = parseCanonicalJson(provenance.canonicalPlanJson);
    if (!parsedPlan.ok()) {
      return parsedPlan.error();
    }
    canonicalPlan = std::move(parsedPlan).value();
  }
  const nlohmann::json strategy{
      {"apiVersion", provenance.apiVersion.empty()
                         ? nlohmann::json(nullptr)
                         : nlohmann::json(provenance.apiVersion)},
      {"canonicalParameters", parameters.value()},
      {"canonicalPlan", std::move(canonicalPlan)},
      {"planHash", provenance.planHash.empty()
                       ? nlohmann::json(nullptr)
                       : nlohmann::json(provenance.planHash)},
      {"sourceHash", provenance.sourceHash.empty()
                         ? nlohmann::json(nullptr)
                         : nlohmann::json(provenance.sourceHash)},
      {"sourceUtf8", provenance.sourceUtf8.empty()
                         ? nlohmann::json(nullptr)
                         : nlohmann::json(provenance.sourceUtf8)},
      {"templateVersion", provenance.templateVersion.empty()
                              ? nlohmann::json(nullptr)
                              : nlohmann::json(provenance.templateVersion)},
  };
  updated = updateCanonicalJsonFrame(digest, 's', strategy);
  if (!updated.ok()) {
    return updated.error();
  }

  nlohmann::json runtime = nullptr;
  if (provenance.runtime.has_value()) {
    const auto &profile = *provenance.runtime;
    const auto manifest = parseCanonicalJson(profile.canonicalManifestJson);
    if (!manifest.ok()) {
      return manifest.error();
    }
    nlohmann::json packages = nlohmann::json::array();
    auto orderedPackages = profile.packages;
    std::ranges::sort(orderedPackages, {}, &RuntimePackageIdentity::name);
    for (const auto &package : orderedPackages) {
      packages.push_back({{"artifactHash", package.artifactHash},
                          {"name", package.name},
                          {"version", package.version}});
    }
    runtime = {{"abi", profile.pythonAbi},
               {"manifest", manifest.value()},
               {"manifestHash", profile.manifestHash},
               {"packages", std::move(packages)},
               {"profileId", profile.profileId},
               {"pythonVersion", profile.pythonVersion},
               {"stockbtSourceHash", profile.stockbtSourceHash}};
  }
  updated = updateCanonicalJsonFrame(digest, 'r', runtime);
  if (!updated.ok()) {
    return updated.error();
  }

  const auto &identity = descriptor.dataSelection;
  const nlohmann::json dataSelection{
      {"aggregationProfile", identity.profile},
      {"calendarHash", identity.calendarHash},
      {"snapshotId", identity.snapshotId},
      {"sourceTimeframe", identity.timeframe},
      {"splitManifestHash", identity.splitManifestHash},
  };
  updated = updateCanonicalJsonFrame(digest, 'd', dataSelection);
  if (!updated.ok()) {
    return updated.error();
  }
  for (const auto &span : identity.spans) {
    const nlohmann::json spanValue{
        {"firstRow", std::to_string(span.firstRow)},
        {"firstTimestampUnixMillis",
         std::to_string(core::time::toUnixMillis(span.firstTimestamp))},
        {"lastTimestampUnixMillis",
         std::to_string(core::time::toUnixMillis(span.lastTimestamp))},
        {"manifestOrdinal", std::to_string(span.segmentOrdinal)},
        {"rowCount", std::to_string(span.rowCount)},
        {"segmentHash", span.segmentHash},
        {"segmentId", span.segmentId},
        {"symbol", span.symbol},
    };
    updated = updateCanonicalJsonFrame(digest, 'p', spanValue);
    if (!updated.ok()) {
      return updated.error();
    }
  }

  return {};
}

core::Result<void> updateSchemaThreeRecordFrames(
    core::Sha256Accumulator &digest,
    const std::vector<CanonicalRecord> &records,
    const std::span<const CanonicalRecord> terminalTail) {
  for (const auto part :
       {std::span<const CanonicalRecord>{records}, terminalTail}) {
    for (const auto &record : part) {
      const nlohmann::json event{
          {"amountMicrodollars",
           optionalDomainValue(record.amountMicrodollars)},
          {"cashMicrodollars", optionalDomainValue(record.cashMicrodollars)},
          {"diagnosticPayload", record.text},
          {"equityMicrodollars",
           optionalDomainValue(record.equityMicrodollars)},
          {"family", familyName(record.family)},
          {"marketValueMicrodollars",
           optionalDomainValue(record.marketValueMicrodollars)},
          {"pnlMicrodollars", optionalDomainValue(record.pnlMicrodollars)},
          {"positionShares", optionalDomainValue(record.positionShares)},
          {"priceNanodollars", optionalDomainValue(record.priceNanodollars)},
          {"quantityShares", optionalDomainValue(record.quantityShares)},
          {"sequence", std::to_string(record.sequence)},
          {"side", sideName(record.side)},
          {"symbol", record.symbol},
          {"timestampUnixMillis",
           std::to_string(core::time::toUnixMillis(record.timestamp))},
      };
      const auto updated = updateCanonicalJsonFrame(digest, 'e', event);
      if (!updated.ok()) {
        return updated.error();
      }
    }
  }

  return {};
}

core::Result<std::string> canonicalHashSchemaThree(
    const RunDescriptor &descriptor,
    const std::vector<CanonicalRecord> &records, const RunStatus status,
    const std::string_view terminalReason, const FinalSummary &summary,
    const std::span<const CanonicalRecord> terminalTail) {
  core::Sha256Accumulator digest;
  constexpr std::string_view domain = "BTE-CANONICAL-RESULT-V3";
  digest.update(std::as_bytes(std::span{domain.data(), domain.size()}));
  constexpr std::array<std::byte, 1> separator{std::byte{0}};
  digest.update(separator);
  const auto identityFrames =
      updateSchemaThreeIdentityFrames(digest, descriptor);
  if (!identityFrames.ok()) {
    return identityFrames.error();
  }
  const auto recordFrames =
      updateSchemaThreeRecordFrames(digest, records, terminalTail);
  if (!recordFrames.ok()) {
    return recordFrames.error();
  }
  const nlohmann::json terminal{
      {"diagnosticComplete", summary.diagnosticsComplete},
      {"finalEquityMicrodollars",
       optionalDomainValue(summary.finalEquityMicrodollars)},
      {"pnlMicrodollars", optionalDomainValue(summary.pnlMicrodollars)},
      {"status", runStatusName(status)},
      {"terminalReason", terminalReason},
  };
  const auto updated = updateCanonicalJsonFrame(digest, 't', terminal);
  if (!updated.ok()) {
    return updated.error();
  }
  return digest.finalize();
}

core::Result<std::string> canonicalHashSchemaFour(
    const RunDescriptor &descriptor, const std::vector<TradingRecord> &records,
    const RunStatus status, const std::string_view terminalReason,
    const FinalSummary &summary) {
  if (!descriptor.trading.has_value()) {
    return core::makeError(core::ErrorCode::schemaMismatch,
                           "Simulated Trading Result descriptor is missing");
  }
  core::Sha256Accumulator digest;
  constexpr std::string_view domain = "BTE-MANUAL-TRADING-RESULT";
  digest.update(std::as_bytes(std::span{domain.data(), domain.size()}));
  constexpr std::array<std::byte, 1> separator{std::byte{0}};
  digest.update(separator);
  const auto &sessionMetadata = descriptor.trading.value();
  nlohmann::json spans = nlohmann::json::array();
  for (const auto &span : descriptor.dataSelection.spans) {
    spans.push_back(
        {{"firstRow", std::to_string(span.firstRow)},
         {"firstTimestampUnixMillis",
          std::to_string(core::time::toUnixMillis(span.firstTimestamp))},
         {"lastTimestampUnixMillis",
          std::to_string(core::time::toUnixMillis(span.lastTimestamp))},
         {"rowCount", std::to_string(span.rowCount)},
         {"segmentHash", span.segmentHash},
         {"segmentId", span.segmentId},
         {"segmentOrdinal", span.segmentOrdinal},
         {"symbol", span.symbol}});
  }
  const nlohmann::json header{
      {"dataSelection",
       {{"calendarHash", descriptor.dataSelection.calendarHash},
        {"profile", descriptor.dataSelection.profile},
        {"snapshotId", descriptor.dataSelection.snapshotId},
        {"spans", std::move(spans)},
        {"splitManifestHash", descriptor.dataSelection.splitManifestHash},
        {"timeframe", descriptor.dataSelection.timeframe}}},
      {"executionTimeframe", sessionMetadata.executionTimeframe},
      {"initialCapitalMicrodollars",
       std::to_string(sessionMetadata.initialCapitalMicrodollars)},
      {"modeVersion", sessionMetadata.modeVersion},
      {"numericPolicy", sessionMetadata.numericPolicy},
      {"pricePolicy", sessionMetadata.pricePolicy},
      {"rangeEndUnixMillis",
       std::to_string(core::time::toUnixMillis(descriptor.range.end))},
      {"rangeStartUnixMillis",
       std::to_string(core::time::toUnixMillis(descriptor.range.start))},
      {"resolvedStartBarIndex", sessionMetadata.resolvedStartBarIndex},
      {"resolvedStartTimestampUnixMillis",
       std::to_string(
           core::time::toUnixMillis(sessionMetadata.resolvedStartTimestamp))},
      {"schemaVersion", schemaFourVersion},
      {"startMode", sessionMetadata.startMode == TradingStartMode::selectedDate
                        ? "selectedDate"
                        : "randomDayBlind"},
      {"universe", descriptor.universe}};
  auto updated = updateCanonicalJsonFrame(digest, 'h', header);
  if (!updated.ok()) {
    return updated.error();
  }
  const auto serializedSession =
      detail::serializeTradingDescriptor(sessionMetadata);
  if (!serializedSession.ok()) {
    return serializedSession.error();
  }
  updateCanonicalFrame(digest, 's', serializedSession.value());
  for (std::size_t index = 0; index < records.size(); ++index) {
    if (records[index].sequence != index ||
        (index > 0U &&
         records[index - 1U].timestamp > records[index].timestamp)) {
      return core::makeError(core::ErrorCode::schemaMismatch,
                             "Simulated Trading record order is invalid");
    }
    const auto serialized = detail::serializeTradingRecord(records[index]);
    if (!serialized.ok()) {
      return serialized.error();
    }
    updateCanonicalFrame(digest, 'm', serialized.value());
  }
  const nlohmann::json terminal{
      {"diagnosticsComplete", summary.diagnosticsComplete},
      {"finalEquityMicrodollars",
       summary.finalEquityMicrodollars.has_value()
           ? nlohmann::json(
                 std::to_string(summary.finalEquityMicrodollars.value()))
           : nlohmann::json(nullptr)},
      {"pnlMicrodollars",
       summary.pnlMicrodollars.has_value()
           ? nlohmann::json(std::to_string(summary.pnlMicrodollars.value()))
           : nlohmann::json(nullptr)},
      {"status", runStatusName(status)},
      {"terminalReason", terminalReason},
  };
  updated = updateCanonicalJsonFrame(digest, 't', terminal);
  if (!updated.ok()) {
    return updated.error();
  }
  return digest.finalize();
}

core::Result<std::string>
canonicalHash(const RunDescriptor &descriptor,
              const std::vector<CanonicalRecord> &records,
              const RunStatus status, const std::string_view terminalReason,
              const FinalSummary &summary,
              const std::span<const CanonicalRecord> terminalTail = {},
              const std::vector<TradingRecord> &tradingRecords = {}) {
  if (descriptor.schemaVersion == schemaTwoVersion) {
    return canonicalHashSchemaTwo(descriptor, records, status, terminalReason,
                                  summary, terminalTail);
  }
  if (descriptor.schemaVersion == schemaThreeVersion) {
    return canonicalHashSchemaThree(descriptor, records, status, terminalReason,
                                    summary, terminalTail);
  }
  if (descriptor.schemaVersion == schemaFourVersion) {
    if (!records.empty() || !terminalTail.empty()) {
      return core::makeError(core::ErrorCode::schemaMismatch,
                             "Schema-4 Results cannot contain legacy records");
    }
    return canonicalHashSchemaFour(descriptor, tradingRecords, status,
                                   terminalReason, summary);
  }
  return core::makeError(core::ErrorCode::schemaMismatch,
                         "Result schema version is unsupported");
}

std::string allocateResultId() {
#if defined(BTE_ENABLE_TEST_HOOKS)
  if (auto forced = consumeForcedResultId(); forced.has_value()) {
    return std::move(*forced);
  }
#endif
  std::random_device source;
  constexpr auto digits = std::string_view{"0123456789abcdef"};
  std::string result(32, '0');
  for (auto &character : result) {
    character = digits[source() & 0xfU];
  }
  return result;
}

std::int64_t nowUtcMillis() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

// SQLite is the cross-process authority, including for aliased store paths.
// Each raw pointer below is an external C ABI output immediately owned by RAII.
class ResultLease final {
public:
  enum class Creation : std::uint8_t { existing, fresh, terminal };

  [[nodiscard]] static core::Result<std::unique_ptr<ResultLease>>
  acquire(const std::filesystem::path &root, const std::string &resultId,
          const Creation creation) {
    if (!validResultId(resultId)) {
      return core::makeError(core::ErrorCode::invalidArgument,
                             "Result lease ID is invalid");
    }
    const auto path = root / "Leases" / (resultId + ".sqlite3");
    if (creation != Creation::existing && !std::filesystem::exists(path)) {
      auto installed = install(root, resultId, path);
      if (!installed.ok()) {
        return installed.error();
      }
    } else if (creation == Creation::fresh) {
      return core::makeError(core::ErrorCode::resourceBusy,
                             "Result lease identity already exists");
    }
    auto lease = std::make_unique<ResultLease>();
    auto opened = lease->open(path);
    if (!opened.ok()) {
      return opened.error();
    }
    auto locked = lease->execute("BEGIN EXCLUSIVE");
    if (!locked.ok()) {
      return locked.error();
    }
    // Inspection never changes an existing database's journal configuration.
    auto mode = lease->query("PRAGMA journal_mode");
    if (!mode.ok()) {
      return mode.error();
    }
    if (mode.value().first != "delete") {
      return core::makeError(core::ErrorCode::schemaMismatch,
                             "Result lease requires DELETE journal mode");
    }
    auto identity =
        lease->query("SELECT result_id,protocol_version FROM lease_identity");
    if (!identity.ok()) {
      return identity.error();
    }
    if (identity.value().first != resultId || identity.value().second != 1) {
      return core::makeError(core::ErrorCode::schemaMismatch,
                             "Result lease identity or protocol is invalid");
    }
    return lease;
  }

private:
  struct SeedDirectory final {
    explicit SeedDirectory(std::filesystem::path directoryPath)
        : path(std::move(directoryPath)) {}

    SeedDirectory(const SeedDirectory &) = delete;
    SeedDirectory &operator=(const SeedDirectory &) = delete;
    SeedDirectory(SeedDirectory &&) = delete;
    SeedDirectory &operator=(SeedDirectory &&) = delete;

    std::filesystem::path path;
    ~SeedDirectory() {
      std::error_code ignored;
      std::filesystem::remove_all(path, ignored);
    }
  };

  [[nodiscard]] static core::Result<void>
  install(const std::filesystem::path &root, const std::string &resultId,
          const std::filesystem::path &destination) {
    // The directory is allocated exclusively. Publish a fully initialized,
    // closed database using a no-clobber hard link; never replace a lease
    // inode.
    const auto directory = root / "Leases" / ("Seed-" + allocateResultId());
    std::error_code errorCode;
    if (!std::filesystem::create_directory(directory, errorCode)) {
      return storageError("Unable to allocate Result lease initialization: " +
                          errorCode.message());
    }
    const SeedDirectory owner{directory};
    const auto source = directory / "Lease.sqlite3";
    {
      ResultLease seed;
      auto opened = seed.open(source, true);
      if (!opened.ok()) {
        return opened.error();
      }
      for (const auto &sql :
           {std::string{"PRAGMA journal_mode=DELETE"},
            std::string{"PRAGMA synchronous=EXTRA"},
            std::string{"CREATE TABLE lease_identity(result_id TEXT PRIMARY "
                        "KEY,protocol_version INTEGER NOT NULL)"},
            "INSERT INTO lease_identity VALUES('" + resultId + "',1)"}) {
        auto executed = seed.execute(sql);
        if (!executed.ok()) {
          return executed.error();
        }
      }
    }
    std::filesystem::create_hard_link(source, destination, errorCode);
    if (errorCode) {
      return core::makeError(
          errorCode == std::errc::file_exists ? core::ErrorCode::resourceBusy
                                              : core::ErrorCode::internal,
          "Unable to install Result lease: " + errorCode.message());
    }
    return {};
  }

  [[nodiscard]] core::Error error(const std::string &operation) const {
    const auto code = sqlite3_errcode(database_.get());
    return core::makeError(code == SQLITE_BUSY || code == SQLITE_LOCKED
                               ? core::ErrorCode::resourceBusy
                               : core::ErrorCode::schemaMismatch,
                           operation + ": " + sqlite3_errmsg(database_.get()));
  }

  [[nodiscard]] core::Result<void> open(const std::filesystem::path &path,
                                        const bool create = false) {
    sqlite3 *raw = nullptr;
    const auto flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_FULLMUTEX |
                       (create ? SQLITE_OPEN_CREATE : 0);
    const auto status =
        sqlite3_open_v2(core::pathUtf8(path).c_str(), &raw, flags, nullptr);
    database_.reset(raw);
    if (status != SQLITE_OK) {
      return error("Unable to open Result lease");
    }
    sqlite3_busy_timeout(database_.get(), 0);
    return execute("PRAGMA synchronous=EXTRA");
  }

  [[nodiscard]] core::Result<void> execute(const std::string &sql) {
    if (sqlite3_exec(database_.get(), sql.c_str(), nullptr, nullptr, nullptr) !=
        SQLITE_OK) {
      return error("Unable to acquire or initialize Result lease");
    }
    return {};
  }

  [[nodiscard]] core::Result<std::pair<std::string, int>>
  query(const std::string &sql) {
    sqlite3_stmt *raw = nullptr;
    const auto prepared =
        sqlite3_prepare_v2(database_.get(), sql.c_str(), -1, &raw, nullptr);
    const auto statement =
        std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>{
            raw, &sqlite3_finalize};
    if (prepared != SQLITE_OK || sqlite3_step(statement.get()) != SQLITE_ROW) {
      return error("Unable to validate Result lease");
    }
    auto value = std::pair{textColumn(statement.get(), 0),
                           (sqlite3_column_count(statement.get()) > 1
                                ? sqlite3_column_int(statement.get(), 1)
                                : 0)};
    if (sqlite3_step(statement.get()) != SQLITE_DONE) {
      return core::makeError(core::ErrorCode::schemaMismatch,
                             "Result lease metadata has duplicate identities");
    }
    return value;
  }

  std::unique_ptr<sqlite3, decltype(&sqlite3_close)> database_{nullptr,
                                                               &sqlite3_close};
};

std::vector<std::string> distinctSegments(const RunDescriptor &descriptor) {
  std::vector<std::string> ids;
  ids.reserve(descriptor.dataSelection.spans.size());
  for (const auto &span : descriptor.dataSelection.spans) {
    ids.push_back(span.segmentId);
  }
  std::ranges::sort(ids);
  const auto duplicates = std::ranges::unique(ids);
  ids.erase(duplicates.begin(), duplicates.end());
  return ids;
}

core::Result<void> createResultTables(Database &database,
                                      const RunDescriptor &descriptor) {
  for (
      const auto *const sql : {
          "PRAGMA journal_mode=WAL",
          "PRAGMA synchronous=FULL",
          "PRAGMA foreign_keys=ON",
          "CREATE TABLE result_meta(schema_version INTEGER NOT NULL, "
          "result_id TEXT PRIMARY KEY, status INTEGER NOT NULL, "
          "canonical_hash TEXT NOT NULL, terminal_reason TEXT NOT NULL, "
          "numeric_policy TEXT NOT NULL, aggregation_policy TEXT NOT NULL, "
          "created_utc_ms INTEGER NOT NULL, saved_utc_ms INTEGER NOT NULL)",
          "CREATE TABLE run_configuration(universe TEXT NOT NULL, "
          "range_start_ms INTEGER NOT NULL, range_end_ms INTEGER NOT NULL, "
          "initial_capital INTEGER NOT NULL, strategy_id TEXT NOT NULL, "
          "strategy_hash TEXT NOT NULL)",
          "CREATE TABLE data_selection(snapshot_id TEXT NOT NULL, "
          "calendar_hash TEXT NOT NULL, split_manifest_hash TEXT NOT NULL, "
          "timeframe TEXT NOT NULL, profile TEXT NOT NULL)",
          "CREATE TABLE result_capabilities(orders INTEGER NOT NULL, fills "
          "INTEGER NOT NULL, post_slice_portfolio INTEGER NOT NULL, "
          "slippage_costs INTEGER NOT NULL, warnings INTEGER NOT NULL, "
          "terminal_diagnostics INTEGER NOT NULL, trades INTEGER NOT NULL, "
          "metrics INTEGER NOT NULL, strategy_logs INTEGER NOT NULL, "
          "indicator_snapshots INTEGER NOT NULL, corporate_actions INTEGER "
          "NOT NULL, margin INTEGER NOT NULL)",
          "CREATE TABLE data_spans(ordinal INTEGER PRIMARY KEY, symbol TEXT "
          "NOT NULL, segment_id TEXT NOT NULL, segment_hash TEXT NOT NULL, "
          "first_row INTEGER NOT NULL, row_count INTEGER NOT NULL, "
          "first_timestamp_ms INTEGER NOT NULL, last_timestamp_ms INTEGER NOT "
          "NULL)",
          "CREATE TABLE canonical_records(sequence INTEGER PRIMARY KEY, "
          "timestamp_ms INTEGER NOT NULL, symbol TEXT NOT NULL, family INTEGER "
          "NOT NULL, side INTEGER NOT NULL, quantity INTEGER, price INTEGER, "
          "amount INTEGER, cash INTEGER, market_value INTEGER, equity INTEGER, "
          "pnl INTEGER, position INTEGER, text TEXT NOT NULL)",
          "CREATE TABLE summary(final_equity INTEGER, pnl INTEGER)",
      }) {
    auto executed = database.execute(sql);
    if (!executed.ok()) {
      return executed.error();
    }
  }
  if (descriptor.schemaVersion == schemaFourVersion) {
    for (const auto *const sql : {
             "CREATE TABLE manual_session(canonical_json TEXT NOT NULL)",
             "CREATE TABLE manual_records(sequence INTEGER PRIMARY KEY, "
             "record_type TEXT NOT NULL, timestamp_ms INTEGER NOT NULL, "
             "canonical_json TEXT NOT NULL)",
             "CREATE TABLE manual_request_outcomes(request_id TEXT PRIMARY "
             "KEY, payload_hash TEXT NOT NULL, first_sequence INTEGER NOT "
             "NULL, last_sequence INTEGER NOT NULL)",
         }) {
      auto executed = database.execute(sql);
      if (!executed.ok()) {
        return executed.error();
      }
    }
    return {};
  }
  if (descriptor.schemaVersion != schemaThreeVersion) {
    return {};
  }
  for (const auto *const sql : {
           "CREATE TABLE schema3_provenance(canonical_json TEXT NOT NULL)",
           "CREATE TABLE schema3_terminal_state(diagnostics_complete INTEGER "
           "NOT NULL)",
           "CREATE TABLE schema3_migration_origin(source_result_id TEXT NOT "
           "NULL, source_canonical_hash TEXT NOT NULL)",
       }) {
    auto executed = database.execute(sql);
    if (!executed.ok()) {
      return executed.error();
    }
  }
  return {};
}

core::Result<void> insertResultMetadata(Database &database,
                                        const RunDescriptor &descriptor,
                                        const std::string &resultId) {
  Statement meta;
  const auto prepared = meta.prepare(
      database, "INSERT INTO result_meta VALUES(?1,?2,?3,'','',?4,?5,?6,0)");
  if (!prepared.ok() || !meta.integer(1, descriptor.schemaVersion).ok() ||
      !meta.text(2, resultId).ok() ||
      !meta.integer(3, static_cast<std::int64_t>(RunStatus::running)).ok() ||
      !meta.text(4, numericPolicy).ok() ||
      !meta.text(5, aggregationPolicy).ok() ||
      !meta.integer(6, nowUtcMillis()).ok()) {
    return database.error("Unable to bind Result metadata");
  }
  auto inserted = meta.done();
  return inserted.ok() ? core::Result<void>{}
                       : core::Result<void>{inserted.error()};
}

core::Result<void> insertRunConfiguration(Database &database,
                                          const RunDescriptor &descriptor) {
  Statement run;
  const auto prepared =
      run.prepare(database, "INSERT INTO run_configuration VALUES("
                            "?1,?2,?3,?4,?5,?6)");
  if (!prepared.ok() || !run.text(1, joinUniverse(descriptor.universe)).ok() ||
      !run.integer(2, core::time::toUnixMillis(descriptor.range.start)).ok() ||
      !run.integer(3, core::time::toUnixMillis(descriptor.range.end)).ok() ||
      !run.integer(4, descriptor.initialCapitalMicrodollars).ok() ||
      !run.text(5, descriptor.strategyId).ok() ||
      !run.text(6, descriptor.strategyHash).ok()) {
    return database.error("Unable to bind Run Configuration");
  }
  auto inserted = run.done();
  return inserted.ok() ? core::Result<void>{}
                       : core::Result<void>{inserted.error()};
}

core::Result<void>
insertDataSelection(Database &database,
                    const data::DataSelectionIdentity &identity) {
  Statement selection;
  const auto prepared =
      selection.prepare(database, "INSERT INTO data_selection VALUES("
                                  "?1,?2,?3,?4,?5)");
  if (!prepared.ok() || !selection.text(1, identity.snapshotId).ok() ||
      !selection.text(2, identity.calendarHash).ok() ||
      !selection.text(3, identity.splitManifestHash).ok() ||
      !selection.text(4, identity.timeframe).ok() ||
      !selection.text(5, identity.profile).ok()) {
    return database.error("Unable to bind Data Selection");
  }
  auto inserted = selection.done();
  return inserted.ok() ? core::Result<void>{}
                       : core::Result<void>{inserted.error()};
}

core::Result<void> insertResultCapabilities(Database &database,
                                            const RunDescriptor &descriptor) {
  Statement capabilities;
  const auto prepared =
      capabilities.prepare(database, "INSERT INTO result_capabilities VALUES("
                                     "?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12)");
  const auto declared = capabilitiesFor(descriptor);
  const auto flag = [](const bool enabled) -> std::int64_t {
    return enabled ? 1 : 0;
  };
  if (!prepared.ok() || !capabilities.integer(1, flag(declared.orders)).ok() ||
      !capabilities.integer(2, flag(declared.fills)).ok() ||
      !capabilities.integer(3, flag(declared.postSlicePortfolio)).ok() ||
      !capabilities.integer(4, flag(declared.slippageCosts)).ok() ||
      !capabilities.integer(5, flag(declared.warnings)).ok() ||
      !capabilities.integer(6, flag(declared.terminalDiagnostics)).ok() ||
      !capabilities.integer(7, flag(declared.trades)).ok() ||
      !capabilities.integer(8, flag(declared.metrics)).ok() ||
      !capabilities.integer(9, flag(declared.strategyLogs)).ok() ||
      !capabilities.integer(10, flag(declared.indicatorSnapshots)).ok() ||
      !capabilities.integer(11, flag(declared.corporateActions)).ok() ||
      !capabilities.integer(12, flag(declared.margin)).ok()) {
    return database.error("Unable to bind Result capabilities");
  }
  auto inserted = capabilities.done();
  return inserted.ok() ? core::Result<void>{}
                       : core::Result<void>{inserted.error()};
}

core::Result<void>
insertSchemaThreeProvenance(Database &database,
                            const ResultProvenance &provenance) {
  auto serialized = detail::serializeStoredProvenance(provenance);
  if (!serialized.ok()) {
    return serialized.error();
  }
  Statement statement;
  const auto prepared =
      statement.prepare(database, "INSERT INTO schema3_provenance VALUES(?1)");
  if (!prepared.ok() || !statement.text(1, serialized.value()).ok()) {
    return database.error("Unable to bind schema-3 provenance");
  }
  auto inserted = statement.done();
  return inserted.ok() ? core::Result<void>{}
                       : core::Result<void>{inserted.error()};
}

core::Result<void>
insertDataSpans(Database &database,
                const std::vector<data::DataSegmentSpan> &spans) {
  for (const auto &span : spans) {
    Statement statement;
    const auto prepared = statement.prepare(
        database, "INSERT INTO data_spans VALUES(?1,?2,?3,?4,?5,?6,?7,?8)");
    if (!prepared.ok() ||
        !statement.integer(1, static_cast<std::int64_t>(span.segmentOrdinal))
             .ok() ||
        !statement.text(2, span.symbol).ok() ||
        !statement.text(3, span.segmentId).ok() ||
        !statement.text(4, span.segmentHash).ok() ||
        !statement.integer(5, static_cast<std::int64_t>(span.firstRow)).ok() ||
        !statement.integer(6, static_cast<std::int64_t>(span.rowCount)).ok() ||
        !statement.integer(7, core::time::toUnixMillis(span.firstTimestamp))
             .ok() ||
        !statement.integer(8, core::time::toUnixMillis(span.lastTimestamp))
             .ok()) {
      return database.error("Unable to bind Data Span");
    }
    auto inserted = statement.done();
    if (!inserted.ok()) {
      return inserted.error();
    }
  }
  return {};
}

core::Result<void> createResultSchema(Database &database,
                                      const RunDescriptor &descriptor,
                                      const std::string &resultId) {
  const auto tables = createResultTables(database, descriptor);
  if (!tables.ok()) {
    return tables.error();
  }
  const auto metadata = insertResultMetadata(database, descriptor, resultId);
  if (!metadata.ok()) {
    return metadata.error();
  }
  const auto run = insertRunConfiguration(database, descriptor);
  if (!run.ok()) {
    return run.error();
  }
  const auto selection =
      insertDataSelection(database, descriptor.dataSelection);
  if (!selection.ok()) {
    return selection.error();
  }
  const auto capabilities = insertResultCapabilities(database, descriptor);
  if (!capabilities.ok()) {
    return capabilities.error();
  }
  if (descriptor.schemaVersion == schemaThreeVersion) {
    const auto provenance =
        insertSchemaThreeProvenance(database, descriptor.provenance);
    if (!provenance.ok()) {
      return provenance.error();
    }
  } else if (descriptor.trading.has_value()) {
    auto serialized =
        detail::serializeTradingDescriptor(descriptor.trading.value());
    if (!serialized.ok()) {
      return serialized.error();
    }
    Statement tradingSession;
    const auto prepared = tradingSession.prepare(
        database, "INSERT INTO manual_session VALUES(?1)");
    if (!prepared.ok() || !tradingSession.text(1, serialized.value()).ok()) {
      return database.error("Unable to bind Simulated Trading session");
    }
    auto inserted = tradingSession.done();
    if (!inserted.ok()) {
      return inserted.error();
    }
  }
  return insertDataSpans(database, descriptor.dataSelection.spans);
}

// clang-format off
// NOLINTNEXTLINE(readability-function-cognitive-complexity): parser
core::Result<OpenedResult> readResultFile(
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): store paths
    const std::filesystem::path &path, const std::filesystem::path &dataRoot,
    const DataValidationPolicy dataValidation,
    const ResultStatusPolicy resultStatus = ResultStatusPolicy::terminalOnly,
    const core::CancellationToken &cancellation = {},
    const bool readOnly = false,
    DataSelectionValidationCache *selectionCache = nullptr) {
  // clang-format on
  if (cancellation.isCancellationRequested()) {
    return core::makeError(core::ErrorCode::cancelled,
                           "Result read was cancelled");
  }
  auto database = openDatabase(path, readOnly, false);
  if (!database.ok()) {
    return core::makeError(core::ErrorCode::schemaMismatch,
                           "Result database cannot be opened");
  }
  database.value()->observeCancellation(cancellation);
  Statement integrity;
  auto prepared =
      integrity.prepare(*database.value(), "PRAGMA integrity_check");
  if (!prepared.ok() || integrity.step() != SQLITE_ROW ||
      textColumn(integrity.handle(), 0) != "ok") {
    if (cancellation.isCancellationRequested()) {
      return core::makeError(core::ErrorCode::cancelled,
                             "Result read was cancelled");
    }
    return core::makeError(core::ErrorCode::schemaMismatch,
                           "Result database integrity check failed");
  }

  OpenedResult result;
  Statement meta;
  prepared = meta.prepare(*database.value(),
                          "SELECT schema_version,result_id,status,"
                          "canonical_hash,terminal_reason,numeric_policy,"
                          "aggregation_policy,saved_utc_ms FROM result_meta");
  if (!prepared.ok() || meta.step() != SQLITE_ROW) {
    return core::makeError(core::ErrorCode::schemaMismatch,
                           "Result schema or policy is incompatible");
  }
  const auto storedSchemaVersion = sqlite3_column_int64(meta.handle(), 0);
  if ((storedSchemaVersion != schemaTwoVersion &&
       storedSchemaVersion != schemaThreeVersion &&
       storedSchemaVersion != schemaFourVersion) ||
      textColumn(meta.handle(), 5) != numericPolicy ||
      textColumn(meta.handle(), 6) != aggregationPolicy) {
    if (cancellation.isCancellationRequested()) {
      return core::makeError(core::ErrorCode::cancelled,
                             "Result read was cancelled");
    }
    return core::makeError(core::ErrorCode::schemaMismatch,
                           "Result schema or policy is incompatible");
  }
  result.schemaVersion = storedSchemaVersion;
  result.descriptor.schemaVersion = storedSchemaVersion;
  result.resultId = textColumn(meta.handle(), 1);
  result.status = static_cast<RunStatus>(sqlite3_column_int(meta.handle(), 2));
  result.canonicalResultHash = textColumn(meta.handle(), 3);
  result.terminalReason = textColumn(meta.handle(), 4);
  result.savedUtcMillis = sqlite3_column_int64(meta.handle(), 7);
  if (!validResultId(result.resultId) || !validRunStatus(result.status) ||
      (result.status == RunStatus::running &&
       resultStatus != ResultStatusPolicy::allowRunning) ||
      (result.status != RunStatus::running &&
       !validHash(result.canonicalResultHash))) {
    return core::makeError(core::ErrorCode::schemaMismatch,
                           "Result metadata is incomplete");
  }

  Statement nameTable;
  prepared = nameTable.prepare(
      *database.value(),
      "SELECT count(*) FROM sqlite_master WHERE type='table' AND "
      "name='result_display_name'");
  if (!prepared.ok() || nameTable.step() != SQLITE_ROW) {
    return core::makeError(core::ErrorCode::schemaMismatch,
                           "Result display metadata cannot be inspected");
  }
  if (sqlite3_column_int(nameTable.handle(), 0) != 0) {
    Statement name;
    prepared =
        name.prepare(*database.value(), "SELECT name FROM result_display_name");
    if (!prepared.ok() || name.step() != SQLITE_ROW) {
      return core::makeError(core::ErrorCode::schemaMismatch,
                             "Result display name is invalid");
    }
    result.displayName = textColumn(name.handle(), 0);
    if (!validDisplayName(result.displayName) || name.step() != SQLITE_DONE) {
      return core::makeError(core::ErrorCode::schemaMismatch,
                             "Result display name is invalid");
    }
  }

  Statement run;
  prepared = run.prepare(*database.value(),
                         "SELECT universe,range_start_ms,range_end_ms,"
                         "initial_capital,strategy_id,strategy_hash FROM "
                         "run_configuration");
  if (!prepared.ok() || run.step() != SQLITE_ROW) {
    if (cancellation.isCancellationRequested()) {
      return core::makeError(core::ErrorCode::cancelled,
                             "Result read was cancelled");
    }
    return core::makeError(core::ErrorCode::schemaMismatch,
                           "Run Configuration is unavailable");
  }
  result.descriptor.universe = splitUniverse(textColumn(run.handle(), 0));
  result.descriptor.range = {
      .start =
          core::time::fromUnixMillis(sqlite3_column_int64(run.handle(), 1)),
      .end = core::time::fromUnixMillis(sqlite3_column_int64(run.handle(), 2)),
  };
  result.descriptor.initialCapitalMicrodollars =
      sqlite3_column_int64(run.handle(), 3);
  result.descriptor.strategyId = textColumn(run.handle(), 4);
  result.descriptor.strategyHash = textColumn(run.handle(), 5);

  Statement selection;
  prepared = selection.prepare(*database.value(),
                               "SELECT snapshot_id,calendar_hash,"
                               "split_manifest_hash,timeframe,profile FROM "
                               "data_selection");
  if (!prepared.ok() || selection.step() != SQLITE_ROW) {
    if (cancellation.isCancellationRequested()) {
      return core::makeError(core::ErrorCode::cancelled,
                             "Result read was cancelled");
    }
    return core::makeError(core::ErrorCode::schemaMismatch,
                           "Data Selection is unavailable");
  }
  auto &identity = result.descriptor.dataSelection;
  identity.snapshotId = textColumn(selection.handle(), 0);
  identity.calendarHash = textColumn(selection.handle(), 1);
  identity.splitManifestHash = textColumn(selection.handle(), 2);
  identity.timeframe = textColumn(selection.handle(), 3);
  identity.profile = textColumn(selection.handle(), 4);

  if (storedSchemaVersion == schemaThreeVersion) {
    Statement provenance;
    prepared = provenance.prepare(
        *database.value(), "SELECT canonical_json FROM schema3_provenance");
    if (!prepared.ok() || provenance.step() != SQLITE_ROW) {
      return core::makeError(core::ErrorCode::schemaMismatch,
                             "Schema-3 Result provenance is unavailable");
    }
    auto parsedProvenance =
        detail::parseStoredProvenance(textColumn(provenance.handle(), 0));
    if (!parsedProvenance.ok() || provenance.step() != SQLITE_DONE) {
      return core::makeError(core::ErrorCode::schemaMismatch,
                             "Schema-3 Result provenance is invalid");
    }
    result.descriptor.provenance = std::move(parsedProvenance).value();
    Statement migrationOrigin;
    prepared = migrationOrigin.prepare(
        *database.value(), "SELECT source_result_id,source_canonical_hash "
                           "FROM schema3_migration_origin");
    if (!prepared.ok()) {
      return core::makeError(core::ErrorCode::schemaMismatch,
                             "Schema-3 migration provenance is unavailable");
    }
    if (migrationOrigin.step() == SQLITE_ROW) {
      MigrationSourceIdentity origin{
          .resultId = textColumn(migrationOrigin.handle(), 0),
          .canonicalResultHash = textColumn(migrationOrigin.handle(), 1),
      };
      if (!validResultId(origin.resultId) ||
          !validHash(origin.canonicalResultHash) ||
          origin.resultId == result.resultId ||
          migrationOrigin.step() != SQLITE_DONE) {
        return core::makeError(core::ErrorCode::schemaMismatch,
                               "Schema-3 migration provenance is invalid");
      }
      result.migratedFrom = std::move(origin);
    }
    if ((result.descriptor.provenance.strategyMode ==
         StrategyMode::legacyUnrecorded) != result.migratedFrom.has_value()) {
      return core::makeError(
          core::ErrorCode::schemaMismatch,
          "Legacy schema-3 provenance requires migration identity");
    }
  }

  Statement capabilities;
  prepared = capabilities.prepare(
      *database.value(),
      "SELECT orders,fills,post_slice_portfolio,slippage_costs,warnings,"
      "terminal_diagnostics,trades,metrics,strategy_logs,indicator_snapshots,"
      "corporate_actions,margin FROM result_capabilities");
  if (!prepared.ok() || capabilities.step() != SQLITE_ROW) {
    if (cancellation.isCancellationRequested()) {
      return core::makeError(core::ErrorCode::cancelled,
                             "Result read was cancelled");
    }
    return core::makeError(core::ErrorCode::schemaMismatch,
                           "Result capability declaration is unavailable");
  }
  for (auto column = 0; column < 12; ++column) {
    const auto value = sqlite3_column_int(capabilities.handle(), column);
    if (value != 0 && value != 1) {
      return core::makeError(core::ErrorCode::schemaMismatch,
                             "Result capability declaration is invalid");
    }
  }
  result.capabilities = {
      .orders = sqlite3_column_int(capabilities.handle(), 0) != 0,
      .fills = sqlite3_column_int(capabilities.handle(), 1) != 0,
      .postSlicePortfolio = sqlite3_column_int(capabilities.handle(), 2) != 0,
      .slippageCosts = sqlite3_column_int(capabilities.handle(), 3) != 0,
      .warnings = sqlite3_column_int(capabilities.handle(), 4) != 0,
      .terminalDiagnostics = sqlite3_column_int(capabilities.handle(), 5) != 0,
      .trades = sqlite3_column_int(capabilities.handle(), 6) != 0,
      .metrics = sqlite3_column_int(capabilities.handle(), 7) != 0,
      .strategyLogs = sqlite3_column_int(capabilities.handle(), 8) != 0,
      .indicatorSnapshots = sqlite3_column_int(capabilities.handle(), 9) != 0,
      .corporateActions = sqlite3_column_int(capabilities.handle(), 10) != 0,
      .margin = sqlite3_column_int(capabilities.handle(), 11) != 0,
  };
  if (result.capabilities != capabilitiesFor(result.descriptor) ||
      capabilities.step() != SQLITE_DONE) {
    if (cancellation.isCancellationRequested()) {
      return core::makeError(core::ErrorCode::cancelled,
                             "Result read was cancelled");
    }
    return core::makeError(core::ErrorCode::schemaMismatch,
                           "Result capability declaration is invalid");
  }

  Statement spans;
  prepared = spans.prepare(
      *database.value(), "SELECT ordinal,symbol,segment_id,segment_hash,"
                         "first_row,row_count,first_timestamp_ms,"
                         "last_timestamp_ms FROM data_spans ORDER BY ordinal");
  if (!prepared.ok()) {
    return core::makeError(core::ErrorCode::schemaMismatch,
                           "Data Span schema is unavailable");
  }
  while (spans.step() == SQLITE_ROW) {
    if (cancellation.isCancellationRequested()) {
      return core::makeError(core::ErrorCode::cancelled,
                             "Result read was cancelled");
    }
    identity.spans.push_back({
        .segmentOrdinal =
            static_cast<std::size_t>(sqlite3_column_int64(spans.handle(), 0)),
        .symbol = textColumn(spans.handle(), 1),
        .segmentId = textColumn(spans.handle(), 2),
        .segmentHash = textColumn(spans.handle(), 3),
        .firstRow =
            static_cast<std::size_t>(sqlite3_column_int64(spans.handle(), 4)),
        .rowCount =
            static_cast<std::size_t>(sqlite3_column_int64(spans.handle(), 5)),
        .firstTimestamp =
            core::time::fromUnixMillis(sqlite3_column_int64(spans.handle(), 6)),
        .lastTimestamp =
            core::time::fromUnixMillis(sqlite3_column_int64(spans.handle(), 7)),
    });
  }
  if (cancellation.isCancellationRequested()) {
    return core::makeError(core::ErrorCode::cancelled,
                           "Result read was cancelled");
  }
  if (storedSchemaVersion == schemaFourVersion) {
    Statement tradingSession;
    prepared = tradingSession.prepare(
        *database.value(), "SELECT canonical_json FROM manual_session");
    if (!prepared.ok() || tradingSession.step() != SQLITE_ROW) {
      return core::makeError(core::ErrorCode::schemaMismatch,
                             "Simulated Trading session descriptor is missing");
    }
    auto tradingDescriptor =
        detail::parseTradingDescriptor(textColumn(tradingSession.handle(), 0));
    if (!tradingDescriptor.ok() || tradingSession.step() != SQLITE_DONE) {
      return core::makeError(core::ErrorCode::schemaMismatch,
                             "Simulated Trading session descriptor is invalid");
    }
    result.trading = std::move(tradingDescriptor).value();
    result.descriptor.trading = result.trading;
    Statement tradingRecords;
    prepared = tradingRecords.prepare(
        *database.value(),
        "SELECT sequence,record_type,timestamp_ms,canonical_json FROM "
        "manual_records ORDER BY sequence");
    if (!prepared.ok()) {
      return core::makeError(core::ErrorCode::schemaMismatch,
                             "Simulated Trading record schema is unavailable");
    }
    while (tradingRecords.step() == SQLITE_ROW) {
      if (cancellation.isCancellationRequested()) {
        return core::makeError(core::ErrorCode::cancelled,
                               "Result read was cancelled");
      }
      const auto rawSequence = sqlite3_column_int64(tradingRecords.handle(), 0);
      const auto sequence = static_cast<std::uint64_t>(rawSequence);
      const auto timestamp = core::time::fromUnixMillis(
          sqlite3_column_int64(tradingRecords.handle(), 2));
      const auto canonicalJson = textColumn(tradingRecords.handle(), 3);
      if (rawSequence < 0 || sequence != result.tradingRecords.size()) {
        return core::makeError(core::ErrorCode::schemaMismatch,
                               "Simulated Trading record sequence is invalid");
      }
      auto record =
          detail::parseTradingRecord(sequence, timestamp, canonicalJson);
      auto parsedRecord = parseCanonicalJson(canonicalJson);
      if (!record.ok()) {
        return core::makeError(core::ErrorCode::schemaMismatch,
                               "Simulated Trading record " +
                                   std::to_string(sequence) +
                                   " is invalid: " + record.error().message);
      }
      if (!parsedRecord.ok() ||
          textColumn(tradingRecords.handle(), 1) !=
              parsedRecord.value().at("recordType").get<std::string>()) {
        return core::makeError(
            core::ErrorCode::schemaMismatch,
            "Simulated Trading record type index is invalid");
      }
      result.tradingRecords.push_back(std::move(record).value());
    }
    if (result.tradingRecords.empty() ||
        !std::holds_alternative<TradingPortfolioRecord>(
            result.tradingRecords.front().payload)) {
      return core::makeError(core::ErrorCode::schemaMismatch,
                             "Simulated Trading initial checkpoint is missing");
    }
    const auto &initial =
        std::get<TradingPortfolioRecord>(result.tradingRecords.front().payload);
    if (result.tradingRecords.front().timestamp !=
            result.trading->resolvedStartTimestamp ||
        initial.sourceBarIndex != result.trading->resolvedStartBarIndex ||
        initial.cashMicrodollars !=
            result.descriptor.initialCapitalMicrodollars ||
        initial.positionShares != 0 || initial.openBasisMicrodollars != 0 ||
        initial.equityMicrodollars !=
            result.descriptor.initialCapitalMicrodollars) {
      return core::makeError(core::ErrorCode::schemaMismatch,
                             "Simulated Trading initial checkpoint is invalid");
    }
    const auto terminal =
        std::ranges::find_if(result.tradingRecords, [](const auto &record) {
          return std::holds_alternative<TradingTerminalRecord>(record.payload);
        });
    if (result.status == RunStatus::running) {
      if (terminal != result.tradingRecords.end() &&
          (std::next(terminal) != result.tradingRecords.end() ||
           terminal == result.tradingRecords.begin() ||
           !std::holds_alternative<TradingPortfolioRecord>(
               std::prev(terminal)->payload) ||
           tradingTerminalStatus(
               std::get<TradingTerminalRecord>(terminal->payload).reason) !=
               RunStatus::completed ||
           std::get<TradingTerminalRecord>(terminal->payload).finalBarIndex !=
               std::get<TradingPortfolioRecord>(std::prev(terminal)->payload)
                   .sourceBarIndex)) {
        return core::makeError(
            core::ErrorCode::schemaMismatch,
            "Running Simulated Trading terminal tail is invalid");
      }
    } else {
      if (terminal == result.tradingRecords.end() ||
          std::next(terminal) != result.tradingRecords.end() ||
          terminal == result.tradingRecords.begin() ||
          !std::holds_alternative<TradingPortfolioRecord>(
              std::prev(terminal)->payload)) {
        return core::makeError(
            core::ErrorCode::schemaMismatch,
            "Final Simulated Trading session has no terminal checkpoint");
      }
      const auto terminalReason =
          std::get<TradingTerminalRecord>(terminal->payload).reason;
      const auto expectedStatus = tradingTerminalStatus(terminalReason);
      if (result.status != expectedStatus) {
        return core::makeError(
            core::ErrorCode::schemaMismatch,
            "Simulated Trading terminal status is inconsistent");
      }
    }
  }
  auto validated = validateDescriptor(result.descriptor);
  if (!validated.ok()) {
    return core::makeError(core::ErrorCode::schemaMismatch,
                           "Persisted Run descriptor is invalid");
  }

  Statement records;
  prepared = records.prepare(
      *database.value(),
      "SELECT sequence,timestamp_ms,symbol,family,side,quantity,price,amount,"
      "cash,market_value,equity,pnl,position,text FROM canonical_records ORDER "
      "BY "
      "sequence");
  if (!prepared.ok()) {
    return core::makeError(core::ErrorCode::schemaMismatch,
                           "Canonical record schema is unavailable");
  }
  while (records.step() == SQLITE_ROW) {
    if (cancellation.isCancellationRequested()) {
      return core::makeError(core::ErrorCode::cancelled,
                             "Result read was cancelled");
    }
    result.records.push_back({
        .sequence = static_cast<std::uint64_t>(
            sqlite3_column_int64(records.handle(), 0)),
        .timestamp = core::time::fromUnixMillis(
            sqlite3_column_int64(records.handle(), 1)),
        .symbol = textColumn(records.handle(), 2),
        .family =
            static_cast<RecordFamily>(sqlite3_column_int(records.handle(), 3)),
        .side = static_cast<OrderSide>(sqlite3_column_int(records.handle(), 4)),
        .quantityShares = optionalIntegerColumn(records.handle(), 5),
        .priceNanodollars = optionalIntegerColumn(records.handle(), 6),
        .amountMicrodollars = optionalIntegerColumn(records.handle(), 7),
        .cashMicrodollars = optionalIntegerColumn(records.handle(), 8),
        .marketValueMicrodollars = optionalIntegerColumn(records.handle(), 9),
        .equityMicrodollars = optionalIntegerColumn(records.handle(), 10),
        .pnlMicrodollars = optionalIntegerColumn(records.handle(), 11),
        .positionShares = optionalIntegerColumn(records.handle(), 12),
        .text = textColumn(records.handle(), 13),
    });
  }
  if (cancellation.isCancellationRequested()) {
    return core::makeError(core::ErrorCode::cancelled,
                           "Result read was cancelled");
  }
  for (std::size_t index = 0; index < result.records.size(); ++index) {
    if (cancellation.isCancellationRequested()) {
      return core::makeError(core::ErrorCode::cancelled,
                             "Result read was cancelled");
    }
    if (result.records[index].sequence != index ||
        (index > 0 && result.records[index - 1].timestamp >
                          result.records[index].timestamp)) {
      return core::makeError(core::ErrorCode::schemaMismatch,
                             "Canonical record order is invalid");
    }
    auto recordValidation =
        validateCanonicalRecord(result.records[index], result.descriptor,
                                core::ErrorCode::schemaMismatch);
    if (!recordValidation.ok()) {
      return recordValidation.error();
    }
  }

  Statement summary;
  prepared = summary.prepare(*database.value(),
                             "SELECT final_equity,pnl FROM summary");
  if (!prepared.ok()) {
    return core::makeError(core::ErrorCode::schemaMismatch,
                           "Result summary schema is unavailable");
  }
  if (summary.step() == SQLITE_ROW) {
    result.summary.finalEquityMicrodollars =
        optionalIntegerColumn(summary.handle(), 0);
    result.summary.pnlMicrodollars = optionalIntegerColumn(summary.handle(), 1);
  }
  if (result.schemaVersion == schemaThreeVersion) {
    Statement terminalState;
    prepared = terminalState.prepare(
        *database.value(),
        "SELECT diagnostics_complete FROM schema3_terminal_state");
    if (!prepared.ok()) {
      return core::makeError(core::ErrorCode::schemaMismatch,
                             "Schema-3 terminal diagnostics state is missing");
    }
    const auto terminalStateRow = terminalState.step();
    if (result.status == RunStatus::running) {
      if (terminalStateRow != SQLITE_DONE) {
        return core::makeError(
            core::ErrorCode::schemaMismatch,
            "Running schema-3 Result has terminal diagnostics state");
      }
      result.summary.diagnosticsComplete = false;
    } else {
      if (terminalStateRow != SQLITE_ROW) {
        return core::makeError(
            core::ErrorCode::schemaMismatch,
            "Schema-3 terminal diagnostics state is missing");
      }
      const auto complete = sqlite3_column_int(terminalState.handle(), 0);
      if ((complete != 0 && complete != 1) ||
          terminalState.step() != SQLITE_DONE) {
        return core::makeError(
            core::ErrorCode::schemaMismatch,
            "Schema-3 terminal diagnostics state is invalid");
      }
      result.summary.diagnosticsComplete = complete != 0;
    }
  }
  if (cancellation.isCancellationRequested()) {
    return core::makeError(core::ErrorCode::cancelled,
                           "Result read was cancelled");
  }
  if (result.status != RunStatus::running) {
    const auto computedHash = canonicalHash(
        result.descriptor, result.records, result.status, result.terminalReason,
        result.summary, {}, result.tradingRecords);
    if (!computedHash.ok() ||
        computedHash.value() != result.canonicalResultHash) {
      return core::makeError(core::ErrorCode::schemaMismatch,
                             "Canonical Result hash is invalid");
    }
  }
  if (dataValidation == DataValidationPolicy::validateExact) {
    auto exact =
        validateDataSelection(dataRoot, identity, cancellation, selectionCache);
    if (!exact.ok()) {
      return exact.error();
    }
  }
  return result;
}

core::Result<OpenedResult> readManagedResult(
    const std::filesystem::path &path, const std::filesystem::path &dataRoot,
    const std::string &resultId, const DataValidationPolicy dataValidation,
    const core::CancellationToken &cancellation = {},
    DataSelectionValidationCache *selectionCache = nullptr) {
  auto result = readResultFile(path, dataRoot, dataValidation,
                               ResultStatusPolicy::terminalOnly, cancellation,
                               false, selectionCache);
  if (result.ok() && result.value().resultId != resultId) {
    return core::makeError(core::ErrorCode::schemaMismatch,
                           "Result identity does not match its filename");
  }
  return result;
}

bool sqliteTextEquals(const unsigned char *const value, const int valueBytes,
                      const std::string_view expected) {
  if (value == nullptr || valueBytes < 0 ||
      static_cast<std::size_t>(valueBytes) != expected.size()) {
    return false;
  }
  return std::ranges::equal(
      expected,
      std::span<const unsigned char>{value,
                                     static_cast<std::size_t>(valueBytes)},
      [](const char expectedByte, const unsigned char valueByte) {
        return static_cast<unsigned char>(expectedByte) == valueByte;
      });
}

core::Result<bool> catalogHasColumn(Database &database,
                                    const std::string_view columnName) {
  Statement columns;
  auto prepared =
      columns.prepare(database, "PRAGMA table_info(validated_artifacts)");
  if (!prepared.ok()) {
    return prepared.error();
  }
  while (true) {
    const auto step = columns.step();
    if (step == SQLITE_DONE) {
      return false;
    }
    if (step != SQLITE_ROW) {
      return database.error("Unable to inspect Result catalog schema");
    }
    if (sqliteTextEquals(sqlite3_column_text(columns.handle(), 1),
                         sqlite3_column_bytes(columns.handle(), 1),
                         columnName)) {
      return true;
    }
  }
}

struct CatalogInitializationLockRegistry final {
  std::mutex mutex;
  std::unordered_map<std::filesystem::path, std::shared_ptr<std::mutex>> locks;
};

CatalogInitializationLockRegistry &catalogInitializationLockRegistry() {
  static CatalogInitializationLockRegistry registry;
  return registry;
}

core::Result<std::shared_ptr<std::mutex>>
catalogInitializationMutexFor(const std::filesystem::path &catalogPath) {
  auto pathError = std::error_code{};
  const auto canonicalPath =
      std::filesystem::weakly_canonical(catalogPath, pathError);
  if (pathError) {
    return core::makeError(core::ErrorCode::permissionDenied,
                           "Unable to resolve Result catalog path: " +
                               pathError.message());
  }

  auto &registry = catalogInitializationLockRegistry();
  const std::scoped_lock lock{registry.mutex};
  std::erase_if(registry.locks, [](const auto &entry) {
    return entry.second.use_count() == 1;
  });
  if (const auto mutex = registry.locks.find(canonicalPath);
      mutex != registry.locks.end()) {
    return mutex->second;
  }
  auto mutex = std::make_shared<std::mutex>();
  registry.locks.emplace(canonicalPath, mutex);
  return mutex;
}

core::Result<void> initializeCatalog(const std::filesystem::path &root) {
  auto initializationMutex =
      catalogInitializationMutexFor(root / "Catalog.sqlite3");
  if (!initializationMutex.ok()) {
    return initializationMutex.error();
  }
#if defined(BTE_ENABLE_TEST_HOOKS)
  observeCatalogInitializationLockAttempt();
#endif
  const std::scoped_lock initializationLock{*initializationMutex.value()};
#if defined(BTE_ENABLE_TEST_HOOKS)
  struct CatalogInitializationObserver final {
    ~CatalogInitializationObserver() { observeCatalogInitializationFinished(); }
  } initializationObserver;
  observeCatalogInitialization();
#endif
  auto database = openDatabase(root / "Catalog.sqlite3");
  if (!database.ok()) {
    return database.error();
  }
  // SQLite's WAL shared-memory header is not safe during concurrent opens.
  auto walMode = database.value()->execute("PRAGMA journal_mode=WAL");
  if (!walMode.ok()) {
    return walMode.error();
  }
  for (const auto *const sql : {
           "PRAGMA synchronous=FULL",
           "CREATE TABLE IF NOT EXISTS results(result_id TEXT PRIMARY KEY, "
           "canonical_hash TEXT NOT NULL, status INTEGER NOT NULL, "
           "saved_utc_ms INTEGER NOT NULL)",
           "CREATE TABLE IF NOT EXISTS validated_artifacts("
           "result_id TEXT PRIMARY KEY,artifact_sha256 TEXT NOT NULL,"
           "display_name TEXT NOT NULL,canonical_hash TEXT NOT NULL,"
           "status INTEGER NOT NULL,saved_utc_ms INTEGER NOT NULL,"
           "selection_json TEXT NOT NULL,selection_sha256 TEXT NOT NULL,"
           "metadata_json TEXT NOT NULL DEFAULT '',"
           "metadata_sha256 TEXT NOT NULL DEFAULT '',"
           "entry_sha256 TEXT NOT NULL)",
       }) {
    auto executed = database.value()->execute(sql);
    if (!executed.ok()) {
      return executed.error();
    }
  }
#if defined(BTE_ENABLE_TEST_HOOKS)
  observeCatalogMigrationBeforeBegin();
#endif
  auto migrationTransaction = database.value()->execute("BEGIN IMMEDIATE");
  if (!migrationTransaction.ok()) {
    return migrationTransaction.error();
  }
  for (const auto &[columnName, alterSql] :
       {std::pair{"metadata_json", "ALTER TABLE validated_artifacts ADD "
                                   "COLUMN metadata_json TEXT NOT NULL "
                                   "DEFAULT ''"},
        std::pair{"metadata_sha256", "ALTER TABLE validated_artifacts ADD "
                                     "COLUMN metadata_sha256 TEXT NOT NULL "
                                     "DEFAULT ''"}}) {
    auto columnExists = catalogHasColumn(*database.value(), columnName);
    if (!columnExists.ok()) {
      return columnExists.error();
    }
    if (columnExists.value()) {
      continue;
    }
#if defined(BTE_ENABLE_TEST_HOOKS)
    observeCatalogMigrationCheck();
#endif
    auto altered = database.value()->execute(alterSql);
    if (!altered.ok()) {
      return altered.error();
    }
  }
  return database.value()->execute("COMMIT");
}

struct IndexedResultSummary final {
  ResultSummary summary;
  data::DataSelectionIdentity dataSelection;
};

struct SummaryIndexDigestInput final {
  std::string_view resultId;
  std::string_view artifactHash;
  std::string_view displayName;
  std::string_view canonicalHash;
  std::int64_t status{};
  std::int64_t savedUtcMillis{};
  std::string_view selectionHash;
  std::string_view metadataHash;
};

std::string validatedSummaryIndexDigest(const SummaryIndexDigestInput &input) {
  std::string bytes;
  appendFrame(bytes, 'v', "2");
  appendFrame(bytes, 'i', input.resultId);
  appendFrame(bytes, 'a', input.artifactHash);
  appendFrame(bytes, 'n', input.displayName);
  appendFrame(bytes, 'h', input.canonicalHash);
  appendInteger(bytes, 's', input.status);
  appendInteger(bytes, 't', input.savedUtcMillis);
  appendFrame(bytes, 'd', input.selectionHash);
  appendFrame(bytes, 'm', input.metadataHash);
  return core::sha256(bytes);
}

struct IndexedRunMetadata final {
  std::string strategyId;
  std::vector<std::string> universe;
  std::string timeframe;
  std::int64_t rangeStartUtcMillis = 0;
  std::int64_t rangeEndUtcMillis = 0;
};

nlohmann::json runMetadataIndexJson(const ResultSummary &summary) {
  return nlohmann::json{
      {"rangeEndUtcMillis", std::to_string(summary.runRangeEndUtcMillis)},
      {"rangeStartUtcMillis", std::to_string(summary.runRangeStartUtcMillis)},
      {"strategyId", summary.strategyId},
      {"timeframe", summary.timeframe},
      {"universe", summary.universe},
  };
}

std::optional<IndexedRunMetadata>
parseRunMetadataIndexJson(const std::string_view serialized) {
  auto parsed = parseCanonicalJson(serialized);
  if (!parsed.ok() || !parsed.value().is_object() ||
      parsed.value().size() != 5U) {
    return std::nullopt;
  }
  const auto &metadata = parsed.value();
  const auto strategy = metadata.find("strategyId");
  const auto timeframe = metadata.find("timeframe");
  const auto universe = metadata.find("universe");
  const auto rangeStart = metadata.find("rangeStartUtcMillis");
  const auto rangeEnd = metadata.find("rangeEndUtcMillis");
  if (strategy == metadata.end() || !strategy->is_string() ||
      strategy->get_ref<const std::string &>().empty() ||
      timeframe == metadata.end() || !timeframe->is_string() ||
      timeframe->get_ref<const std::string &>().empty() ||
      universe == metadata.end() || !universe->is_array() ||
      universe->empty() || rangeStart == metadata.end() ||
      !rangeStart->is_string() || rangeEnd == metadata.end() ||
      !rangeEnd->is_string()) {
    return std::nullopt;
  }

  auto symbols = std::vector<std::string>{};
  auto distinctSymbols = std::unordered_set<std::string>{};
  symbols.reserve(universe->size());
  for (const auto &symbol : *universe) {
    if (!symbol.is_string() || symbol.get_ref<const std::string &>().empty() ||
        !distinctSymbols.insert(symbol.get_ref<const std::string &>()).second) {
      return std::nullopt;
    }
    symbols.push_back(symbol.get<std::string>());
  }
  const auto startMillis = parseIndexInteger(*rangeStart);
  const auto endMillis = parseIndexInteger(*rangeEnd);
  if (!startMillis || !endMillis || *startMillis >= *endMillis) {
    return std::nullopt;
  }
  auto canonical = serializeCanonicalJson(parsed.value());
  if (!canonical.ok() || canonical.value() != serialized) {
    return std::nullopt;
  }
  return IndexedRunMetadata{
      .strategyId = strategy->get<std::string>(),
      .universe = std::move(symbols),
      .timeframe = timeframe->get<std::string>(),
      .rangeStartUtcMillis = *startMillis,
      .rangeEndUtcMillis = *endMillis,
  };
}

std::optional<IndexedResultSummary> findValidatedSummaryIndex(
    const detail::ResultCatalogSummaryIndex::EntryMap &entries,
    std::unordered_map<std::string, data::DataSelectionIdentity>
        &selectionIdentityCache,
    std::unordered_map<std::string, std::string> &selectionHashCache,
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): separate identities
    const std::string_view expectedResultId,
    const std::string_view expectedArtifactHash) {
  const auto found = entries.find(std::string{expectedResultId});
  if (found == entries.end()) {
    return std::nullopt;
  }
  const auto &entry = found->second;
  const auto expectedEntryHash =
      validatedSummaryIndexDigest({.resultId = expectedResultId,
                                   .artifactHash = entry.artifactHash,
                                   .displayName = entry.displayName,
                                   .canonicalHash = entry.canonicalHash,
                                   .status = entry.status,
                                   .savedUtcMillis = entry.savedUtcMillis,
                                   .selectionHash = entry.selectionHash,
                                   .metadataHash = entry.metadataHash});
  if (entry.artifactHash != expectedArtifactHash ||
      !validHash(entry.artifactHash) || !validHash(entry.canonicalHash) ||
      entry.status < 0 ||
      entry.status > static_cast<std::int64_t>(RunStatus::incomplete) ||
      entry.status == static_cast<std::int64_t>(RunStatus::running) ||
      (!entry.displayName.empty() && !validDisplayName(entry.displayName)) ||
      !validHash(entry.selectionHash) || !validHash(entry.metadataHash) ||
      core::sha256(entry.metadataJson) != entry.metadataHash ||
      entry.entryHash != expectedEntryHash) {
    return std::nullopt;
  }
  auto metadata = parseRunMetadataIndexJson(entry.metadataJson);
  if (!metadata.has_value()) {
    return std::nullopt;
  }
  auto selectionHash = selectionHashCache.find(entry.selectionJson);
  if (selectionHash == selectionHashCache.end()) {
    selectionHash =
        selectionHashCache
            .emplace(entry.selectionJson, core::sha256(entry.selectionJson))
            .first;
  }
  if (selectionHash->second != entry.selectionHash) {
    return std::nullopt;
  }
  auto identity = selectionIdentityCache.find(entry.selectionJson);
  if (identity == selectionIdentityCache.end()) {
    auto parsed = parseDataSelectionIndexJson(entry.selectionJson);
    if (!parsed.ok()) {
      return std::nullopt;
    }
    identity = selectionIdentityCache
                   .emplace(entry.selectionJson, std::move(parsed).value())
                   .first;
  }
  return IndexedResultSummary{
      .summary = {.resultId = std::string{expectedResultId},
                  .displayName = entry.displayName,
                  .canonicalResultHash = entry.canonicalHash,
                  .status = static_cast<RunStatus>(entry.status),
                  .savedUtcMillis = entry.savedUtcMillis,
                  .available = true,
                  .unavailableReason = {},
                  .strategyId = std::move(metadata->strategyId),
                  .universe = std::move(metadata->universe),
                  .timeframe = std::move(metadata->timeframe),
                  .runRangeStartUtcMillis = metadata->rangeStartUtcMillis,
                  .runRangeEndUtcMillis = metadata->rangeEndUtcMillis},
      .dataSelection = identity->second,
  };
}

core::Result<void>
storeValidatedSummaryIndex(detail::ResultCatalogSummaryIndex &index,
                           const ResultSummary &summary,
                           const data::DataSelectionIdentity &identity,
                           const std::string_view artifactHash) {
  const auto serializedSelection =
      serializeCanonicalJson(dataSelectionIndexJson(identity));
  if (!serializedSelection.ok()) {
    return serializedSelection.error();
  }
  const auto statusValue = static_cast<std::int64_t>(summary.status);
  const auto selectionHash = core::sha256(serializedSelection.value());
  auto serializedMetadata =
      serializeCanonicalJson(runMetadataIndexJson(summary));
  if (!serializedMetadata.ok()) {
    return serializedMetadata.error();
  }
  const auto metadataHash = core::sha256(serializedMetadata.value());
  const auto entryHash =
      validatedSummaryIndexDigest({.resultId = summary.resultId,
                                   .artifactHash = artifactHash,
                                   .displayName = summary.displayName,
                                   .canonicalHash = summary.canonicalResultHash,
                                   .status = statusValue,
                                   .savedUtcMillis = summary.savedUtcMillis,
                                   .selectionHash = selectionHash,
                                   .metadataHash = metadataHash});
  return index.replaceEntry(summary.resultId,
                            detail::CatalogSummaryIndexEntry{
                                .artifactHash = std::string{artifactHash},
                                .displayName = summary.displayName,
                                .canonicalHash = summary.canonicalResultHash,
                                .status = statusValue,
                                .savedUtcMillis = summary.savedUtcMillis,
                                .selectionJson = serializedSelection.value(),
                                .selectionHash = selectionHash,
                                .metadataJson = serializedMetadata.value(),
                                .metadataHash = metadataHash,
                                .entryHash = entryHash,
                            });
}

core::Result<void> upsertCatalog(const std::filesystem::path &root,
                                 const ResultSummary &summary) {
  auto database = openDatabase(root / "Catalog.sqlite3");
  if (!database.ok()) {
    return database.error();
  }
  Statement statement;
  auto prepared = statement.prepare(
      *database.value(), "INSERT OR REPLACE INTO results VALUES(?1,?2,?3,?4)");
  if (!prepared.ok() || !statement.text(1, summary.resultId).ok() ||
      !statement.text(2, summary.canonicalResultHash).ok() ||
      !statement.integer(3, static_cast<std::int64_t>(summary.status)).ok() ||
      !statement.integer(4, summary.savedUtcMillis).ok()) {
    return database.value()->error("Unable to bind catalog entry");
  }
  return statement.done();
}

core::Result<void> deleteCatalog(const std::filesystem::path &root,
                                 const std::string &resultId) {
  auto database = openDatabase(root / "Catalog.sqlite3");
  if (!database.ok()) {
    return database.error();
  }
  auto transaction = database.value()->execute("BEGIN IMMEDIATE");
  if (!transaction.ok()) {
    return transaction.error();
  }
  for (const auto *const sql : {
           "DELETE FROM validated_artifacts WHERE result_id=?1",
           "DELETE FROM results WHERE result_id=?1",
       }) {
    Statement statement;
    auto prepared = statement.prepare(*database.value(), sql);
    if (!prepared.ok() || !statement.text(1, resultId).ok()) {
      return database.value()->error("Unable to bind catalog deletion");
    }
    auto deleted = statement.done();
    if (!deleted.ok()) {
      return deleted.error();
    }
  }
  return database.value()->execute("COMMIT");
}

struct ResultStoreLocations final {
  std::filesystem::path root;
  std::filesystem::path dataStore;
};

core::Result<std::unique_ptr<ResultLease>>
mutationLease(const ResultStoreLocations &locations,
              const std::string &resultId) {
  const auto &root = locations.root;
  const auto &dataStore = locations.dataStore;
  const auto path = root / "Leases" / (resultId + ".sqlite3");
  if (std::filesystem::exists(path)) {
    return ResultLease::acquire(root, resultId,
                                ResultLease::Creation::existing);
  }
  // Legacy terminal artifacts may acquire operational metadata only after
  // validation. Legacy Staging never enters this compatibility path.
  for (const auto *directory : {"Drafts", "Results", "Trash"}) {
    const auto artifact = root / directory / (resultId + ".bteresult");
    if (!std::filesystem::exists(artifact)) {
      continue;
    }
    if (!std::filesystem::is_regular_file(artifact)) {
      return storageError("Result artifact is not a regular file");
    }
    auto valid = readResultFile(artifact, dataStore,
                                DataValidationPolicy::deferToCaller);
    if (!valid.ok()) {
      return valid.error();
    }
    if (valid.value().resultId != resultId) {
      return core::makeError(core::ErrorCode::schemaMismatch,
                             "Result identity does not match its filename");
    }
    return ResultLease::acquire(root, resultId,
                                ResultLease::Creation::terminal);
  }
  return core::makeError(core::ErrorCode::notFound, "Result is unavailable");
}

core::Result<void>
validateCommittedPrefix(const OpenedResult &staged,
                        const std::filesystem::path &dataStore,
                        const core::CancellationToken &cancellation) {
  auto reader = data::ReleaseSnapshotReader::openExact(
      dataStore, staged.descriptor.dataSelection, cancellation);
  if (!reader.ok()) {
    return reader.error();
  }
  auto exact =
      reader.value()->readExact(staged.descriptor.dataSelection, cancellation);
  if (!exact.ok()) {
    return exact.error();
  }
  std::size_t completedBars = 0;
  for (const auto &record : staged.records) {
    if (cancellation.isCancellationRequested()) {
      return core::makeError(core::ErrorCode::cancelled,
                             "Result recovery was cancelled");
    }
    if (completedBars >= exact.value().bars.size() ||
        record.timestamp != exact.value().bars[completedBars].timestamp ||
        record.family == RecordFamily::terminalDiagnostic) {
      return core::makeError(core::ErrorCode::schemaMismatch,
                             "Running Result does not contain a chronological "
                             "complete-bar prefix");
    }
    if (record.family == RecordFamily::portfolio) {
      ++completedBars;
    }
  }
  if (!staged.records.empty() &&
      staged.records.back().family != RecordFamily::portfolio) {
    return core::makeError(core::ErrorCode::schemaMismatch,
                           "Running Result has an incomplete trailing bar");
  }
  return {};
}

core::Result<void>
appendTradingRecoveryTail(std::vector<TradingRecord> &records) {
  const auto checkpoint =
      std::find_if(records.rbegin(), records.rend(), [](const auto &record) {
        return std::holds_alternative<TradingPortfolioRecord>(record.payload);
      });
  if (checkpoint == records.rend()) {
    return core::makeError(
        core::ErrorCode::schemaMismatch,
        "Running Simulated Trading session has no safe recovery checkpoint");
  }
  const auto portfolio = std::get<TradingPortfolioRecord>(checkpoint->payload);
  const auto timestamp = records.back().timestamp;
  if (checkpoint != records.rbegin()) {
    // Keep accepted actions pending and attach the terminal to the last
    // committed portfolio state.
    records.push_back({.sequence = records.size(),
                       .timestamp = timestamp,
                       .payload = portfolio});
  }
  records.push_back({.sequence = records.size(),
                     .timestamp = timestamp,
                     .payload = TradingTerminalRecord{
                         .reason = TradingTerminalReason::interrupted,
                         .finalBarIndex = portfolio.sourceBarIndex}});
  return {};
}

core::Result<void> insertTradingRecord(Database &database,
                                       const TradingRecord &record) {
  const auto serialized = detail::serializeTradingRecord(record);
  if (!serialized.ok()) {
    return serialized.error();
  }
  const auto parsed = parseCanonicalJson(serialized.value());
  if (!parsed.ok()) {
    return parsed.error();
  }
  Statement statement;
  const auto prepared = statement.prepare(
      database, "INSERT INTO manual_records VALUES(?1,?2,?3,?4)");
  if (!prepared.ok() ||
      !statement.integer(1, static_cast<std::int64_t>(record.sequence)).ok() ||
      !statement.text(2, parsed.value().at("recordType").get<std::string>())
           .ok() ||
      !statement.integer(3, core::time::toUnixMillis(record.timestamp)).ok() ||
      !statement.text(4, serialized.value()).ok()) {
    return database.error("Unable to bind Simulated Trading record");
  }
  return statement.done();
}

core::Result<void> interruptArtifact(const std::filesystem::path &path,
                                     const OpenedResult &staged) {
  constexpr auto reason = "Run interrupted before terminal finalization";
  FinalSummary summary;
  summary.diagnosticsComplete = staged.schemaVersion != schemaThreeVersion;
  auto tradingRecords = staged.tradingRecords;
  const bool replaceTerminal =
      !tradingRecords.empty() && std::holds_alternative<TradingTerminalRecord>(
                                     tradingRecords.back().payload);
  if (replaceTerminal) {
    tradingRecords.pop_back();
  }
  const auto persistedPrefixSize = tradingRecords.size();
  if (staged.schemaVersion == schemaFourVersion) {
    const auto tail = appendTradingRecoveryTail(tradingRecords);
    if (!tail.ok()) {
      return tail.error();
    }
  }
  const auto hash =
      canonicalHash(staged.descriptor, staged.records, RunStatus::interrupted,
                    reason, summary, {}, tradingRecords);
  if (!hash.ok()) {
    return hash.error();
  }
  auto database = openDatabase(path, false, false);
  if (!database.ok()) {
    return database.error();
  }
  auto begun = database.value()->execute("BEGIN IMMEDIATE");
  if (!begun.ok()) {
    return begun.error();
  }
  auto inserted =
      database.value()->execute("INSERT INTO summary VALUES(NULL,NULL)");
  if (!inserted.ok()) {
    return inserted.error();
  }
  if (replaceTerminal) {
    const auto removed = database.value()->execute(
        "DELETE FROM manual_request_outcomes WHERE last_sequence >= "
        "(SELECT MAX(sequence) FROM manual_records);"
        "DELETE FROM manual_records WHERE sequence = "
        "(SELECT MAX(sequence) FROM manual_records)");
    if (!removed.ok()) {
      return removed.error();
    }
  }
  for (const auto &record :
       std::span(tradingRecords).subspan(persistedPrefixSize)) {
    inserted = insertTradingRecord(*database.value(), record);
    if (!inserted.ok()) {
      (void)database.value()->execute("ROLLBACK");
      return inserted.error();
    }
  }
  if (staged.schemaVersion == schemaThreeVersion) {
    Statement terminalState;
    auto prepared = terminalState.prepare(
        *database.value(), "INSERT INTO schema3_terminal_state VALUES(?1)");
    if (!prepared.ok() || !terminalState.integer(1, 0).ok()) {
      return database.value()->error(
          "Unable to bind recovered terminal diagnostics state");
    }
    inserted = terminalState.done();
    if (!inserted.ok()) {
      return inserted.error();
    }
  }
  Statement meta;
  auto prepared = meta.prepare(
      *database.value(),
      "UPDATE result_meta SET "
      "status=?1,canonical_hash=?2,terminal_reason=?3,saved_utc_ms=?4");
  if (!prepared.ok() ||
      !meta.integer(1, static_cast<std::int64_t>(RunStatus::interrupted))
           .ok() ||
      !meta.text(2, hash.value()).ok() || !meta.text(3, reason).ok() ||
      !meta.integer(4, nowUtcMillis()).ok()) {
    return database.value()->error("Unable to bind recovered Result");
  }
  auto updated = meta.done();
  if (!updated.ok()) {
    return updated.error();
  }
  auto committed = database.value()->execute("COMMIT");
  if (!committed.ok()) {
    return committed.error();
  }
  return database.value()->execute("PRAGMA wal_checkpoint(TRUNCATE)");
}

using RecoveryOutcome = core::Result<std::optional<ResultRecoveryNotice>>;

RecoveryOutcome recoveryNotice(const std::string &resultId,
                               const ResultRecoveryReason reason,
                               const std::string &diagnostic) {
  return std::optional<ResultRecoveryNotice>{{resultId, reason, diagnostic}};
}

RecoveryOutcome noRecoveryNotice() {
  return std::optional<ResultRecoveryNotice>{};
}

struct RecoveryArtifactIdentity final {
  std::string resultId;
  bool removal = false;
  bool purging = false;
};

RecoveryArtifactIdentity
recoveryArtifactIdentity(const std::filesystem::path &path) {
  const auto filename = path.filename().string();
  std::string_view suffix{".bteresult"};
  bool removal = false;
  bool purging = false;
  if (filename.ends_with(".purging.bteresult")) {
    suffix = ".purging.bteresult";
    removal = true;
    purging = true;
  } else if (filename.ends_with(".discarding.bteresult")) {
    suffix = ".discarding.bteresult";
    removal = true;
  }
  return {.resultId = filename.substr(0, filename.size() - suffix.size()),
          .removal = removal,
          .purging = purging};
}

RecoveryOutcome validateRecoveryReferences(
    const std::filesystem::path &path, const ResultStoreLocations &locations,
    const RecoveryArtifactIdentity &artifact, const OpenedResult &staged,
    const core::CancellationToken &cancellation) {
  if (hasSiblingResultArtifact(locations.root, artifact.resultId, path)) {
    return recoveryNotice(
        artifact.resultId, ResultRecoveryReason::invalidPrefix,
        "Preserved Result staging because another artifact with the same "
        "identity already exists");
  }
  auto retention = data::SegmentRetentionStore::open(locations.dataStore);
  if (!retention.ok()) {
    return recoveryNotice(artifact.resultId,
                          ResultRecoveryReason::missingReferences,
                          retention.error().message);
  }
  const auto expected = distinctSegments(staged.descriptor);
  auto references = retention.value()->references(artifact.resultId);
  if (!references.ok()) {
    return recoveryNotice(artifact.resultId,
                          ResultRecoveryReason::missingReferences,
                          references.error().message);
  }
  const auto referencesMatch = references.value() == expected;
  if ((!artifact.removal && !referencesMatch) ||
      (artifact.removal && !references.value().empty() && !referencesMatch)) {
    return recoveryNotice(
        artifact.resultId, ResultRecoveryReason::missingReferences,
        "Preserved Result staging with missing or inconsistent data "
        "references");
  }
  auto pinned = retention.value()->acquire(artifact.resultId, expected);
  if (!pinned.ok()) {
    return recoveryNotice(artifact.resultId,
                          ResultRecoveryReason::missingReferences,
                          pinned.error().message);
  }
  auto exact = validateDataSelection(
      locations.dataStore, staged.descriptor.dataSelection, cancellation);
  if (!exact.ok()) {
    if (exact.error().code == core::ErrorCode::cancelled) {
      return exact.error();
    }
    return recoveryNotice(artifact.resultId,
                          ResultRecoveryReason::missingReferences,
                          exact.error().message);
  }
  return noRecoveryNotice();
}

RecoveryOutcome interruptRunningArtifact(
    const std::filesystem::path &path, const ResultStoreLocations &locations,
    const RecoveryArtifactIdentity &artifact, const OpenedResult &staged,
    const core::CancellationToken &cancellation) {
  if (artifact.removal || staged.status != RunStatus::running) {
    return noRecoveryNotice();
  }
  auto prefix =
      validateCommittedPrefix(staged, locations.dataStore, cancellation);
  if (!prefix.ok()) {
    if (prefix.error().code == core::ErrorCode::cancelled) {
      return prefix.error();
    }
    return recoveryNotice(artifact.resultId,
                          ResultRecoveryReason::invalidPrefix,
                          prefix.error().message);
  }
  auto interrupted = interruptArtifact(path, staged);
  if (!interrupted.ok()) {
    return recoveryNotice(artifact.resultId,
                          ResultRecoveryReason::invalidPrefix,
                          interrupted.error().message);
  }
  return noRecoveryNotice();
}

RecoveryOutcome
publishRecoveredArtifact(const std::filesystem::path &path,
                         const ResultStoreLocations &locations,
                         const RecoveryArtifactIdentity &artifact,
                         const core::CancellationToken &cancellation) {
  auto validated = readResultFile(
      path, locations.dataStore, DataValidationPolicy::validateExact,
      ResultStatusPolicy::terminalOnly, cancellation);
  if (!validated.ok()) {
    if (validated.error().code == core::ErrorCode::cancelled) {
      return validated.error();
    }
    return recoveryNotice(artifact.resultId,
                          ResultRecoveryReason::invalidPrefix,
                          validated.error().message);
  }
  const char *const destinationDirectory =
      artifact.purging ? "Trash" : "Drafts";
  auto moved = moveNoClobber(path,
                             locations.root / destinationDirectory /
                                 (artifact.resultId + ".bteresult"),
                             "Unable to recover owned Result artifact");
  if (!moved.ok()) {
    return recoveryNotice(artifact.resultId,
                          ResultRecoveryReason::invalidPrefix,
                          moved.error().message);
  }
  return noRecoveryNotice();
}

RecoveryOutcome recoverArtifact(const std::filesystem::path &path,
                                const ResultStoreLocations &locations,
                                const core::CancellationToken &cancellation) {
  const auto artifact = recoveryArtifactIdentity(path);
  const auto &resultId = artifact.resultId;
  const auto leasePath = locations.root / "Leases" / (resultId + ".sqlite3");
  if (!std::filesystem::exists(leasePath)) {
    return recoveryNotice(
        resultId, ResultRecoveryReason::legacyUnleased,
        "Preserved legacy Result staging without an ownership lease");
  }
  auto lease = ResultLease::acquire(locations.root, resultId,
                                    ResultLease::Creation::existing);
  if (!lease.ok()) {
    if (lease.error().code == core::ErrorCode::resourceBusy) {
      return noRecoveryNotice();
    }
    return recoveryNotice(resultId, ResultRecoveryReason::invalidLease,
                          lease.error().message);
  }
  auto staged = readResultFile(path, locations.dataStore,
                               DataValidationPolicy::deferToCaller,
                               ResultStatusPolicy::allowRunning, cancellation);
  if (!staged.ok()) {
    if (staged.error().code == core::ErrorCode::cancelled) {
      return staged.error();
    }
    return recoveryNotice(resultId, ResultRecoveryReason::invalidPrefix,
                          staged.error().message);
  }
  if (staged.value().resultId != resultId) {
    return recoveryNotice(
        resultId, ResultRecoveryReason::invalidPrefix,
        "Result identity does not match its staging filename");
  }
  auto references = validateRecoveryReferences(path, locations, artifact,
                                               staged.value(), cancellation);
  if (!references.ok() || references.value().has_value()) {
    return references;
  }
  auto interrupted = interruptRunningArtifact(path, locations, artifact,
                                              staged.value(), cancellation);
  if (!interrupted.ok() || interrupted.value().has_value()) {
    return interrupted;
  }
  return publishRecoveredArtifact(path, locations, artifact, cancellation);
}

RecoveryOutcome inspectOrphan(const std::filesystem::path &path,
                              const ResultStoreLocations &locations) {
  const auto resultId = path.stem().string();
  for (const auto *const directory :
       {"Staging", "Drafts", "Results", "Trash"}) {
    for (const auto *const suffix :
         {".bteresult", ".purging.bteresult", ".discarding.bteresult"}) {
      if (std::filesystem::exists(locations.root / directory /
                                  (resultId + suffix))) {
        return noRecoveryNotice();
      }
    }
  }
  auto lease = ResultLease::acquire(locations.root, resultId,
                                    ResultLease::Creation::existing);
  if (!lease.ok()) {
    if (lease.error().code == core::ErrorCode::resourceBusy) {
      return noRecoveryNotice();
    }
    return recoveryNotice(resultId, ResultRecoveryReason::invalidLease,
                          lease.error().message);
  }
  auto retention = data::SegmentRetentionStore::open(locations.dataStore);
  if (!retention.ok()) {
    return recoveryNotice(resultId, ResultRecoveryReason::missingReferences,
                          retention.error().message);
  }
  auto references = retention.value()->references(resultId);
  if (!references.ok()) {
    return recoveryNotice(resultId, ResultRecoveryReason::missingReferences,
                          references.error().message);
  }
  if (!references.value().empty()) {
    return recoveryNotice(
        resultId, ResultRecoveryReason::orphanedInitialization,
        "Preserved Result initialization references without a recoverable "
        "artifact");
  }
  return noRecoveryNotice();
}

enum class RecoveryDirectory : std::uint8_t { staging, leases };

RecoveryOutcome
inspectRecoveryEntry(const std::filesystem::path &path,
                     const RecoveryDirectory directory,
                     const ResultStoreLocations &locations,
                     const core::CancellationToken &cancellation) {
  const std::string_view extension =
      directory == RecoveryDirectory::staging ? ".bteresult" : ".sqlite3";
  if (path.extension() != extension) {
    return noRecoveryNotice();
  }
  if (directory == RecoveryDirectory::staging) {
    return recoverArtifact(path, locations, cancellation);
  }
  return inspectOrphan(path, locations);
}

core::Result<std::vector<ResultRecoveryNotice>>
scanRecoveryDirectory(const std::filesystem::path &directory,
                      const RecoveryDirectory recoveryDirectory,
                      const ResultStoreLocations &locations,
                      const core::CancellationToken &cancellation) {
  std::vector<ResultRecoveryNotice> notices;
  std::error_code errorCode;
  auto iterator = std::filesystem::directory_iterator{directory, errorCode};
  const auto end = std::filesystem::directory_iterator{};
  while (!errorCode && iterator != end) {
    if (cancellation.isCancellationRequested()) {
      return core::makeError(core::ErrorCode::cancelled,
                             "Result recovery was cancelled");
    }
    const auto path = iterator->path();
    if (iterator->is_regular_file(errorCode)) {
      auto outcome = inspectRecoveryEntry(path, recoveryDirectory, locations,
                                          cancellation);
      if (!outcome.ok()) {
        return outcome.error();
      }
      auto notice = std::move(outcome).value();
      if (notice.has_value()) {
        notices.push_back(std::move(notice).value());
      }
    }
    iterator.increment(errorCode);
  }
  if (errorCode) {
    return storageError("Unable to inspect Result recovery directory: " +
                        errorCode.message());
  }
  return notices;
}

core::Result<std::vector<ResultRecoveryNotice>>
recoverStaging(const ResultStoreLocations &locations,
               const core::CancellationToken &cancellation) {
  auto staged = scanRecoveryDirectory(locations.root / "Staging",
                                      RecoveryDirectory::staging, locations,
                                      cancellation);
  if (!staged.ok()) {
    return staged.error();
  }
  auto orphaned =
      scanRecoveryDirectory(locations.root / "Leases",
                            RecoveryDirectory::leases, locations, cancellation);
  if (!orphaned.ok()) {
    return orphaned.error();
  }
  auto notices = std::move(staged).value();
  auto orphanNotices = std::move(orphaned).value();
  for (auto &notice : orphanNotices) {
    notices.push_back(std::move(notice));
  }
  return notices;
}

} // namespace

#if defined(BTE_ENABLE_TEST_HOOKS)
namespace testing {

void failNext(const FailurePoint point) noexcept { failAfter(point, 0); }

void failAfter(const FailurePoint point,
               const std::uint32_t occurrencesToSkip) noexcept {
  configuredFailureSkips().store(occurrencesToSkip);
  configuredFailurePoint().store(point);
}

void clearFailure() {
  configuredFailurePoint().store(FailurePoint::none);
  configuredFailureSkips().store(0);
  openResultWithDataCancellationSource().store(nullptr);
  catalogFullValidationCount().store(0);
  catalogSummaryIndexHitCount().store(0);
  catalogArtifactHashMicroseconds().store(0);
  catalogSelectionCheckMicroseconds().store(0);
  recordStatementPrepareNanoseconds().store(0);
  recordBatchWriteNanoseconds().store(0);
  recordDurableCommitNanoseconds().store(0);
  const std::scoped_lock lock{forcedResultIdMutex()};
  forcedResultId().reset();
}

bool failurePending() noexcept {
  return configuredFailurePoint().load() != FailurePoint::none;
}

bool consumeCatalogIndexFailure(const FailurePoint point) noexcept {
  return consumeFailure(point);
}

void forceNextResultId(std::string resultId) {
  const std::scoped_lock lock{forcedResultIdMutex()};
  forcedResultId() = std::move(resultId);
}

void cancelNextOpenResultWithDataAfterReaderOpen(
    core::CancellationSource *source) noexcept {
  openResultWithDataCancellationSource().store(source);
}

void setCatalogMigrationBeforeBeginHook(std::function<void()> hook) {
  const std::scoped_lock lock{catalogMigrationBeforeBeginHookMutex()};
  catalogMigrationBeforeBeginHook() = std::move(hook);
}

void setCatalogInitializationLockAttemptHook(std::function<void()> hook) {
  const std::scoped_lock lock{catalogInitializationLockAttemptHookMutex()};
  catalogInitializationLockAttemptHook() = std::move(hook);
}

void setCatalogInitializationHook(std::function<void()> hook) {
  const std::scoped_lock lock{catalogInitializationHookMutex()};
  catalogInitializationHook() = std::move(hook);
}

void setCatalogInitializationFinishedHook(std::function<void()> hook) {
  const std::scoped_lock lock{catalogInitializationFinishedHookMutex()};
  catalogInitializationFinishedHook() = std::move(hook);
}

void setCatalogMigrationCheckHook(std::function<void()> hook) {
  const std::scoped_lock lock{catalogMigrationCheckHookMutex()};
  catalogMigrationCheckHook() = std::move(hook);
}

void resetCatalogSummaryIndexCounts() noexcept {
  catalogFullValidationCount().store(0);
  catalogSummaryIndexHitCount().store(0);
  catalogArtifactHashMicroseconds().store(0);
  catalogSelectionCheckMicroseconds().store(0);
}

void resetCatalogSummaryIndexTimings() noexcept {
  catalogArtifactHashMicroseconds().store(0);
  catalogSelectionCheckMicroseconds().store(0);
}

void resetRecordAppendTimings() noexcept {
  recordStatementPrepareNanoseconds().store(0);
  recordBatchWriteNanoseconds().store(0);
  recordDurableCommitNanoseconds().store(0);
}

std::uint64_t catalogFullValidationCountForTesting() noexcept {
  return catalogFullValidationCount().load();
}

std::uint64_t catalogSummaryIndexHitCountForTesting() noexcept {
  return catalogSummaryIndexHitCount().load();
}

std::uint64_t catalogArtifactHashMicrosecondsForTesting() noexcept {
  return catalogArtifactHashMicroseconds().load();
}

std::uint64_t catalogSelectionCheckMicrosecondsForTesting() noexcept {
  return catalogSelectionCheckMicroseconds().load();
}

std::uint64_t recordStatementPrepareNanosecondsForTesting() noexcept {
  return recordStatementPrepareNanoseconds().load();
}

std::uint64_t recordBatchWriteNanosecondsForTesting() noexcept {
  return recordBatchWriteNanoseconds().load();
}

std::uint64_t recordDurableCommitNanosecondsForTesting() noexcept {
  return recordDurableCommitNanoseconds().load();
}

} // namespace testing
#endif

namespace {

core::Result<void>
validateRecordBatch(const RunDescriptor &descriptor,
                    const std::vector<CanonicalRecord> &previous,
                    const std::span<const CanonicalRecord> records) {
  auto expected = previous.size();
  auto previousTimestamp = previous.empty() ? std::optional<core::Timestamp>{}
                                            : previous.back().timestamp;
  for (const auto &record : records) {
    if (record.sequence != expected || record.symbol.empty() ||
        (previousTimestamp.has_value() &&
         *previousTimestamp > record.timestamp)) {
      return core::makeError(core::ErrorCode::invalidArgument,
                             "Canonical Result records are out of order");
    }
    auto recordValidation = validateCanonicalRecord(
        record, descriptor, core::ErrorCode::invalidArgument);
    if (!recordValidation.ok()) {
      return recordValidation.error();
    }
    ++expected;
    previousTimestamp = record.timestamp;
  }
  return {};
}

core::Result<void>
insertRecordBatch(Database &database,
                  const std::span<const CanonicalRecord> records) {
  Statement statement;
  auto prepared = statement.prepare(
      database, "INSERT INTO canonical_records VALUES("
                "?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11,?12,?13,?14)");
  if (!prepared.ok()) {
    return prepared.error();
  }
#if defined(BTE_ENABLE_TEST_HOOKS)
  const auto batchWriteStarted = std::chrono::steady_clock::now();
#endif
  for (const auto &record : records) {
    if (!statement.integer(1, static_cast<std::int64_t>(record.sequence))
             .ok() ||
        !statement.integer(2, core::time::toUnixMillis(record.timestamp))
             .ok() ||
        !statement.text(3, record.symbol).ok() ||
        !statement.integer(4, static_cast<std::int64_t>(record.family)).ok() ||
        !statement.integer(5, static_cast<std::int64_t>(record.side)).ok() ||
        !statement.optionalInteger(6, record.quantityShares).ok() ||
        !statement.optionalInteger(7, record.priceNanodollars).ok() ||
        !statement.optionalInteger(8, record.amountMicrodollars).ok() ||
        !statement.optionalInteger(9, record.cashMicrodollars).ok() ||
        !statement.optionalInteger(10, record.marketValueMicrodollars).ok() ||
        !statement.optionalInteger(11, record.equityMicrodollars).ok() ||
        !statement.optionalInteger(12, record.pnlMicrodollars).ok() ||
        !statement.optionalInteger(13, record.positionShares).ok() ||
        !statement.text(14, record.text).ok()) {
      return database.error("Unable to bind canonical record");
    }
    auto inserted = statement.done();
    if (!inserted.ok()) {
      return inserted.error();
    }
    auto reset = statement.resetAndClear();
    if (!reset.ok()) {
      return reset.error();
    }
  }
#if defined(BTE_ENABLE_TEST_HOOKS)
  recordBatchWriteNanoseconds().fetch_add(static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now() - batchWriteStarted)
          .count()));
#endif
  return {};
}

} // namespace

struct ResultWriter::Impl {
  std::filesystem::path root;
  std::filesystem::path dataStore;
  std::filesystem::path stagingPath;
  std::string id;
  RunDescriptor descriptor;
  std::string researchWarning;
  std::vector<CanonicalRecord> records;
  std::vector<TradingRecord> tradingRecords;
  std::unique_ptr<ResultLease> lease;
  std::unique_ptr<Database> database;
  bool finalized = false;
};

ResultWriter::ResultWriter(ConstructionKey, std::unique_ptr<Impl> impl)
    : impl_(std::move(impl)) {}

ResultWriter::~ResultWriter() { impl_->database.reset(); }

const std::string &ResultWriter::resultId() const noexcept { return impl_->id; }

std::string_view ResultWriter::dataProfile() const noexcept {
  return impl_->descriptor.dataSelection.profile;
}

std::string_view ResultWriter::researchWarning() const noexcept {
  return impl_->researchWarning;
}

namespace {
struct TradingRequestIdentity final {
  std::string_view requestId;
  std::string_view payloadHash;
};

core::Result<bool> hasTradingRequest(Database &database,
                                     const TradingRequestIdentity &identity) {
  Statement existingRequest;
  const auto existingPrepared = existingRequest.prepare(
      database,
      "SELECT payload_hash FROM manual_request_outcomes WHERE request_id=?1");
  if (!existingPrepared.ok() ||
      !existingRequest.text(1, identity.requestId).ok()) {
    return database.error(
        "Unable to inspect Simulated Trading request outcome");
  }
  const auto existingStep = existingRequest.step();
  if (existingStep == SQLITE_ROW) {
    const auto samePayload =
        textColumn(existingRequest.handle(), 0) == identity.payloadHash;
    if (existingRequest.step() != SQLITE_DONE) {
      return core::makeError(core::ErrorCode::schemaMismatch,
                             "Simulated Trading request outcome is invalid");
    }
    if (!samePayload) {
      return core::makeError(
          core::ErrorCode::invalidArgument,
          "Simulated Trading request ID was reused with different data");
    }
    return true;
  }
  if (existingStep != SQLITE_DONE) {
    return database.error("Unable to read Simulated Trading request outcome");
  }
  return false;
}

struct TradingAppendRecords final {
  std::span<const TradingRecord> existing;
  std::span<const TradingRecord> incoming;
};

core::Result<void> validateTradingAppend(const RunDescriptor &descriptor,
                                         const TradingAppendRecords &batch) {
  const auto &[existing, records] = batch;
  auto sequence = existing.size();
  const TradingRecord *previous = existing.empty() ? nullptr : &existing.back();
  for (const auto &record : records) {
    if (record.sequence != sequence ||
        (previous != nullptr && previous->timestamp > record.timestamp)) {
      return core::makeError(core::ErrorCode::invalidArgument,
                             "Simulated Trading record sequence is invalid");
    }
    if (previous != nullptr &&
        std::holds_alternative<TradingTerminalRecord>(previous->payload)) {
      return core::makeError(core::ErrorCode::invalidArgument,
                             "Simulated Trading session is already terminal");
    }
    previous = &record;
    ++sequence;
  }
  if (!existing.empty()) {
    return {};
  }
  const auto &session = descriptor.trading;
  const auto *checkpoint =
      std::get_if<TradingPortfolioRecord>(&records.front().payload);
  if (!session.has_value() || checkpoint == nullptr ||
      checkpoint->sourceBarIndex != session->resolvedStartBarIndex ||
      records.front().timestamp != session->resolvedStartTimestamp ||
      checkpoint->cashMicrodollars != descriptor.initialCapitalMicrodollars ||
      checkpoint->equityMicrodollars != descriptor.initialCapitalMicrodollars ||
      checkpoint->positionShares != 0 ||
      checkpoint->openBasisMicrodollars != 0) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Simulated Trading initial checkpoint is invalid");
  }
  return {};
}
} // namespace

core::Result<void>
ResultWriter::appendTradingRecords(const std::string &requestId,
                                   const std::vector<TradingRecord> &records) {
  if (impl_->finalized || impl_->database == nullptr || records.empty() ||
      impl_->descriptor.schemaVersion != schemaFourVersion ||
      !impl_->descriptor.trading.has_value() || !impl_->records.empty() ||
      requestId.empty() || requestId.size() > 128U ||
      !std::ranges::all_of(requestId, [](const char character) {
        return (character >= 'a' && character <= 'z') ||
               (character >= 'A' && character <= 'Z') ||
               (character >= '0' && character <= '9') || character == '-' ||
               character == '_' || character == '.';
      })) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Simulated Trading record batch is invalid");
  }
  std::string requestPayload;
  for (const auto &record : records) {
    const auto serialized = detail::serializeTradingRecord(record);
    if (!serialized.ok()) {
      return serialized.error();
    }
    requestPayload.append(std::to_string(serialized.value().size()));
    requestPayload.push_back(':');
    requestPayload.append(serialized.value());
  }
  const auto payloadHash = core::sha256(requestPayload);
  const auto prior = hasTradingRequest(
      *impl_->database, {.requestId = requestId, .payloadHash = payloadHash});
  if (!prior.ok()) {
    return prior.error();
  }
  if (prior.value()) {
    return {};
  }
  const auto validated = validateTradingAppend(
      impl_->descriptor,
      {.existing = impl_->tradingRecords, .incoming = records});
  if (!validated.ok()) {
    return validated.error();
  }
  auto begun = impl_->database->execute("BEGIN IMMEDIATE");
  if (!begun.ok()) {
    return begun.error();
  }
  if (consumeFailure(testing::FailurePoint::recordTransaction)) {
    (void)impl_->database->execute("ROLLBACK");
    return injectedFailure("Simulated Trading record transaction");
  }
  for (const auto &record : records) {
    const auto inserted = insertTradingRecord(*impl_->database, record);
    if (!inserted.ok()) {
      (void)impl_->database->execute("ROLLBACK");
      return inserted.error();
    }
  }
  Statement outcome;
  const auto outcomePrepared = outcome.prepare(
      *impl_->database,
      "INSERT INTO manual_request_outcomes VALUES(?1,?2,?3,?4)");
  if (!outcomePrepared.ok() || !outcome.text(1, requestId).ok() ||
      !outcome.text(2, payloadHash).ok() ||
      !outcome.integer(3, static_cast<std::int64_t>(records.front().sequence))
           .ok() ||
      !outcome.integer(4, static_cast<std::int64_t>(records.back().sequence))
           .ok()) {
    (void)impl_->database->execute("ROLLBACK");
    return impl_->database->error(
        "Unable to bind Simulated Trading request outcome");
  }
  auto outcomeInserted = outcome.done();
  if (!outcomeInserted.ok()) {
    (void)impl_->database->execute("ROLLBACK");
    return outcomeInserted.error();
  }
  auto committed = impl_->database->execute("COMMIT");
  if (!committed.ok()) {
    (void)impl_->database->execute("ROLLBACK");
    return committed.error();
  }
  impl_->tradingRecords.insert(impl_->tradingRecords.end(), records.begin(),
                               records.end());
  return {};
}

core::Result<void>
ResultWriter::append(const std::vector<CanonicalRecord> &records) {
  if (impl_->finalized || impl_->database == nullptr || records.empty()) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Result record batch is invalid");
  }
  if (impl_->descriptor.schemaVersion == schemaFourVersion) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Simulated Trading uses its typed record ledger");
  }
  auto validated =
      validateRecordBatch(impl_->descriptor, impl_->records, records);
  if (!validated.ok()) {
    return validated.error();
  }
  auto begun = impl_->database->execute("BEGIN IMMEDIATE");
  if (!begun.ok()) {
    return begun.error();
  }
  if (consumeFailure(testing::FailurePoint::recordTransaction)) {
    const auto rolledBack = impl_->database->execute("ROLLBACK");
    static_cast<void>(rolledBack);
    return injectedFailure("record transaction");
  }
  auto inserted = insertRecordBatch(*impl_->database, records);
  if (!inserted.ok()) {
    (void)impl_->database->execute("ROLLBACK");
    return inserted.error();
  }
#if defined(BTE_ENABLE_TEST_HOOKS)
  const auto commitStarted = std::chrono::steady_clock::now();
#endif
  auto committed = impl_->database->execute("COMMIT");
#if defined(BTE_ENABLE_TEST_HOOKS)
  recordDurableCommitNanoseconds().fetch_add(static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now() - commitStarted)
          .count()));
#endif
  if (!committed.ok()) {
    const auto ignored = impl_->database->execute("ROLLBACK");
    static_cast<void>(ignored);
    return committed.error();
  }
  impl_->records.insert(impl_->records.end(), records.begin(), records.end());
  return {};
}

core::Result<FinalizedResult>
ResultWriter::finalizeDraft(const RunStatus status, const FinalSummary &summary,
                            const std::string &terminalReason) {
  return finalize(status, summary, terminalReason, FinalizationTarget::draft);
}

core::Result<FinalizedResult> ResultWriter::finalizeDraft(
    const RunStatus status, const FinalSummary &summary,
    const std::string &terminalReason,
    const std::span<const CanonicalRecord> terminalTail) {
  return finalize(status, summary, terminalReason, FinalizationTarget::draft,
                  terminalTail);
}

core::Result<FinalizedResult>
ResultWriter::finalizeAndPromote(const RunStatus status,
                                 const FinalSummary &summary,
                                 const std::string &terminalReason) {
  return finalize(status, summary, terminalReason,
                  FinalizationTarget::promoted);
}

core::Result<FinalizedResult>
// NOLINTNEXTLINE(readability-function-cognitive-complexity): transaction
ResultWriter::finalize(const RunStatus status, const FinalSummary &summary,
                       const std::string &terminalReason,
                       const FinalizationTarget target,
                       const std::span<const CanonicalRecord> terminalTail) {
  if (impl_->finalized || impl_->database == nullptr ||
      !validRunStatus(status) || status == RunStatus::running ||
      (status == RunStatus::completed &&
       (!summary.finalEquityMicrodollars.has_value() ||
        !summary.pnlMicrodollars.has_value())) ||
      (status != RunStatus::completed &&
       (summary.finalEquityMicrodollars.has_value() ||
        summary.pnlMicrodollars.has_value()))) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Result terminal status or summary is invalid");
  }
  if (impl_->descriptor.schemaVersion == schemaFourVersion) {
    if (!terminalTail.empty() || !impl_->records.empty() ||
        impl_->tradingRecords.empty() ||
        !std::holds_alternative<TradingTerminalRecord>(
            impl_->tradingRecords.back().payload) ||
        impl_->tradingRecords.size() < 2 ||
        !std::holds_alternative<TradingPortfolioRecord>(
            impl_->tradingRecords[impl_->tradingRecords.size() - 2].payload)) {
      return core::makeError(
          core::ErrorCode::invalidArgument,
          "Simulated Trading requires a terminal ledger record");
    }
    const auto reason =
        std::get<TradingTerminalRecord>(impl_->tradingRecords.back().payload)
            .reason;
    const auto expectedStatus = tradingTerminalStatus(reason);
    if (status != expectedStatus ||
        (status == RunStatus::completed &&
         (summary.finalEquityMicrodollars !=
              std::optional<std::int64_t>{
                  std::get<TradingPortfolioRecord>(
                      impl_->tradingRecords[impl_->tradingRecords.size() - 2]
                          .payload)
                      .equityMicrodollars} ||
          summary.pnlMicrodollars !=
              std::optional<std::int64_t>{
                  std::get<TradingPortfolioRecord>(
                      impl_->tradingRecords[impl_->tradingRecords.size() - 2]
                          .payload)
                      .totalPnlMicrodollars}))) {
      return core::makeError(
          core::ErrorCode::invalidArgument,
          "Simulated Trading terminal summary is inconsistent");
    }
  }
  auto tailValidation =
      validateRecordBatch(impl_->descriptor, impl_->records, terminalTail);
  if (!tailValidation.ok()) {
    return tailValidation.error();
  }
  const auto hash =
      canonicalHash(impl_->descriptor, impl_->records, status, terminalReason,
                    summary, terminalTail, impl_->tradingRecords);
  if (!hash.ok()) {
    return hash.error();
  }
  if (consumeFailure(testing::FailurePoint::hashFinalization)) {
    return injectedFailure("hash finalization");
  }
  auto begun = impl_->database->execute("BEGIN IMMEDIATE");
  if (!begun.ok()) {
    return begun.error();
  }
  auto tailInserted = insertRecordBatch(*impl_->database, terminalTail);
  if (!tailInserted.ok()) {
    (void)impl_->database->execute("ROLLBACK");
    return tailInserted.error();
  }
  const auto saved = nowUtcMillis();
  {
    Statement summaryStatement;
    auto prepared = summaryStatement.prepare(
        *impl_->database, "INSERT INTO summary VALUES(?1,?2)");
    if (!prepared.ok() ||
        !summaryStatement.optionalInteger(1, summary.finalEquityMicrodollars)
             .ok() ||
        !summaryStatement.optionalInteger(2, summary.pnlMicrodollars).ok()) {
      const auto ignored = impl_->database->execute("ROLLBACK");
      static_cast<void>(ignored);
      return impl_->database->error("Unable to bind Result summary");
    }
    auto written = summaryStatement.done();
    if (!written.ok()) {
      const auto ignored = impl_->database->execute("ROLLBACK");
      static_cast<void>(ignored);
      return written.error();
    }
    if (impl_->descriptor.schemaVersion == schemaThreeVersion) {
      Statement terminalState;
      prepared = terminalState.prepare(
          *impl_->database, "INSERT INTO schema3_terminal_state VALUES(?1)");
      const auto complete = summary.diagnosticsComplete ? 1 : 0;
      if (!prepared.ok() || !terminalState.integer(1, complete).ok()) {
        const auto ignored = impl_->database->execute("ROLLBACK");
        static_cast<void>(ignored);
        return impl_->database->error(
            "Unable to bind terminal diagnostics state");
      }
      written = terminalState.done();
      if (!written.ok()) {
        const auto ignored = impl_->database->execute("ROLLBACK");
        static_cast<void>(ignored);
        return written.error();
      }
    }
    Statement meta;
    prepared = meta.prepare(
        *impl_->database, "UPDATE result_meta SET status=?1,canonical_hash=?2,"
                          "terminal_reason=?3,saved_utc_ms=?4");
    if (!prepared.ok() ||
        !meta.integer(1, static_cast<std::int64_t>(status)).ok() ||
        !meta.text(2, hash.value()).ok() ||
        !meta.text(3, terminalReason).ok() || !meta.integer(4, saved).ok()) {
      const auto ignored = impl_->database->execute("ROLLBACK");
      static_cast<void>(ignored);
      return impl_->database->error("Unable to bind Result finalization");
    }
    written = meta.done();
    if (!written.ok()) {
      const auto ignored = impl_->database->execute("ROLLBACK");
      static_cast<void>(ignored);
      return written.error();
    }
  }
  auto committed = impl_->database->execute("COMMIT");
  if (!committed.ok()) {
    const auto ignored = impl_->database->execute("ROLLBACK");
    static_cast<void>(ignored);
    return committed.error();
  }
  impl_->records.insert(impl_->records.end(), terminalTail.begin(),
                        terminalTail.end());
  auto checkpointed =
      impl_->database->execute("PRAGMA wal_checkpoint(TRUNCATE)");
  if (!checkpointed.ok()) {
    return checkpointed.error();
  }
  auto closed = impl_->database->close();
  if (!closed.ok()) {
    return closed.error();
  }
  impl_->database.reset();
  if (consumeFailure(testing::FailurePoint::close)) {
    return injectedFailure("close");
  }

  auto reopened = readResultFile(impl_->stagingPath, impl_->dataStore,
                                 DataValidationPolicy::validateExact);
  if (!reopened.ok()) {
    return reopened.error();
  }
  std::vector<std::string> segmentIds;
  for (const auto &span : impl_->descriptor.dataSelection.spans) {
    segmentIds.push_back(span.segmentId);
  }
  std::ranges::sort(segmentIds);
  const auto uniqueEnd = std::ranges::unique(segmentIds).begin();
  segmentIds.erase(uniqueEnd, segmentIds.end());
  auto retention = data::SegmentRetentionStore::open(impl_->dataStore);
  if (!retention.ok()) {
    return retention.error();
  }
  auto acquired = retention.value()->acquire(impl_->id, segmentIds);
  if (!acquired.ok()) {
    return acquired.error();
  }

  const auto promoted = target == FinalizationTarget::promoted;
  const auto destination = impl_->root / (promoted ? "Results" : "Drafts") /
                           (impl_->id + ".bteresult");
  const auto rollBackCatalog = [&] {
    return deleteCatalog(impl_->root, impl_->id);
  };
  if (promoted) {
    if (consumeFailure(testing::FailurePoint::catalogVisibility)) {
      return injectedFailure("catalog visibility");
    }
    auto cataloged =
        upsertCatalog(impl_->root, {.resultId = impl_->id,
                                    .displayName = {},
                                    .canonicalResultHash = hash.value(),
                                    .status = status,
                                    .savedUtcMillis = saved,
                                    .available = true,
                                    .unavailableReason = {},
                                    .strategyId = {},
                                    .universe = {},
                                    .timeframe = {},
                                    .runRangeStartUtcMillis = 0,
                                    .runRangeEndUtcMillis = 0});
    if (!cataloged.ok()) {
      return cataloged.error();
    }
  }
  if (consumeFailure(testing::FailurePoint::promotion)) {
    if (promoted) {
      const auto ignored = rollBackCatalog();
      static_cast<void>(ignored);
    }
    return injectedFailure("promotion");
  }
  std::error_code errorCode;
  std::filesystem::create_hard_link(impl_->stagingPath, destination, errorCode);
  if (errorCode) {
    if (promoted) {
      const auto ignored = rollBackCatalog();
      static_cast<void>(ignored);
    }
    return storageError("Unable to finalize Result without clobbering: " +
                        errorCode.message());
  }
  std::filesystem::remove(impl_->stagingPath, errorCode);
  // The staging file was just read, flushed, closed, and hard-linked. Removal
  // failure is a host filesystem race; promotion injection covers rollback.
  // GCOVR_EXCL_START
  if (errorCode) {
    std::error_code ignoredFilesystemError;
    std::filesystem::remove(destination, ignoredFilesystemError);
    if (promoted) {
      const auto ignoredCatalog = rollBackCatalog();
      static_cast<void>(ignoredCatalog);
    }
    return storageError("Unable to remove finalized staging Result: " +
                        errorCode.message());
  }
  // GCOVR_EXCL_STOP
  impl_->finalized = true;
  impl_->lease.reset();
  return FinalizedResult{.resultId = impl_->id,
                         .canonicalResultHash = hash.value()};
}

ResultStore::ResultStore(ConstructionKey, std::filesystem::path root,
                         std::filesystem::path dataStore,
                         std::vector<ResultRecoveryNotice> notices)
    : root_(std::move(root)), dataStore_(std::move(dataStore)),
      recoveryNotices_(std::move(notices)) {}

const std::vector<ResultRecoveryNotice> &
ResultStore::recoveryNotices() const noexcept {
  return recoveryNotices_;
}

core::Result<std::unique_ptr<ResultStore>>
ResultStore::open(const std::filesystem::path &root,
                  const std::filesystem::path &dataStore,
                  const core::CancellationToken &cancellation) {
  if (cancellation.isCancellationRequested()) {
    return core::makeError(core::ErrorCode::cancelled,
                           "Result store open was cancelled");
  }
  if (root.empty() || dataStore.empty()) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Result and Data store paths are required");
  }
  try {
    for (const auto *const name :
         {"Staging", "Drafts", "Results", "Trash", "Quarantine", "Leases"}) {
      std::filesystem::create_directories(root / name);
    }
  } catch (const std::filesystem::filesystem_error &error) {
    return core::makeError(core::ErrorCode::permissionDenied,
                           "Unable to create Result store: " +
                               std::string{error.what()});
  }
  auto initialized = initializeCatalog(root);
  if (!initialized.ok()) {
    return initialized.error();
  }
  const ResultStoreLocations locations{root, dataStore};
  auto recovered = recoverStaging(locations, cancellation);
  if (!recovered.ok()) {
    return recovered.error();
  }
  return std::make_unique<ResultStore>(ConstructionKey{}, root, dataStore,
                                       std::move(recovered).value());
}

core::Result<std::unique_ptr<ResultWriter>>
ResultStore::begin(const RunDescriptor &descriptor) const {
  auto validated = validateDescriptor(descriptor);
  if (!validated.ok()) {
    return validated.error();
  }
  auto reader = data::ReleaseSnapshotReader::openExact(
      dataStore_, descriptor.dataSelection);
  if (!reader.ok()) {
    return reader.error();
  }
  const auto researchWarning = reader.value()->researchWarning();
  for (int attempt = 0; attempt < 8; ++attempt) {
    const auto resultId = allocateResultId();
    const auto stagingPath = root_ / "Staging" / (resultId + ".bteresult");
    if (hasResultArtifact(root_, resultId)) {
      continue;
    }
    auto lease =
        ResultLease::acquire(root_, resultId, ResultLease::Creation::fresh);
    if (!lease.ok()) {
      if (lease.error().code == core::ErrorCode::resourceBusy) {
        continue;
      }
      return lease.error();
    }
    auto retention = data::SegmentRetentionStore::open(dataStore_);
    if (!retention.ok()) {
      return retention.error();
    }
    auto pinned =
        retention.value()->acquire(resultId, distinctSegments(descriptor));
    if (!pinned.ok()) {
      return pinned.error();
    }
    auto revalidated =
        validateDataSelection(dataStore_, descriptor.dataSelection);
    if (!revalidated.ok()) {
      return revalidated.error();
    }
    auto database = openDatabase(stagingPath);
    if (!database.ok()) {
      return database.error();
    }
    if (consumeFailure(testing::FailurePoint::schemaCreation)) {
      return injectedFailure("schema creation");
    }
    auto schema = createResultSchema(*database.value(), descriptor, resultId);
    if (!schema.ok()) {
      return schema.error();
    }
    auto impl = std::make_unique<ResultWriter::Impl>();
    impl->root = root_;
    impl->dataStore = dataStore_;
    impl->stagingPath = stagingPath;
    impl->id = resultId;
    impl->descriptor = descriptor;
    impl->researchWarning = researchWarning;
    impl->lease = std::move(lease).value();
    impl->database = std::move(database).value();
    return std::make_unique<ResultWriter>(ResultWriter::ConstructionKey{},
                                          std::move(impl));
  }
  return storageError("Unable to allocate a unique Result ID");
}

core::Result<void> ResultStore::validateSelectedBars(
    const data::DataSelectionIdentity &identity,
    const std::vector<data::SnapshotBar> &bars,
    const core::CancellationToken &cancellation) const {
  auto reader = data::ReleaseSnapshotReader::openExact(dataStore_, identity,
                                                       cancellation);
  // Snapshot open/read errors are covered by Data contract tests and begin /
  // Replay integration tests; this validation seam preserves those errors.
  // GCOVR_EXCL_START
  if (!reader.ok()) {
    return reader.error();
  }
  auto exact = reader.value()->readExact(identity, cancellation);
  if (!exact.ok()) {
    return exact.error();
  }
  // GCOVR_EXCL_STOP
  if (exact.value().bars != bars) {
    return core::makeError(
        core::ErrorCode::invalidArgument,
        "Backtest bars do not match the immutable Data Selection");
  }
  return {};
}

namespace {

struct ArtifactLocations final {
  std::filesystem::path directory;
  std::filesystem::path resultRoot;
  std::filesystem::path dataStore;
};

ResultSummary unavailableSummary(const std::string &resultId,
                                 const std::string &reason) {
  return ResultSummary{.resultId = resultId,
                       .displayName = {},
                       .canonicalResultHash = {},
                       .status = RunStatus::incomplete,
                       .savedUtcMillis = 0,
                       .available = false,
                       .unavailableReason = reason,
                       .strategyId = {},
                       .universe = {},
                       .timeframe = {},
                       .runRangeStartUtcMillis = 0,
                       .runRangeEndUtcMillis = 0};
}

class ArtifactSummaryLoader final {
public:
  ArtifactSummaryLoader(ArtifactLocations locations, std::string description,
                        core::CancellationToken cancellation)
      : locations_{std::move(locations)}, description_{std::move(description)},
        cancellation_{std::move(cancellation)} {
    auto opened = detail::ResultCatalogSummaryIndex::open(
        locations_.resultRoot / "Catalog.sqlite3");
    if (!opened.ok()) {
      return;
    }
    summaryIndex_ = std::move(opened).value();
    indexedEntries_ = summaryIndex_->readEntries();
    std::erase_if(indexedEntries_, [](const auto &entry) {
      return !validResultId(entry.first);
    });
  }

  core::Result<ResultSummary> load(const std::filesystem::path &path,
                                   const std::string &resultId) {
    auto artifactHash = hashArtifactFile(path, cancellation_);
    if (!artifactHash.ok() &&
        artifactHash.error().code == core::ErrorCode::cancelled) {
      return artifactHash.error();
    }
    if (summaryIndex_ != nullptr && artifactHash.ok()) {
      auto indexed = loadIndexedSummary(resultId, artifactHash.value());
      if (!indexed.ok()) {
        return indexed.error();
      }
      auto indexedSummary = std::move(indexed).value();
      if (indexedSummary.has_value()) {
        return core::Result<ResultSummary>{std::move(indexedSummary.value())};
      }
    }
    return loadFullyValidatedSummary(path, resultId, artifactHash);
  }

private:
  core::Result<std::optional<ResultSummary>>
  loadIndexedSummary(const std::string &resultId,
                     const std::string &artifactHash) {
    auto indexed =
        findValidatedSummaryIndex(indexedEntries_, selectionIdentityCache_,
                                  selectionHashCache_, resultId, artifactHash);
    if (!indexed.has_value()) {
      return std::optional<ResultSummary>{};
    }
#if defined(BTE_ENABLE_TEST_HOOKS)
    const auto selectionStarted = std::chrono::steady_clock::now();
#endif
    auto exact =
        validateDataSelection(locations_.dataStore, indexed->dataSelection,
                              cancellation_, &selectionCache_);
#if defined(BTE_ENABLE_TEST_HOOKS)
    catalogSelectionCheckMicroseconds().fetch_add(static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - selectionStarted)
            .count()));
#endif
    if (!exact.ok()) {
      if (cancellation_.isCancellationRequested()) {
        return core::makeError(core::ErrorCode::cancelled,
                               description_ + " load was cancelled");
      }
      auto unavailable = unavailableSummary(resultId, exact.error().message);
      unavailable.strategyId = indexed->summary.strategyId;
      return std::optional<ResultSummary>{std::move(unavailable)};
    }
#if defined(BTE_ENABLE_TEST_HOOKS)
    catalogSummaryIndexHitCount().fetch_add(1);
#endif
    return std::optional<ResultSummary>{std::move(indexed->summary)};
  }

  core::Result<ResultSummary>
  loadFullyValidatedSummary(const std::filesystem::path &path,
                            const std::string &resultId,
                            const core::Result<std::string> &artifactHash) {
#if defined(BTE_ENABLE_TEST_HOOKS)
    catalogFullValidationCount().fetch_add(1);
#endif
    auto opened = readManagedResult(path, locations_.dataStore, resultId,
                                    DataValidationPolicy::validateExact,
                                    cancellation_, &selectionCache_);
    if (!opened.ok()) {
      if (cancellation_.isCancellationRequested()) {
        return core::makeError(core::ErrorCode::cancelled,
                               description_ + " load was cancelled");
      }
      auto unavailable = unavailableSummary(resultId, opened.error().message);
      auto artifact =
          readManagedResult(path, locations_.dataStore, resultId,
                            DataValidationPolicy::deferToCaller, cancellation_);
      if (cancellation_.isCancellationRequested()) {
        return core::makeError(core::ErrorCode::cancelled,
                               description_ + " load was cancelled");
      }
      if (artifact.ok()) {
        unavailable.strategyId = artifact.value().descriptor.strategyId;
      }
      return unavailable;
    }
    auto summary = ResultSummary{
        .resultId = resultId,
        .displayName = opened.value().displayName,
        .canonicalResultHash = opened.value().canonicalResultHash,
        .status = opened.value().status,
        .savedUtcMillis = opened.value().savedUtcMillis,
        .available = true,
        .unavailableReason = {},
        .strategyId = opened.value().descriptor.strategyId,
        .universe = opened.value().descriptor.universe,
        .timeframe = opened.value().descriptor.provenance.timeframe.empty()
                         ? opened.value().descriptor.dataSelection.timeframe
                         : opened.value().descriptor.provenance.timeframe,
        .runRangeStartUtcMillis =
            core::time::toUnixMillis(opened.value().descriptor.range.start),
        .runRangeEndUtcMillis =
            core::time::toUnixMillis(opened.value().descriptor.range.end),
    };
    updateSummaryIndex(path, summary, opened.value(), artifactHash);
    return summary;
  }

  void updateSummaryIndex(const std::filesystem::path &path,
                          const ResultSummary &summary,
                          const OpenedResult &opened,
                          const core::Result<std::string> &artifactHash) {
    if (summaryIndex_ == nullptr) {
      return;
    }
    auto hashAfterValidation = hashArtifactFile(path, cancellation_);
    if (!hashAfterValidation.ok() || !artifactHash.ok() ||
        hashAfterValidation.value() != artifactHash.value()) {
      return;
    }
    const auto ignored = storeValidatedSummaryIndex(
        *summaryIndex_, summary, opened.descriptor.dataSelection,
        hashAfterValidation.value());
    static_cast<void>(ignored);
  }

  ArtifactLocations locations_;
  std::string description_;
  core::CancellationToken cancellation_;
  DataSelectionValidationCache selectionCache_;
  std::unordered_map<std::string, data::DataSelectionIdentity>
      selectionIdentityCache_;
  std::unordered_map<std::string, std::string> selectionHashCache_;
  std::unique_ptr<detail::ResultCatalogSummaryIndex> summaryIndex_;
  detail::ResultCatalogSummaryIndex::EntryMap indexedEntries_;
};

core::Result<std::vector<ResultSummary>>
listArtifacts(const ArtifactLocations &locations,
              const std::string &description,
              const core::CancellationToken &cancellation) {
  if (cancellation.isCancellationRequested()) {
    return core::makeError(core::ErrorCode::cancelled,
                           description + " load was cancelled");
  }
  std::vector<ResultSummary> summaries;
  auto loader = ArtifactSummaryLoader{locations, description, cancellation};
  std::error_code errorCode;
  auto entries =
      std::filesystem::directory_iterator(locations.directory, errorCode);
  if (errorCode) {
    return storageError("Unable to inspect " + description + ": " +
                        errorCode.message());
  }
  const auto end = std::filesystem::directory_iterator{};
  for (; entries != end; entries.increment(errorCode)) {
    if (errorCode) {
      return storageError("Unable to inspect " + description + ": " +
                          errorCode.message());
    }
    const auto &entry = *entries;
    if (cancellation.isCancellationRequested()) {
      return core::makeError(core::ErrorCode::cancelled,
                             description + " load was cancelled");
    }
    const auto status = entry.symlink_status(errorCode);
    if (errorCode) {
      errorCode.clear();
      continue;
    }
    if (!std::filesystem::is_regular_file(status) ||
        entry.path().extension() != ".bteresult") {
      continue;
    }
    const auto resultId = entry.path().stem().string();
    auto summary = loader.load(entry.path(), resultId);
    if (!summary.ok()) {
      return summary.error();
    }
    summaries.push_back(std::move(summary).value());
  }
  if (errorCode) {
    return storageError("Unable to inspect " + description + ": " +
                        errorCode.message());
  }
  if (cancellation.isCancellationRequested()) {
    return core::makeError(core::ErrorCode::cancelled,
                           description + " load was cancelled");
  }
  std::ranges::sort(summaries, [](const auto &left, const auto &right) {
    if (left.savedUtcMillis != right.savedUtcMillis) {
      return left.savedUtcMillis > right.savedUtcMillis;
    }
    return left.resultId < right.resultId;
  });
  return summaries;
}

} // namespace

core::Result<std::vector<ResultSummary>>
ResultStore::list(const core::CancellationToken &cancellation) const {
  return listArtifacts({.directory = root_ / "Results",
                        .resultRoot = root_,
                        .dataStore = dataStore_},
                       "Result catalog", cancellation);
} // GCOVR_EXCL_LINE: the compiler emits no executable instruction here.

core::Result<std::vector<ResultSummary>>
ResultStore::listDrafts(const core::CancellationToken &cancellation) const {
  return listArtifacts({.directory = root_ / "Drafts",
                        .resultRoot = root_,
                        .dataStore = dataStore_},
                       "Result drafts", cancellation);
} // GCOVR_EXCL_LINE: the compiler emits no executable instruction here.

core::Result<std::vector<ResultSummary>>
ResultStore::listTrash(const core::CancellationToken &cancellation) const {
  return listArtifacts({.directory = root_ / "Trash",
                        .resultRoot = root_,
                        .dataStore = dataStore_},
                       "Result Trash", cancellation);
} // GCOVR_EXCL_LINE: the compiler emits no executable instruction here.

core::Result<OpenedResult>
ResultStore::openResult(const std::string &resultId,
                        const core::CancellationToken &cancellation) const {
  auto path = existingResultPath(root_, resultId);
  if (!path.ok()) {
    return path.error();
  }
  return readManagedResult(path.value(), dataStore_, resultId,
                           DataValidationPolicy::validateExact, cancellation);
}

core::Result<OpenedResultWithData> ResultStore::openResultWithData(
    const std::string &resultId,
    const core::CancellationToken &cancellation) const {
  auto path = existingResultPath(root_, resultId);
  if (!path.ok()) {
    return path.error();
  }
  // The exact snapshot is read immediately below; defer its validation here
  // to avoid opening and decoding the same immutable segments twice.
  auto result =
      readManagedResult(path.value(), dataStore_, resultId,
                        DataValidationPolicy::deferToCaller, cancellation);
  if (!result.ok()) {
    return result.error();
  }
  auto reader = data::ReleaseSnapshotReader::openExact(
      dataStore_, result.value().descriptor.dataSelection, cancellation);
  if (!reader.ok()) {
    return reader.error();
  }
#if defined(BTE_ENABLE_TEST_HOOKS)
  if (const auto source =
          openResultWithDataCancellationSource().exchange(nullptr);
      source != nullptr) {
    source->requestCancellation();
  }
#endif
  auto selection = reader.value()->readExact(
      result.value().descriptor.dataSelection, cancellation);
  if (!selection.ok()) {
    return selection.error();
  }
  return OpenedResultWithData{.result = std::move(result).value(),
                              .selection = std::move(selection).value()};
}

core::Result<OpenedResultWithData> ResultStore::openDraftWithData(
    const std::string &resultId,
    const core::CancellationToken &cancellation) const {
  if (!validResultId(resultId)) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Draft Result ID is invalid");
  }
  const auto path = root_ / "Drafts" / (resultId + ".bteresult");
  std::error_code error;
  if (!std::filesystem::is_regular_file(path, error) || error) {
    return core::makeError(core::ErrorCode::notFound,
                           "Result draft is unavailable");
  }
  auto result =
      readManagedResult(path, dataStore_, resultId,
                        DataValidationPolicy::deferToCaller, cancellation);
  if (!result.ok()) {
    return result.error();
  }
  auto reader = data::ReleaseSnapshotReader::openExact(
      dataStore_, result.value().descriptor.dataSelection, cancellation);
  if (!reader.ok()) {
    return reader.error();
  }
  auto selection = reader.value()->readExact(
      result.value().descriptor.dataSelection, cancellation);
  if (!selection.ok()) {
    return selection.error();
  }
  return OpenedResultWithData{.result = std::move(result).value(),
                              .selection = std::move(selection).value()};
}

core::Result<FinalizedResult>
ResultStore::publishDraft(const std::string &resultId,
                          const std::string &displayName) const {
  if (!validResultId(resultId)) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Result ID is invalid");
  }
  if (!displayName.empty() && !validDisplayName(displayName)) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Result name must be 1–160 bytes without leading, "
                           "trailing, or control characters");
  }
  auto lease = mutationLease({root_, dataStore_}, resultId);
  if (!lease.ok()) {
    return lease.error();
  }

  const auto filename = resultId + ".bteresult";
  const auto resultPath = root_ / "Results" / filename;
  if (std::filesystem::exists(resultPath)) {
    auto opened = readManagedResult(resultPath, dataStore_, resultId,
                                    DataValidationPolicy::validateExact);
    if (!opened.ok()) {
      return opened.error();
    }
    return FinalizedResult{
        .resultId = resultId,
        .canonicalResultHash = opened.value().canonicalResultHash,
    };
  }

  const auto draftPath = root_ / "Drafts" / filename;
  if (!std::filesystem::exists(draftPath)) {
    return core::makeError(core::ErrorCode::notFound,
                           "Result draft is unavailable");
  }
  auto opened = readManagedResult(draftPath, dataStore_, resultId,
                                  DataValidationPolicy::validateExact);
  if (!opened.ok()) {
    return opened.error();
  }
  if (!displayName.empty()) {
    auto named = writeDisplayName(draftPath, displayName);
    if (!named.ok()) {
      return named.error();
    }
  }
  const auto summary = ResultSummary{
      .resultId = resultId,
      .displayName =
          displayName.empty() ? opened.value().displayName : displayName,
      .canonicalResultHash = opened.value().canonicalResultHash,
      .status = opened.value().status,
      .savedUtcMillis = opened.value().savedUtcMillis,
      .available = true,
      .unavailableReason = {},
      .strategyId = {},
      .universe = {},
      .timeframe = {},
      .runRangeStartUtcMillis = 0,
      .runRangeEndUtcMillis = 0,
  };
  if (consumeFailure(testing::FailurePoint::catalogVisibility)) {
    return injectedFailure("catalog visibility");
  }
  auto cataloged = upsertCatalog(root_, summary);
  if (!cataloged.ok()) {
    return cataloged.error();
  }
  const auto rollBackCatalog = [&] { return deleteCatalog(root_, resultId); };
  if (consumeFailure(testing::FailurePoint::promotion)) {
    const auto ignored = rollBackCatalog();
    static_cast<void>(ignored);
    return injectedFailure("promotion");
  }
  auto promoted =
      consumeFailure(testing::FailurePoint::draftPromotionMove)
          ? core::Result<void>{injectedFailure("draft promotion move")}
          : moveNoClobber(draftPath, resultPath,
                          "Unable to publish Result draft");
  if (!promoted.ok()) {
    const auto ignored = rollBackCatalog();
    static_cast<void>(ignored);
    return promoted.error();
  }
  return FinalizedResult{
      .resultId = resultId,
      .canonicalResultHash = opened.value().canonicalResultHash,
  };
}

core::Result<void>
ResultStore::renameResult(const std::string &resultId,
                          const std::string &displayName) const {
  if (!validResultId(resultId) || !validDisplayName(displayName)) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Result ID or name is invalid");
  }
  auto lease = mutationLease({root_, dataStore_}, resultId);
  if (!lease.ok()) {
    return lease.error();
  }

  const auto path = root_ / "Results" / (resultId + ".bteresult");
  if (!std::filesystem::exists(path)) {
    return core::makeError(core::ErrorCode::notFound, "Result is unavailable");
  }
  auto opened = readManagedResult(path, dataStore_, resultId,
                                  DataValidationPolicy::validateExact);
  if (!opened.ok()) {
    return opened.error();
  }
  return writeDisplayName(path, displayName);
}

core::Result<void>
ResultStore::discardDraft(const std::string &resultId) const {
  if (!validResultId(resultId)) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Result ID is invalid");
  }
  auto lease = mutationLease({root_, dataStore_}, resultId);
  if (!lease.ok()) {
    return lease.error();
  }

  const auto draftPath = root_ / "Drafts" / (resultId + ".bteresult");
  if (!std::filesystem::exists(draftPath)) {
    return core::makeError(core::ErrorCode::notFound,
                           "Result draft is unavailable");
  }
  auto opened = readManagedResult(draftPath, dataStore_, resultId,
                                  DataValidationPolicy::deferToCaller);
  if (!opened.ok()) {
    return opened.error();
  }
  std::vector<std::string> segmentIds;
  segmentIds.reserve(opened.value().descriptor.dataSelection.spans.size());
  for (const auto &span : opened.value().descriptor.dataSelection.spans) {
    segmentIds.push_back(span.segmentId);
  }
  std::ranges::sort(segmentIds);
  const auto duplicates = std::ranges::unique(segmentIds);
  segmentIds.erase(duplicates.begin(), duplicates.end());

  const auto discardingPath =
      root_ / "Staging" / (resultId + ".discarding.bteresult");
  auto staged = moveNoClobber(draftPath, discardingPath,
                              "Unable to stage Result draft discard");
  if (!staged.ok()) {
    return staged.error();
  }
  const auto restoreDraft = [&] {
    return moveNoClobber(discardingPath, draftPath,
                         "Unable to roll back Result draft discard");
  };
  auto retention = data::SegmentRetentionStore::open(dataStore_);
  if (!retention.ok()) {
    const auto restored = restoreDraft();
    return restored.ok() ? retention.error() : restored.error();
  }
  auto released = retention.value()->release(resultId);
  if (!released.ok()) {
    const auto restored = restoreDraft();
    return restored.ok() ? released.error() : restored.error();
  }
  std::error_code errorCode;
  if (consumeFailure(testing::FailurePoint::draftDiscardRemoval)) {
    errorCode = std::make_error_code(std::errc::io_error);
  } else {
    std::filesystem::remove(discardingPath, errorCode);
  }
  if (errorCode) {
    auto reacquired = retention.value()->acquire(resultId, segmentIds);
    auto restored = restoreDraft();
    if (!reacquired.ok()) {
      return reacquired.error();
    }
    if (!restored.ok()) {
      return restored.error();
    }
    return storageError("Unable to discard Result draft: " +
                        errorCode.message());
  }
  return {};
}

core::Result<void> ResultStore::moveToTrash(const std::string &resultId) const {
  if (!validResultId(resultId)) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Result ID is invalid");
  }
  auto lease = mutationLease({root_, dataStore_}, resultId);
  if (!lease.ok()) {
    return lease.error();
  }

  const auto source = root_ / "Results" / (resultId + ".bteresult");
  auto opened = readManagedResult(source, dataStore_, resultId,
                                  DataValidationPolicy::deferToCaller);
  if (!opened.ok()) {
    return opened.error();
  }
  auto moved =
      moveNoClobber(source, root_ / "Trash" / (resultId + ".bteresult"),
                    "Unable to move Result to Trash");
  if (!moved.ok()) {
    return moved.error();
  }
  return deleteCatalog(root_, resultId);
}

core::Result<void> ResultStore::restore(const std::string &resultId) const {
  if (!validResultId(resultId)) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Result ID is invalid");
  }
  auto lease = mutationLease({root_, dataStore_}, resultId);
  if (!lease.ok()) {
    return lease.error();
  }

  const auto source = root_ / "Trash" / (resultId + ".bteresult");
  auto opened = readManagedResult(source, dataStore_, resultId,
                                  DataValidationPolicy::validateExact);
  if (!opened.ok()) {
    return opened.error();
  }
  const auto destination = root_ / "Results" / (resultId + ".bteresult");
  auto moved = moveNoClobber(source, destination, "Unable to restore Result");
  if (!moved.ok()) {
    return moved.error();
  }
  return upsertCatalog(
      root_, {.resultId = resultId,
              .displayName = opened.value().displayName,
              .canonicalResultHash = opened.value().canonicalResultHash,
              .status = opened.value().status,
              .savedUtcMillis = nowUtcMillis(),
              .available = true,
              .unavailableReason = {},
              .strategyId = {},
              .universe = {},
              .timeframe = {},
              .runRangeStartUtcMillis = 0,
              .runRangeEndUtcMillis = 0});
}

core::Result<void> ResultStore::purge(const std::string &resultId) const {
  if (!validResultId(resultId)) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Result ID is invalid");
  }
  auto lease = mutationLease({root_, dataStore_}, resultId);
  if (!lease.ok()) {
    return lease.error();
  }

  const auto path = root_ / "Trash" / (resultId + ".bteresult");
  if (!std::filesystem::exists(path)) {
    return core::makeError(core::ErrorCode::notFound,
                           "Trashed Result is unavailable");
  }
  if (!std::filesystem::is_regular_file(path)) {
    return storageError("Unable to purge Result: artifact is not a file");
  }
  auto opened = readManagedResult(path, dataStore_, resultId,
                                  DataValidationPolicy::deferToCaller);
  // Corrupt Result read failures are covered by open/import contract tests;
  // purge deliberately forwards the same structured error. GCOVR_EXCL_START
  if (!opened.ok()) {
    return opened.error();
  }
  // GCOVR_EXCL_STOP
  std::vector<std::string> segmentIds;
  segmentIds.reserve(opened.value().descriptor.dataSelection.spans.size());
  for (const auto &span : opened.value().descriptor.dataSelection.spans) {
    segmentIds.push_back(span.segmentId);
  }
  std::ranges::sort(segmentIds);
  const auto duplicateSegmentIds = std::ranges::unique(segmentIds);
  segmentIds.erase(duplicateSegmentIds.begin(), duplicateSegmentIds.end());

  const auto purgingPath =
      root_ / "Staging" / (resultId + ".purging.bteresult");
  auto staged =
      moveNoClobber(path, purgingPath, "Unable to stage Result purge");
  // move/collision behavior is covered by lifecycle contract tests; this seam
  // forwards the same no-clobber failure. GCOVR_EXCL_START
  if (!staged.ok()) {
    return staged.error();
  }
  // GCOVR_EXCL_STOP
  const auto restoreResult = [&] {
    return moveNoClobber(purgingPath, path, "Unable to roll back Result purge");
  };
  auto retention = data::SegmentRetentionStore::open(dataStore_);
  if (!retention.ok()) {
    auto restored = restoreResult();
    // restoreResult can fail only after another actor mutates the just-vacated
    // Trash destination. GCOVR_EXCL_START
    if (!restored.ok()) {
      return restored.error();
    }
    // GCOVR_EXCL_STOP
    return retention.error();
  }
  auto released = retention.value()->release(resultId);
  // Release failures are fault-injected in SegmentRetention and the public
  // purge rollback is verified above; preserve the underlying error.
  // GCOVR_EXCL_START
  if (!released.ok()) {
    auto restored = restoreResult();
    // The same external mutation race applies to this rollback path.
    // GCOVR_EXCL_START
    if (!restored.ok()) {
      return restored.error();
    }
    // GCOVR_EXCL_STOP
    return released.error();
  }
  // GCOVR_EXCL_STOP
  std::error_code errorCode;
  std::filesystem::remove(purgingPath, errorCode);
  // purgingPath is a validated regular file owned by this operation. Failure
  // after release requires an external filesystem race; retention reacquire
  // and restore are defensive rollback. GCOVR_EXCL_START
  if (errorCode) {
    auto reacquired = retention.value()->acquire(resultId, segmentIds);
    auto restored = restoreResult();
    if (!reacquired.ok()) {
      return reacquired.error();
    }
    if (!restored.ok()) {
      return restored.error();
    }
    return storageError("Unable to purge Result: " + errorCode.message());
  }
  // GCOVR_EXCL_STOP
  return deleteCatalog(root_, resultId);
}

core::Result<FinalizedResult>
// NOLINTNEXTLINE(readability-function-cognitive-complexity): transaction
ResultStore::importResult(const std::filesystem::path &source) const {
  if (source.empty() || !std::filesystem::is_regular_file(source)) {
    return core::makeError(core::ErrorCode::notFound,
                           "Imported Result source is unavailable");
  }
  auto sourceResult =
      readResultFile(source, dataStore_, DataValidationPolicy::validateExact,
                     ResultStatusPolicy::terminalOnly, {}, true);
  if (!sourceResult.ok()) {
    return sourceResult.error();
  }

  std::string importedId;
  std::filesystem::path stagingPath;
  std::unique_ptr<ResultLease> lease;
  for (int attempt = 0; attempt < 8; ++attempt) {
    const auto candidate = allocateResultId();
    if (hasResultArtifact(root_, candidate)) {
      continue;
    }
    auto acquiredLease =
        ResultLease::acquire(root_, candidate, ResultLease::Creation::fresh);
    if (!acquiredLease.ok()) {
      if (acquiredLease.error().code == core::ErrorCode::resourceBusy) {
        continue;
      }
      return acquiredLease.error();
    }
    lease = std::move(acquiredLease).value();
    importedId = candidate;
    stagingPath = root_ / "Staging" / (candidate + ".bteresult");
    break;
  }
  if (importedId.empty()) {
    return storageError("Unable to allocate a unique imported Result ID");
  }
  auto retention = data::SegmentRetentionStore::open(dataStore_);
  if (!retention.ok()) {
    return retention.error();
  }
  auto pinned = retention.value()->acquire(
      importedId, distinctSegments(sourceResult.value().descriptor));
  if (!pinned.ok()) {
    return pinned.error();
  }
  auto exact = validateDataSelection(
      dataStore_, sourceResult.value().descriptor.dataSelection);
  if (!exact.ok()) {
    return exact.error();
  }
  std::error_code copyError;
  if (!std::filesystem::copy_file(source, stagingPath,
                                  std::filesystem::copy_options::none,
                                  copyError)) {
    return storageError("Unable to stage imported Result: " +
                        copyError.message());
  }

  auto database = openDatabase(stagingPath, false, false);
  if (!database.ok()) {
    return database.error();
  }
  auto databaseOwner = std::move(database).value();
  const auto saved = nowUtcMillis();
  {
    Statement metadata;
    auto prepared = metadata.prepare(
        *databaseOwner, "UPDATE result_meta SET "
                        "result_id=?1,created_utc_ms=?2,saved_utc_ms=?2");
    if (!prepared.ok() || !metadata.text(1, importedId).ok() ||
        !metadata.integer(2, saved).ok()) {
      return databaseOwner->error("Unable to bind imported Result identity");
    }
    auto updated = metadata.done();
    if (!updated.ok()) {
      return updated.error();
    }
    auto checkpointed =
        databaseOwner->execute("PRAGMA wal_checkpoint(TRUNCATE)");
    if (!checkpointed.ok()) {
      return checkpointed.error();
    }
  }
  auto closed = databaseOwner->close();
  if (!closed.ok()) {
    return closed.error();
  }

  auto validated = readResultFile(stagingPath, dataStore_,
                                  DataValidationPolicy::validateExact);
  if (!validated.ok()) {
    return validated.error();
  }
  const auto destination = root_ / "Results" / (importedId + ".bteresult");
  std::error_code promotionError;
  std::filesystem::create_hard_link(stagingPath, destination, promotionError);
  if (promotionError) {
    return storageError(
        "Unable to promote imported Result without clobbering: " +
        promotionError.message());
  }
  std::filesystem::remove(stagingPath, promotionError);
  if (promotionError) {
    return storageError("Unable to remove imported staging Result: " +
                        promotionError.message());
  }

  auto cataloged = upsertCatalog(
      root_, {.resultId = importedId,
              .displayName = validated.value().displayName,
              .canonicalResultHash = validated.value().canonicalResultHash,
              .status = validated.value().status,
              .savedUtcMillis = saved,
              .available = true,
              .unavailableReason = {},
              .strategyId = {},
              .universe = {},
              .timeframe = {},
              .runRangeStartUtcMillis = 0,
              .runRangeEndUtcMillis = 0});
  if (!cataloged.ok()) {
    return cataloged.error();
  }
  return FinalizedResult{.resultId = importedId,
                         .canonicalResultHash =
                             validated.value().canonicalResultHash};
}

namespace {

struct PreparedSchemaThreeMigration final {
  OpenedResult result;
  std::string provenanceJson;
  std::string canonicalHash;
};

core::Result<PreparedSchemaThreeMigration>
prepareSchemaThreeMigration(const OpenedResult &source) {
  auto migrated = source;
  migrated.schemaVersion = schemaThreeVersion;
  migrated.descriptor.schemaVersion = schemaThreeVersion;
  migrated.descriptor.provenance = ResultProvenance{
      .engineBuild = std::nullopt,
      .timeframe = migrated.descriptor.dataSelection.timeframe,
      .costProfile = std::nullopt,
      .commissionRatePartsPerBillion = std::nullopt,
      .slippageRatePartsPerBillion = std::nullopt,
      .seed = std::nullopt,
      .strategyMode = StrategyMode::legacyUnrecorded,
      .apiVersion = {},
      .templateVersion = {},
      .canonicalParametersJson = "null",
      .sourceUtf8 = {},
      .sourceHash = {},
      .canonicalPlanJson = {},
      .planHash = {},
      .runtime = std::nullopt,
      .provenanceAvailability =
          {{"aggregationPolicy", ProvenanceAvailabilityState::recorded},
           {"costs", ProvenanceAvailabilityState::legacyUnrecorded},
           {"dataSelection", ProvenanceAvailabilityState::recorded},
           {"engineBuild", ProvenanceAvailabilityState::legacyUnrecorded},
           {"numericPolicy", ProvenanceAvailabilityState::recorded},
           {"runtimeProfile", ProvenanceAvailabilityState::legacyUnrecorded},
           {"runtimePackages", ProvenanceAvailabilityState::legacyUnrecorded},
           {"seed", ProvenanceAvailabilityState::legacyUnrecorded},
           {"strategyApi", ProvenanceAvailabilityState::legacyUnrecorded},
           {"strategyArtifact", ProvenanceAvailabilityState::legacyUnrecorded},
           {"strategyMode", ProvenanceAvailabilityState::legacyUnrecorded},
           {"strategyTemplate", ProvenanceAvailabilityState::legacyUnrecorded},
           {"timeframe", ProvenanceAvailabilityState::recorded}},
  };
  migrated.summary.diagnosticsComplete = false;
  auto provenance =
      detail::serializeStoredProvenance(migrated.descriptor.provenance);
  if (!provenance.ok()) {
    return provenance.error();
  }
  auto hash =
      canonicalHash(migrated.descriptor, migrated.records, migrated.status,
                    migrated.terminalReason, migrated.summary);
  if (!hash.ok()) {
    return hash.error();
  }
  return PreparedSchemaThreeMigration{
      .result = std::move(migrated),
      .provenanceJson = std::move(provenance).value(),
      .canonicalHash = std::move(hash).value(),
  };
}

struct MigrationCopyMetadata final {
  std::string resultId;
  std::string canonicalHash;
  std::string provenanceJson;
  std::string sourceResultId;
  std::string sourceCanonicalHash;
  std::int64_t savedUtcMillis = 0;
};

core::Result<void> createMigrationSupplementalTables(Database &database) {
  for (const auto *const sql : {
           "CREATE TABLE schema3_provenance(canonical_json TEXT NOT NULL)",
           "CREATE TABLE schema3_terminal_state(diagnostics_complete INTEGER "
           "NOT NULL)",
           "CREATE TABLE schema3_migration_origin(source_result_id TEXT NOT "
           "NULL,source_canonical_hash TEXT NOT NULL)",
       }) {
    auto created = database.execute(sql);
    if (!created.ok()) {
      return created.error();
    }
  }
  return {};
}

core::Result<void>
insertMigrationMetadataRows(Database &database,
                            const MigrationCopyMetadata &metadata) {
  Statement provenanceStatement;
  auto prepared = provenanceStatement.prepare(
      database, "INSERT INTO schema3_provenance VALUES(?1)");
  if (!prepared.ok() ||
      !provenanceStatement.text(1, metadata.provenanceJson).ok()) {
    return database.error("Unable to bind migrated provenance");
  }
  auto written = provenanceStatement.done();
  if (!written.ok()) {
    return written.error();
  }
  Statement terminalState;
  prepared = terminalState.prepare(
      database, "INSERT INTO schema3_terminal_state VALUES(0)");
  if (!prepared.ok()) {
    return database.error("Unable to create migrated terminal state");
  }
  written = terminalState.done();
  if (!written.ok()) {
    return written.error();
  }
  Statement migrationOrigin;
  prepared = migrationOrigin.prepare(
      database, "INSERT INTO schema3_migration_origin VALUES(?1,?2)");
  if (!prepared.ok() ||
      !migrationOrigin.text(1, metadata.sourceResultId).ok() ||
      !migrationOrigin.text(2, metadata.sourceCanonicalHash).ok()) {
    return database.error("Unable to bind migration source identity");
  }
  written = migrationOrigin.done();
  if (!written.ok()) {
    return written.error();
  }
  Statement resultMetadata;
  prepared = resultMetadata.prepare(
      database, "UPDATE result_meta SET "
                "schema_version=?1,result_id=?2,canonical_hash=?3,"
                "created_utc_ms=?4,saved_utc_ms=?4");
  if (!prepared.ok() || !resultMetadata.integer(1, schemaThreeVersion).ok() ||
      !resultMetadata.text(2, metadata.resultId).ok() ||
      !resultMetadata.text(3, metadata.canonicalHash).ok() ||
      !resultMetadata.integer(4, metadata.savedUtcMillis).ok()) {
    return database.error("Unable to bind migrated Result metadata");
  }
  written = resultMetadata.done();
  return written.ok() ? core::Result<void>{}
                      : core::Result<void>{written.error()};
}

core::Result<void>
writeSchemaThreeMigration(Database &database,
                          const MigrationCopyMetadata &metadata) {
  auto transaction = database.execute("BEGIN IMMEDIATE");
  if (!transaction.ok()) {
    return transaction.error();
  }
  if (consumeFailure(testing::FailurePoint::migrationWrite)) {
    return injectedFailure("schema-2 copy migration write");
  }
  const auto tables = createMigrationSupplementalTables(database);
  if (!tables.ok()) {
    return tables.error();
  }
  const auto rows = insertMigrationMetadataRows(database, metadata);
  if (!rows.ok()) {
    return rows.error();
  }
  transaction = database.execute("COMMIT");
  if (!transaction.ok()) {
    return transaction.error();
  }
  return database.execute("PRAGMA wal_checkpoint(TRUNCATE)");
}

struct MigrationValidationInput final {
  std::filesystem::path stagingPath;
  std::filesystem::path dataStore;
  std::string resultId;
  std::string canonicalHash;
  MigrationSourceIdentity source;
};

core::Result<OpenedResult>
validateStagedMigration(const MigrationValidationInput &input) {
  if (consumeFailure(testing::FailurePoint::migrationValidation)) {
    return injectedFailure("schema-2 copy migration validation");
  }
  auto validated = readResultFile(input.stagingPath, input.dataStore,
                                  DataValidationPolicy::validateExact);
  if (!validated.ok()) {
    return validated.error();
  }
  const auto &result = validated.value();
  if (result.resultId != input.resultId ||
      result.schemaVersion != schemaThreeVersion ||
      result.canonicalResultHash != input.canonicalHash ||
      result.migratedFrom != input.source) {
    return core::makeError(core::ErrorCode::schemaMismatch,
                           "Migrated Result copy did not validate");
  }
  return std::move(validated).value();
}

struct MigrationPromotion final {
  std::filesystem::path root;
  std::filesystem::path dataStore;
  std::filesystem::path stagingPath;
  std::string resultId;
  std::string displayName;
  std::string canonicalHash;
  RunStatus status = RunStatus::incomplete;
  std::int64_t savedUtcMillis = 0;
  std::vector<std::string> segmentIds;
};

core::Result<FinalizedResult>
promoteMigratedCopy(const MigrationPromotion &promotion) {
  auto retention = data::SegmentRetentionStore::open(promotion.dataStore);
  if (!retention.ok()) {
    return retention.error();
  }
  auto pinned =
      retention.value()->acquire(promotion.resultId, promotion.segmentIds);
  if (!pinned.ok()) {
    return pinned.error();
  }
  const auto destination =
      promotion.root / "Results" / (promotion.resultId + ".bteresult");
  std::error_code promotionError;
  std::filesystem::create_hard_link(promotion.stagingPath, destination,
                                    promotionError);
  if (promotionError) {
    const auto ignored = retention.value()->release(promotion.resultId);
    static_cast<void>(ignored);
    return storageError("Unable to promote schema-3 Result copy: " +
                        promotionError.message());
  } // GCOVR_EXCL_LINE: the compiler emits no executable instruction here.
  std::error_code removeError;
  std::filesystem::remove(promotion.stagingPath, removeError);
  if (removeError) {
    std::error_code rollbackError;
    std::filesystem::remove(destination, rollbackError);
    if (!rollbackError) {
      const auto ignored = retention.value()->release(promotion.resultId);
      static_cast<void>(ignored);
    } // GCOVR_EXCL_LINE: the compiler emits no executable instruction here.
    return storageError("Unable to remove migrated staging copy: " +
                        removeError.message());
  }
  const auto rollBackPromotion = [&](const core::Error &failure) {
    std::error_code rollbackError;
    std::filesystem::remove(destination, rollbackError);
    if (rollbackError) {
      return storageError("Unable to roll back migrated Result copy: " +
                          rollbackError.message());
    }
    auto released = retention.value()->release(promotion.resultId);
    if (!released.ok()) {
      return released.error();
    }
    return failure;
  };
  if (consumeFailure(testing::FailurePoint::catalogVisibility)) {
    return rollBackPromotion(injectedFailure("catalog visibility"));
  }
  auto cataloged = upsertCatalog(
      promotion.root, {.resultId = promotion.resultId,
                       .displayName = promotion.displayName,
                       .canonicalResultHash = promotion.canonicalHash,
                       .status = promotion.status,
                       .savedUtcMillis = promotion.savedUtcMillis,
                       .available = true,
                       .unavailableReason = {},
                       .strategyId = {},
                       .universe = {},
                       .timeframe = {},
                       .runRangeStartUtcMillis = 0,
                       .runRangeEndUtcMillis = 0});
  if (!cataloged.ok()) {
    return rollBackPromotion(cataloged.error());
  }
  return FinalizedResult{.resultId = promotion.resultId,
                         .canonicalResultHash = promotion.canonicalHash};
}

} // namespace

core::Result<FinalizedResult>
ResultStore::migrateSchema2Copy(const std::string &resultId) const {
  if (!validResultId(resultId)) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Result ID is invalid");
  }
  auto sourceLease = mutationLease({root_, dataStore_}, resultId);
  if (!sourceLease.ok()) {
    return sourceLease.error();
  }
  auto sourcePath = existingResultPath(root_, resultId);
  if (!sourcePath.ok()) {
    return sourcePath.error();
  }
  auto source = readManagedResult(sourcePath.value(), dataStore_, resultId,
                                  DataValidationPolicy::validateExact);
  if (!source.ok()) {
    return source.error();
  }
  if (source.value().schemaVersion != schemaTwoVersion) {
    return core::makeError(core::ErrorCode::schemaMismatch,
                           "Only schema-2 Results can be copied to schema 3");
  }
  auto preparedMigration = prepareSchemaThreeMigration(source.value());
  if (!preparedMigration.ok()) {
    return preparedMigration.error();
  }
  auto migrated = std::move(preparedMigration).value();
  std::string migratedId;
  std::filesystem::path stagingPath;
  std::unique_ptr<ResultLease> lease;
  for (int attempt = 0; attempt < 8; ++attempt) {
    const auto candidate = allocateResultId();
    if (candidate == resultId || hasResultArtifact(root_, candidate)) {
      continue;
    }
    auto acquiredLease =
        ResultLease::acquire(root_, candidate, ResultLease::Creation::fresh);
    if (!acquiredLease.ok()) {
      if (acquiredLease.error().code == core::ErrorCode::resourceBusy) {
        continue;
      }
      return acquiredLease.error();
    }
    lease = std::move(acquiredLease).value();
    migratedId = candidate;
    stagingPath = root_ / "Staging" / (candidate + ".bteresult");
    break;
  }
  if (migratedId.empty()) {
    return storageError("Unable to allocate a unique schema-3 Result ID");
  }
  struct StagingCleanup final {
    std::filesystem::path path;
    explicit StagingCleanup(std::filesystem::path value)
        : path{std::move(value)} {}
    StagingCleanup(const StagingCleanup &) = delete;
    StagingCleanup &operator=(const StagingCleanup &) = delete;
    StagingCleanup(StagingCleanup &&) = delete;
    StagingCleanup &operator=(StagingCleanup &&) = delete;
    ~StagingCleanup() {
      std::error_code ignored;
      std::filesystem::remove(path, ignored);
    }
  };
  const StagingCleanup cleanup{stagingPath};
  if (consumeFailure(testing::FailurePoint::migrationCopy)) {
    return injectedFailure("schema-2 copy migration copy");
  }
  std::error_code copyError;
  if (!std::filesystem::copy_file(sourcePath.value(), stagingPath,
                                  std::filesystem::copy_options::none,
                                  copyError)) {
    return storageError("Unable to stage schema-2 Result copy: " +
                        copyError.message());
  }
  auto databaseResult = openDatabase(stagingPath, false, false);
  if (!databaseResult.ok()) {
    return databaseResult.error();
  }
  auto database = std::move(databaseResult).value();
  const auto saved = nowUtcMillis();
  const auto metadataWritten = writeSchemaThreeMigration(
      *database, {.resultId = migratedId,
                  .canonicalHash = migrated.canonicalHash,
                  .provenanceJson = migrated.provenanceJson,
                  .sourceResultId = source.value().resultId,
                  .sourceCanonicalHash = source.value().canonicalResultHash,
                  .savedUtcMillis = saved});
  if (!metadataWritten.ok()) {
    return metadataWritten.error();
  }
  auto closed = database->close();
  if (!closed.ok()) {
    return closed.error();
  }
  database.reset();
  auto validated = validateStagedMigration(
      {.stagingPath = stagingPath,
       .dataStore = dataStore_,
       .resultId = migratedId,
       .canonicalHash = migrated.canonicalHash,
       .source = {.resultId = source.value().resultId,
                  .canonicalResultHash = source.value().canonicalResultHash}});
  if (!validated.ok()) {
    return validated.error();
  }
  return promoteMigratedCopy(
      {.root = root_,
       .dataStore = dataStore_,
       .stagingPath = stagingPath,
       .resultId = migratedId,
       .displayName = validated.value().displayName,
       .canonicalHash = validated.value().canonicalResultHash,
       .status = validated.value().status,
       .savedUtcMillis = saved,
       .segmentIds = distinctSegments(source.value().descriptor)});
}

} // namespace bte::results

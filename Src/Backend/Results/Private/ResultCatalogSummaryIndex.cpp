#include "ResultCatalogSummaryIndex.h"

#include "Bte/Core/Path.h"
#include "Bte/Core/Result.h"
#if defined(BTE_ENABLE_TEST_HOOKS)
#include "ResultStoreTestHooks.h"
#endif

#include <sqlite3.h>

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace bte::results::detail {
namespace {

std::string columnText(sqlite3_stmt *statement, const int column) {
  const auto *const text = sqlite3_column_text(statement, column);
  const auto length = sqlite3_column_bytes(statement, column);
  if (text == nullptr || length <= 0) {
    return {};
  }
  std::string value;
  value.reserve(static_cast<std::size_t>(length));
  for (int index = 0; index < length; ++index) {
    value.push_back(static_cast<char>(text[index]));
  }
  return value;
}

core::Error databaseError(sqlite3 *database, const std::string_view operation) {
  return core::makeError(core::ErrorCode::internal,
                         std::string{operation} + ": " +
                             (database == nullptr
                                  ? "SQLite connection is unavailable"
                                  : sqlite3_errmsg(database)));
}

#if defined(BTE_ENABLE_TEST_HOOKS)
core::Error injectedFailure(const std::string_view operation) {
  return core::makeError(core::ErrorCode::internal,
                         "Injected Result store failure at " +
                             std::string{operation});
}
#endif

bool bindText(sqlite3_stmt *statement, const int index,
              const std::string_view value) {
  return sqlite3_bind_text64(statement, index, value.data(),
                             static_cast<sqlite3_uint64>(value.size()),
                             SQLITE_TRANSIENT, SQLITE_UTF8) == SQLITE_OK;
}

} // namespace

ResultCatalogSummaryIndex::ResultCatalogSummaryIndex(
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> database) noexcept
    : database_{std::move(database)} {}

core::Result<std::unique_ptr<ResultCatalogSummaryIndex>>
ResultCatalogSummaryIndex::open(const std::filesystem::path &path) {
#if defined(BTE_ENABLE_TEST_HOOKS)
  if (testing::consumeCatalogIndexFailure(
          testing::FailurePoint::databaseOpen)) {
    return injectedFailure("database open");
  }
#endif
  if (sqlite3_libversion_number() != 3'053'004) {
    return core::makeError(core::ErrorCode::schemaMismatch,
                           "SQLite 3.53.4 is required");
  }
  auto database = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>{
      nullptr, &sqlite3_close};
  sqlite3 *rawDatabase = nullptr;
  const auto pathString = core::pathUtf8(path);
  const auto opened =
      sqlite3_open_v2(pathString.c_str(), &rawDatabase,
                      SQLITE_OPEN_READWRITE | SQLITE_OPEN_FULLMUTEX, nullptr);
  database.reset(rawDatabase);
  if (opened != SQLITE_OK) {
    return databaseError(database.get(), "Unable to open Result catalog index");
  }
  sqlite3_busy_timeout(database.get(), 5'000);
  return std::make_unique<ResultCatalogSummaryIndex>(std::move(database));
}

ResultCatalogSummaryIndex::EntryMap
ResultCatalogSummaryIndex::readEntries() const {
  auto entries = EntryMap{};
#if defined(BTE_ENABLE_TEST_HOOKS)
  if (testing::consumeCatalogIndexFailure(
          testing::FailurePoint::statementPreparation)) {
    return entries;
  }
#endif
  sqlite3_stmt *rawStatement = nullptr;
  const auto prepared = sqlite3_prepare_v2(
      database_.get(),
      "SELECT result_id,artifact_sha256,display_name,canonical_hash,status,"
      "saved_utc_ms,selection_json,selection_sha256,metadata_json,"
      "metadata_sha256,entry_sha256 "
      "FROM validated_artifacts",
      -1, &rawStatement, nullptr);
  const auto statement =
      std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>{
          rawStatement, &sqlite3_finalize};
  if (prepared != SQLITE_OK) {
    return entries;
  }
  while (sqlite3_step(statement.get()) == SQLITE_ROW) {
    const auto resultId = columnText(statement.get(), 0);
    entries.insert_or_assign(
        resultId,
        CatalogSummaryIndexEntry{
            .artifactHash = columnText(statement.get(), 1),
            .displayName = columnText(statement.get(), 2),
            .canonicalHash = columnText(statement.get(), 3),
            .status = sqlite3_column_int64(statement.get(), 4),
            .savedUtcMillis = sqlite3_column_int64(statement.get(), 5),
            .selectionJson = columnText(statement.get(), 6),
            .selectionHash = columnText(statement.get(), 7),
            .metadataJson = columnText(statement.get(), 8),
            .metadataHash = columnText(statement.get(), 9),
            .entryHash = columnText(statement.get(), 10),
        });
  }
  return entries;
}

core::Result<void> ResultCatalogSummaryIndex::replaceEntry(
    const std::string_view resultId,
    const CatalogSummaryIndexEntry &entry) const {
#if defined(BTE_ENABLE_TEST_HOOKS)
  if (testing::consumeCatalogIndexFailure(
          testing::FailurePoint::statementPreparation)) {
    return injectedFailure("statement preparation");
  }
#endif
  sqlite3_stmt *rawStatement = nullptr;
  const auto prepared = sqlite3_prepare_v2(
      database_.get(),
      "INSERT OR REPLACE INTO validated_artifacts(result_id,artifact_sha256,"
      "display_name,canonical_hash,status,saved_utc_ms,selection_json,"
      "selection_sha256,metadata_json,metadata_sha256,entry_sha256) "
      "VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11)",
      -1, &rawStatement, nullptr);
  const auto statement =
      std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>{
          rawStatement, &sqlite3_finalize};
  if (prepared != SQLITE_OK) {
    return databaseError(database_.get(),
                         "Unable to prepare Result catalog index");
  }
#if defined(BTE_ENABLE_TEST_HOOKS)
  const auto consumeTextFailure = [] {
    return testing::consumeCatalogIndexFailure(
        testing::FailurePoint::textBinding);
  };
  const auto consumeIntegerFailure = [] {
    return testing::consumeCatalogIndexFailure(
        testing::FailurePoint::integerBinding);
  };
#else
  const auto consumeTextFailure = [] { return false; };
  const auto consumeIntegerFailure = [] { return false; };
#endif
  const auto bindTextChecked =
      [&statement, &consumeTextFailure](const int index,
                                        const std::string_view value) {
        return !consumeTextFailure() && bindText(statement.get(), index, value);
      };
  const auto bindIntegerChecked =
      [&statement, &consumeIntegerFailure](const int index,
                                           const std::int64_t value) {
        return !consumeIntegerFailure() &&
               sqlite3_bind_int64(statement.get(), index, value) == SQLITE_OK;
      };
  if (!bindTextChecked(1, resultId) ||
      !bindTextChecked(2, entry.artifactHash) ||
      !bindTextChecked(3, entry.displayName) ||
      !bindTextChecked(4, entry.canonicalHash) ||
      !bindIntegerChecked(5, entry.status) ||
      !bindIntegerChecked(6, entry.savedUtcMillis) ||
      !bindTextChecked(7, entry.selectionJson) ||
      !bindTextChecked(8, entry.selectionHash) ||
      !bindTextChecked(9, entry.metadataJson) ||
      !bindTextChecked(10, entry.metadataHash) ||
      !bindTextChecked(11, entry.entryHash)) {
    return databaseError(database_.get(),
                         "Unable to bind Result catalog index");
  }
#if defined(BTE_ENABLE_TEST_HOOKS)
  if (testing::consumeCatalogIndexFailure(
          testing::FailurePoint::statementExecution)) {
    return injectedFailure("statement execution");
  }
#endif
  if (sqlite3_step(statement.get()) != SQLITE_DONE) {
    return databaseError(database_.get(),
                         "Unable to write Result catalog index");
  }
  return {};
}

} // namespace bte::results::detail
